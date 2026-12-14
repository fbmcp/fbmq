// Author: Ioannis Brant-Ioannidis

// The SQLite driver. The database is opened read-only, with query_only on
// and the defensive flag set, so no statement can change it. A statement
// must be one read-only statement: SQLite itself says whether it could
// write (sqlite3_stmt_readonly), and nothing may follow it.

#include <sqlite3.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "src/core/number.h"
#include "src/drivers/driver.h"

namespace fbmq::internal {

namespace {

std::string SqlitePlaceholder(int n) { return "?" + std::to_string(n); }

const Dialect kSqliteDialect{&SqlitePlaceholder};

bool OnlySpaceOrComments(const char* p) {
  while (*p != '\0') {
    const char c = *p;
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == ';') {
      ++p;
    } else if (c == '-' && p[1] == '-') {
      while (*p != '\0' && *p != '\n') ++p;
    } else if (c == '/' && p[1] == '*') {
      const char* end = std::strstr(p + 2, "*/");
      if (end == nullptr) return true;
      p = end + 2;
    } else {
      return false;
    }
  }
  return true;
}

class SqliteRows final : public Rows {
 public:
  explicit SqliteRows(sqlite3_stmt* stmt) : stmt_(stmt) {
    const int n = sqlite3_column_count(stmt_);
    names_.reserve(static_cast<size_t>(n));
    for (int c = 0; c < n; ++c) {
      const char* name = sqlite3_column_name(stmt_, c);
      names_.emplace_back(name != nullptr ? name : "");
    }
  }
  ~SqliteRows() override { sqlite3_finalize(stmt_); }

  Status Next(bool* has_row, std::string* error) override {
    const int rc = sqlite3_step(stmt_);
    if (rc == SQLITE_ROW) {
      *has_row = true;
      return Status::Ok();
    }
    *has_row = false;
    if (rc == SQLITE_DONE) return Status::Ok();
    sqlite3* db = sqlite3_db_handle(stmt_);
    error->assign(sqlite3_errmsg(db));
    return Status(StatusCode::kSourceError, rc);
  }

  size_t column_count() const override { return names_.size(); }
  std::string_view column_name(size_t c) const override { return names_[c]; }

  ValueType type(size_t c) const override {
    switch (sqlite3_column_type(stmt_, static_cast<int>(c))) {
      case SQLITE_INTEGER:
        return ValueType::kInteger;
      case SQLITE_FLOAT:
        return ValueType::kReal;
      case SQLITE_TEXT:
        return ValueType::kText;
      case SQLITE_BLOB:
        return ValueType::kBlob;
      default:
        return ValueType::kNull;
    }
  }

  std::string_view text(size_t c) const override {
    const int col = static_cast<int>(c);
    if (sqlite3_column_type(stmt_, col) == SQLITE_BLOB) {
      const void* p = sqlite3_column_blob(stmt_, col);
      const int n = sqlite3_column_bytes(stmt_, col);
      return {static_cast<const char*>(p), static_cast<size_t>(n)};
    }
    // Text first, then its size, as SQLite asks.
    const unsigned char* p = sqlite3_column_text(stmt_, col);
    const int n = sqlite3_column_bytes(stmt_, col);
    if (p == nullptr) return {};
    return {reinterpret_cast<const char*>(p), static_cast<size_t>(n)};
  }

  int64_t integer(size_t c) const override {
    return sqlite3_column_int64(stmt_, static_cast<int>(c));
  }
  double real(size_t c) const override {
    return sqlite3_column_double(stmt_, static_cast<int>(c));
  }
  // SQLite writes a real with 15 digits, which can round it: the shortest
  // text that reads back as the same double instead.
  std::string exact_text(size_t c) const override {
    if (type(c) != ValueType::kReal) return std::string(text(c));
    // SQLite stores no NaN (it becomes NULL), but it does store infinity:
    // written as PostgreSQL writes it, for one cursor form.
    const double d = real(c);
    if (std::isinf(d)) return d > 0 ? "Infinity" : "-Infinity";
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), real(c));
    return std::string(buf, r.ptr);
  }

 private:
  sqlite3_stmt* stmt_;
  std::vector<std::string> names_;
};

// Binds a parameter with the type its value was read with. A number
// compared with text is always smaller in SQLite, so binding 42 as text
// would not match a computed integer column, which has no type affinity to
// convert it.
int Bind(sqlite3_stmt* stmt, int index, const Param& p) {
  const char* begin = p.text.data();
  const char* end = begin + p.text.size();
  if (p.type == ValueType::kInteger) {
    int64_t n = 0;
    const auto [ptr, ec] = std::from_chars(begin, end, n);
    if (ec == std::errc() && ptr == end) {
      return sqlite3_bind_int64(stmt, index, n);
    }
    return SQLITE_MISMATCH;
  }
  if (p.type == ValueType::kReal) {
    double d = 0;
    if (p.text == "Infinity" || p.text == "-Infinity") {
      d = p.text[0] == '-' ? -HUGE_VAL : HUGE_VAL;
      return sqlite3_bind_double(stmt, index, d);
    }
    if (p.text == "NaN") return sqlite3_bind_null(stmt, index);
    if (ParseReal(p.text, &d)) return sqlite3_bind_double(stmt, index, d);
    return SQLITE_MISMATCH;
  }
  return sqlite3_bind_text(stmt, index, begin, static_cast<int>(p.text.size()),
                           SQLITE_TRANSIENT);
}

class SqliteConnection final : public Connection {
 public:
  explicit SqliteConnection(sqlite3* db) : db_(db) {}
  ~SqliteConnection() override { sqlite3_close_v2(db_); }

  const Dialect& dialect() const override { return kSqliteDialect; }

  Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                      std::span<const Param> params,
                                      std::string* error) override {
    sqlite3_stmt* stmt = nullptr;
    const char* tail = nullptr;
    const int rc =
        sqlite3_prepare_v3(db_, sql.data(), static_cast<int>(sql.size()), 0,
                           &stmt, &tail);
    if (rc != SQLITE_OK) {
      error->assign(sqlite3_errmsg(db_));
      return Status(StatusCode::kSourceError, rc);
    }
    if (stmt == nullptr) {
      error->assign("the query is empty");
      return Status(StatusCode::kInvalidArgument);
    }
    std::unique_ptr<Rows> rows = std::make_unique<SqliteRows>(stmt);
    // The tail is the rest of the text after the first statement; it is
    // NUL-terminated only because `sql` is (see Session).
    if (tail != nullptr && tail < sql.data() + sql.size() &&
        !OnlySpaceOrComments(tail)) {
      error->assign("only one statement is allowed");
      return Status(StatusCode::kInvalidArgument);
    }
    if (sqlite3_stmt_readonly(stmt) == 0) {
      error->assign("only read-only statements are allowed");
      return Status(StatusCode::kInvalidArgument);
    }
    for (size_t i = 0; i < params.size(); ++i) {
      const int brc = Bind(stmt, static_cast<int>(i + 1), params[i]);
      if (brc != SQLITE_OK) {
        error->assign(brc == SQLITE_MISMATCH ? "the cursor is not a number"
                                             : sqlite3_errmsg(db_));
        return Status(StatusCode::kSourceError, brc);
      }
    }
    return rows;
  }

 private:
  sqlite3* db_;
};

}  // namespace

Result<std::unique_ptr<Connection>> OpenSqlite(std::string_view path,
                                               std::string* error) {
  const std::string file(path);
  sqlite3* db = nullptr;
  // No URI names: a path is always a file, never "file:...?mode=rw".
  const int rc = sqlite3_open_v2(file.c_str(), &db,
                                 SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX,
                                 nullptr);
  if (rc != SQLITE_OK) {
    error->assign(db != nullptr ? sqlite3_errmsg(db) : "cannot open");
    sqlite3_close_v2(db);
    return Status(StatusCode::kSourceError, rc);
  }
  auto conn = std::make_unique<SqliteConnection>(db);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DEFENSIVE, 1, nullptr);
  sqlite3_db_config(db, SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION, 0, nullptr);
  // A double-quoted name is always a name: without this, SQLite reads a
  // quoted name that matches no column as a string constant.
  sqlite3_db_config(db, SQLITE_DBCONFIG_DQS_DML, 0, nullptr);
  sqlite3_db_config(db, SQLITE_DBCONFIG_DQS_DDL, 0, nullptr);
  char* msg = nullptr;
  if (sqlite3_exec(db, "PRAGMA query_only = 1", nullptr, nullptr, &msg) !=
      SQLITE_OK) {
    error->assign(msg != nullptr ? msg : "cannot set query_only");
    sqlite3_free(msg);
    return Status(StatusCode::kSourceError);
  }
  return std::unique_ptr<Connection>(std::move(conn));
}

}  // namespace fbmq::internal
