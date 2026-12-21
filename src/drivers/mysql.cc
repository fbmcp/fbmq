// Author: Ioannis Brant-Ioannidis

// The MySQL and MariaDB driver, over MariaDB Connector/C.
//
// Every read runs inside START TRANSACTION READ ONLY, so no statement can
// change a table. The statement is a server-side prepared statement, which
// holds exactly one statement. Rows are fetched unbuffered, so memory stays
// bounded however large the result. Times come in UTC (time_zone +00:00).
//
// The connection string is "host=db port=3306 user=reader password=...
// database=shop": fbmq reads no option file, turns LOAD DATA LOCAL off (so
// a server cannot ask for a file of this machine), and refuses any setting
// it does not know, so none can run SQL or load a plugin when connecting.

#include <mysql.h>

#include <charconv>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/core/conn_string.h"
#include "src/core/number.h"
#include "src/drivers/driver.h"

namespace fbmq::internal {

namespace {

constexpr unsigned long kFirstBuffer = 256;  // Grown for longer values.
constexpr unsigned kBinaryCharset = 63;

std::string StmtError(MYSQL_STMT* stmt) {
  const char* m = mysql_stmt_error(stmt);
  return m != nullptr && *m != '\0' ? m : "MySQL error";
}

std::string ConnError(MYSQL* mysql) {
  const char* m = mysql_error(mysql);
  return m != nullptr && *m != '\0' ? m : "MySQL error";
}

enum class Fetch : uint8_t { kInteger, kDouble, kText };

struct Column {
  std::string name;
  Fetch fetch = Fetch::kText;
  ValueType type = ValueType::kText;
  // The bound buffer and what fetch wrote into it.
  std::vector<char> buffer;
  unsigned long length = 0;
  my_bool is_null = 0;
  my_bool error = 0;
  bool is_unsigned = false;
  bool is_float = false;  // 32 bits: shown with its own shortest digits.
  int64_t integer = 0;  // As uint64_t for an unsigned column.
  double real = 0;
  // A number as text.
  char number[32] = {};
  size_t number_length = 0;
  // An unsigned value above INT64_MAX: kReal, so a cursor stays exact.
  bool huge = false;
  // A value longer than the buffer, read whole with mysql_stmt_fetch_column.
  std::string long_value;
  bool is_long = false;
};

class MysqlRows final : public Rows {
 public:
  MysqlRows(MYSQL* mysql, MYSQL_STMT* stmt, std::vector<Column> columns)
      : mysql_(mysql), stmt_(stmt), columns_(std::move(columns)) {}

  ~MysqlRows() override {
    // Stopped early: closing would read every row that is left first.
    // Cutting the connection ends the read at once; the connection is not
    // used again.
    if (!done_) mariadb_cancel(mysql_);
    mysql_stmt_close(stmt_);
  }

  // Binds every column to its buffer. False with *error on failure.
  bool Bind(std::string* error) {
    binds_.assign(columns_.size(), MYSQL_BIND{});
    for (size_t c = 0; c < columns_.size(); ++c) {
      Column& col = columns_[c];
      MYSQL_BIND& b = binds_[c];
      b.is_null = &col.is_null;
      b.error = &col.error;
      b.length = &col.length;
      switch (col.fetch) {
        case Fetch::kInteger:
          b.buffer_type = MYSQL_TYPE_LONGLONG;
          b.buffer = &col.integer;
          b.buffer_length = sizeof(col.integer);
          b.is_unsigned = col.is_unsigned ? 1 : 0;
          break;
        case Fetch::kDouble:
          b.buffer_type = MYSQL_TYPE_DOUBLE;
          b.buffer = &col.real;
          b.buffer_length = sizeof(col.real);
          break;
        case Fetch::kText:
          col.buffer.resize(kFirstBuffer);
          b.buffer_type = MYSQL_TYPE_STRING;
          b.buffer = col.buffer.data();
          b.buffer_length = kFirstBuffer;
          break;
      }
    }
    if (mysql_stmt_bind_result(stmt_, binds_.data()) != 0) {
      error->assign(StmtError(stmt_));
      return false;
    }
    return true;
  }

  Status Next(bool* has_row, std::string* error) override {
    const int rc = mysql_stmt_fetch(stmt_);
    if (rc == MYSQL_NO_DATA) {
      done_ = true;
      *has_row = false;
      return Status::Ok();
    }
    if (rc == 1) {
      done_ = true;
      error->assign(StmtError(stmt_));
      *has_row = false;
      return Status(StatusCode::kSourceError);
    }
    for (size_t c = 0; c < columns_.size(); ++c) {
      Column& col = columns_[c];
      col.is_long = false;
      col.huge = false;
      if (col.is_null) continue;
      if (col.fetch == Fetch::kInteger) {
        std::to_chars_result r{};
        if (col.is_unsigned && col.integer < 0) {
          col.huge = true;
          r = std::to_chars(col.number, col.number + sizeof(col.number),
                            static_cast<uint64_t>(col.integer));
        } else {
          r = std::to_chars(col.number, col.number + sizeof(col.number),
                            col.integer);
        }
        col.number_length = static_cast<size_t>(r.ptr - col.number);
        continue;
      }
      if (col.fetch == Fetch::kDouble) {
        char* end = col.number + sizeof(col.number);
        const auto r =
            col.is_float
                ? std::to_chars(col.number, end, static_cast<float>(col.real))
                : std::to_chars(col.number, end, col.real);
        col.number_length = static_cast<size_t>(r.ptr - col.number);
        continue;
      }
      if (col.length > col.buffer.size()) {
        // Truncated (MYSQL_DATA_TRUNCATED): read the whole value.
        col.long_value.resize(col.length);
        MYSQL_BIND b{};
        unsigned long len = 0;
        b.buffer_type = MYSQL_TYPE_STRING;
        b.buffer = col.long_value.data();
        b.buffer_length = col.length;
        b.length = &len;
        if (mysql_stmt_fetch_column(stmt_, &b, static_cast<unsigned>(c), 0) !=
            0) {
          error->assign(StmtError(stmt_));
          *has_row = false;
          return Status(StatusCode::kSourceError);
        }
        col.long_value.resize(len);
        col.is_long = true;
      }
    }
    *has_row = true;
    return Status::Ok();
  }

  size_t column_count() const override { return columns_.size(); }
  std::string_view column_name(size_t c) const override {
    return columns_[c].name;
  }
  ValueType type(size_t c) const override {
    const Column& col = columns_[c];
    if (col.is_null) return ValueType::kNull;
    return col.huge ? ValueType::kReal : col.type;
  }
  std::string_view text(size_t c) const override {
    const Column& col = columns_[c];
    if (col.is_null) return {};  // The length is the last row's.
    if (col.fetch != Fetch::kText) return {col.number, col.number_length};
    if (col.is_long) return col.long_value;
    return {col.buffer.data(), col.length};
  }
  int64_t integer(size_t c) const override { return columns_[c].integer; }
  double real(size_t c) const override {
    const Column& col = columns_[c];
    if (col.huge) return static_cast<double>(static_cast<uint64_t>(col.integer));
    if (col.fetch != Fetch::kText) return col.real;
    double d = 0;  // A DECIMAL, kept as text.
    return ParseDecimal(text(c), &d) ? d : 0;
  }
  // A FLOAT compares as a double: 0.1 is stored as 0.10000000149011612.
  std::string exact_text(size_t c) const override {
    const Column& col = columns_[c];
    if (!col.is_float) return std::string(text(c));
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), col.real);
    return std::string(buf, r.ptr);
  }

 private:
  MYSQL* mysql_;
  MYSQL_STMT* stmt_;
  std::vector<Column> columns_;
  std::vector<MYSQL_BIND> binds_;
  bool done_ = false;
};

Column Describe(const MYSQL_FIELD& f) {
  Column out;
  out.name.assign(f.name, f.name_length);
  switch (f.type) {
    case MYSQL_TYPE_TINY:
    case MYSQL_TYPE_SHORT:
    case MYSQL_TYPE_INT24:
    case MYSQL_TYPE_LONG:
    case MYSQL_TYPE_YEAR:
      out.fetch = Fetch::kInteger;
      out.type = ValueType::kInteger;
      break;
    case MYSQL_TYPE_LONGLONG:
      out.fetch = Fetch::kInteger;
      out.type = ValueType::kInteger;
      out.is_unsigned = (f.flags & UNSIGNED_FLAG) != 0;
      break;
    case MYSQL_TYPE_FLOAT:
    case MYSQL_TYPE_DOUBLE:
      out.fetch = Fetch::kDouble;
      out.type = ValueType::kReal;
      out.is_float = f.type == MYSQL_TYPE_FLOAT;
      break;
    case MYSQL_TYPE_DECIMAL:
    case MYSQL_TYPE_NEWDECIMAL:
      // As text: exact, however many digits.
      out.type = ValueType::kReal;
      break;
    case MYSQL_TYPE_BIT:
      out.type = ValueType::kBlob;
      break;
    case MYSQL_TYPE_TINY_BLOB:
    case MYSQL_TYPE_MEDIUM_BLOB:
    case MYSQL_TYPE_LONG_BLOB:
    case MYSQL_TYPE_BLOB:
    case MYSQL_TYPE_STRING:
    case MYSQL_TYPE_VAR_STRING:
    case MYSQL_TYPE_VARCHAR:
      // BLOB, BINARY and VARBINARY have the binary character set.
      out.type = f.charsetnr == kBinaryCharset ? ValueType::kBlob
                                               : ValueType::kText;
      break;
    default:
      // Dates and times ("2026-11-29 10:00:01.123456"), JSON, ENUM, SET.
      break;
  }
  return out;
}

class MysqlConnection final : public Connection {
 public:
  explicit MysqlConnection(MYSQL* mysql) : mysql_(mysql) {}
  ~MysqlConnection() override { mysql_close(mysql_); }

  Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                      std::span<const Param> params,
                                      std::string* error) override {
    MYSQL_STMT* stmt = mysql_stmt_init(mysql_);
    if (stmt == nullptr) {
      error->assign(ConnError(mysql_));
      return Status(StatusCode::kSourceError);
    }
    auto fail = [&](StatusCode code) -> Status {
      error->assign(StmtError(stmt));
      mysql_stmt_close(stmt);
      return Status(code);
    };
    if (mysql_stmt_prepare(stmt, sql.data(), sql.size()) != 0) {
      return fail(StatusCode::kSourceError);
    }
    if (mysql_stmt_param_count(stmt) != params.size()) {
      mysql_stmt_close(stmt);
      error->assign("the query must not hold ? placeholders");
      return Status(StatusCode::kInvalidArgument);
    }
    std::vector<MYSQL_BIND> binds(params.size());
    std::vector<long long> ints(params.size());
    std::vector<unsigned long> lens(params.size());
    for (size_t i = 0; i < params.size(); ++i) {
      const Param& p = params[i];
      MYSQL_BIND& b = binds[i];
      if (p.type == ValueType::kInteger) {
        const auto [ptr, ec] = std::from_chars(
            p.text.data(), p.text.data() + p.text.size(), ints[i]);
        if (ec != std::errc() || ptr != p.text.data() + p.text.size()) {
          mysql_stmt_close(stmt);
          error->assign("the cursor is not a number");
          return Status(StatusCode::kSourceError);
        }
        b.buffer_type = MYSQL_TYPE_LONGLONG;
        b.buffer = &ints[i];
      } else {
        // A real as a DECIMAL, which the server compares exactly; text as
        // text (times included: the server converts them).
        b.buffer_type = p.type == ValueType::kReal ? MYSQL_TYPE_NEWDECIMAL
                                                   : MYSQL_TYPE_STRING;
        b.buffer = const_cast<char*>(p.text.data());
        b.buffer_length = p.text.size();
        lens[i] = p.text.size();
        b.length = &lens[i];
      }
    }
    if (!binds.empty() && mysql_stmt_bind_param(stmt, binds.data()) != 0) {
      return fail(StatusCode::kSourceError);
    }
    MYSQL_RES* meta = mysql_stmt_result_metadata(stmt);
    if (meta == nullptr) {
      mysql_stmt_close(stmt);
      error->assign("the query returns no rows");
      return Status(StatusCode::kInvalidArgument);
    }
    const unsigned n = mysql_num_fields(meta);
    const MYSQL_FIELD* fields = mysql_fetch_fields(meta);
    std::vector<Column> columns;
    columns.reserve(n);
    for (unsigned c = 0; c < n; ++c) columns.push_back(Describe(fields[c]));
    mysql_free_result(meta);
    if (mysql_stmt_execute(stmt) != 0) return fail(StatusCode::kSourceError);
    auto rows = std::make_unique<MysqlRows>(mysql_, stmt, std::move(columns));
    if (!rows->Bind(error)) return Status(StatusCode::kSourceError);
    return std::unique_ptr<Rows>(std::move(rows));
  }

 private:
  MYSQL* mysql_;
};

bool Run(MYSQL* mysql, const char* sql, std::string* error) {
  if (mysql_query(mysql, sql) != 0) {
    error->assign(ConnError(mysql));
    return false;
  }
  return true;
}

}  // namespace

Result<std::unique_ptr<Connection>> OpenMysql(std::string_view text,
                                              std::string* error) {
  Settings s;
  if (!ParseKeyValues(text, &s, error)) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (!OnlyKeys(s,
                {"host", "port", "user", "password", "database", "ssl-mode",
                 "ssl-ca", "connect-timeout"},
                error)) {
    return Status(StatusCode::kInvalidArgument);
  }
  const std::string* host = Find(s, "host");
  if (host == nullptr || host->empty()) {
    error->assign("the connection string must set host");
    return Status(StatusCode::kInvalidArgument);
  }
  unsigned port = 0;
  if (const std::string* p = Find(s, "port")) {
    const auto [ptr, ec] = std::from_chars(p->data(), p->data() + p->size(), port);
    if (ec != std::errc() || ptr != p->data() + p->size() || port > 65535) {
      error->assign("port must be a number");
      return Status(StatusCode::kInvalidArgument);
    }
  }
  unsigned timeout = 15;
  if (const std::string* t = Find(s, "connect-timeout")) {
    const auto [ptr, ec] = std::from_chars(t->data(), t->data() + t->size(), timeout);
    if (ec != std::errc() || ptr != t->data() + t->size()) {
      error->assign("connect-timeout must be a number of seconds");
      return Status(StatusCode::kInvalidArgument);
    }
  }
  const std::string* ssl_mode = Find(s, "ssl-mode");
  const std::string mode = ssl_mode != nullptr ? *ssl_mode : "preferred";
  if (mode != "preferred" && mode != "required" && mode != "verify-identity") {
    error->assign("ssl-mode must be preferred, required or verify-identity");
    return Status(StatusCode::kInvalidArgument);
  }

  MYSQL* mysql = mysql_init(nullptr);
  if (mysql == nullptr) {
    error->assign("cannot start the MySQL client");
    return Status(StatusCode::kSourceError);
  }
  auto conn = std::make_unique<MysqlConnection>(mysql);
  const my_bool off = 0;
  const my_bool on = 1;
  mysql_optionsv(mysql, MYSQL_OPT_LOCAL_INFILE, &off);
  mysql_optionsv(mysql, MYSQL_OPT_CONNECT_TIMEOUT, &timeout);
  mysql_optionsv(mysql, MYSQL_SET_CHARSET_NAME, "utf8mb4");
  if (mode != "preferred") {
    mysql_optionsv(mysql, MYSQL_OPT_SSL_ENFORCE, &on);
  }
  mysql_optionsv(mysql, MYSQL_OPT_SSL_VERIFY_SERVER_CERT,
                 mode == "verify-identity" ? &on : &off);
  if (const std::string* ca = Find(s, "ssl-ca")) {
    mysql_optionsv(mysql, MYSQL_OPT_SSL_CA, ca->c_str());
  }
  const std::string* user = Find(s, "user");
  const std::string* password = Find(s, "password");
  const std::string* database = Find(s, "database");
  // No CLIENT_MULTI_STATEMENTS and no CLIENT_LOCAL_FILES.
  if (mysql_real_connect(mysql, host->c_str(),
                         user != nullptr ? user->c_str() : nullptr,
                         password != nullptr ? password->c_str() : nullptr,
                         database != nullptr ? database->c_str() : nullptr,
                         port, nullptr, 0) == nullptr) {
    error->assign(ConnError(mysql));
    return Status(StatusCode::kSourceError);
  }
  if (!Run(mysql, "SET SESSION time_zone = '+00:00'", error) ||
      !Run(mysql, "SET SESSION TRANSACTION READ ONLY", error) ||
      !Run(mysql, "START TRANSACTION READ ONLY", error)) {
    return Status(StatusCode::kSourceError);
  }
  return std::unique_ptr<Connection>(std::move(conn));
}

}  // namespace fbmq::internal
