// Author: Ioannis Brant-Ioannidis

// The PostgreSQL driver, over libpq.
//
// Every connection runs its read inside a READ ONLY transaction, with
// default_transaction_read_only on, so no statement can change data. The
// statement is sent with the extended query protocol, which refuses more
// than one statement. Rows arrive in chunks of 4096 (libpq 17 or newer),
// so memory stays bounded however large the result. Values come in
// PostgreSQL's text format, which is what a record holds anyway.

#include <libpq-fe.h>

#if !defined(LIBPQ_HAS_CHUNK_MODE)
#error "fbmq needs libpq 17 or newer"
#endif

#include <charconv>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/core/number.h"
#include "src/drivers/driver.h"

namespace fbmq::internal {

namespace {

// The settings every read runs with: times in UTC and ISO form, exact
// floats, bytea as hex, UTF-8 text, and nothing that writes.
constexpr const char* kSetup =
    "SET TimeZone = 'UTC';"
    "SET DateStyle = 'ISO, YMD';"
    "SET IntervalStyle = 'iso_8601';"
    "SET extra_float_digits = 1;"
    "SET bytea_output = 'hex';"
    "SET client_encoding = 'UTF8';"
    "SET default_transaction_read_only = on;"
    "BEGIN TRANSACTION READ ONLY";

constexpr int kChunkRows = 4096;

std::string Message(const char* msg) {
  std::string s = msg != nullptr ? msg : "";
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s.empty() ? "PostgreSQL error" : s;
}

// Built-in type OIDs (pg_type.dat), which never change.
ValueType TypeOf(Oid oid) {
  switch (oid) {
    case 16:  // bool
      return ValueType::kBool;
    case 17:  // bytea
      return ValueType::kBlob;
    case 20:  // int8
    case 21:  // int2
    case 23:  // int4
    case 26:  // oid
      return ValueType::kInteger;
    case 700:   // float4
    case 701:   // float8
    case 1700:  // numeric
      return ValueType::kReal;
    default:
      return ValueType::kText;
  }
}

int HexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// The rows of one query. A fetcher thread pulls the next chunks from
// libpq while the engine turns the current chunk into records: without it
// the two take turns, because the server stops sending as soon as the
// socket's small buffer is full. Only the fetcher touches the connection
// after the first chunk; a PGresult does not depend on it.
class PgRows final : public Rows {
 public:
  PgRows(PGconn* conn, PGresult* first)
      : conn_(conn), res_(first), cancel_(PQgetCancel(conn)) {
    const int n = PQnfields(res_);
    names_.reserve(static_cast<size_t>(n));
    types_.reserve(static_cast<size_t>(n));
    for (int c = 0; c < n; ++c) {
      const char* name = PQfname(res_, c);
      names_.emplace_back(name != nullptr ? name : "");
      types_.push_back(TypeOf(PQftype(res_, c)));
    }
    blobs_.resize(static_cast<size_t>(n));
    last_ = PQresultStatus(res_) == PGRES_TUPLES_OK;
    fetcher_ = std::thread([this] { Fetch(); });
  }

  ~PgRows() override {
    bool done = false;
    {
      std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
      done = fetched_all_;
    }
    cv_.notify_all();
    // Stopped early: ask the server to stop, so the fetcher's wait for
    // the rest of the result ends soon.
    if (!done && cancel_ != nullptr) {
      char buf[256];
      PQcancel(cancel_, buf, sizeof(buf));
    }
    fetcher_.join();
    if (cancel_ != nullptr) PQfreeCancel(cancel_);
    for (PGresult* r : queue_) PQclear(r);
    if (res_ != nullptr) PQclear(res_);
  }

  Status Next(bool* has_row, std::string* error) override {
    ++row_;
    while (row_ >= PQntuples(res_)) {
      if (last_) {
        *has_row = false;
        return Status::Ok();
      }
      PQclear(res_);
      res_ = Take();
      row_ = 0;
      if (res_ == nullptr) {
        last_ = true;
        continue;
      }
      switch (PQresultStatus(res_)) {
        case PGRES_TUPLES_OK:
          last_ = true;
          break;
        case PGRES_TUPLES_CHUNK:
          break;
        default:
          error->assign(Message(PQresultErrorMessage(res_)));
          last_ = true;
          *has_row = false;
          return Status(StatusCode::kSourceError);
      }
    }
    *has_row = true;
    return Status::Ok();
  }

  size_t column_count() const override { return names_.size(); }
  std::string_view column_name(size_t c) const override { return names_[c]; }

  ValueType type(size_t c) const override {
    return PQgetisnull(res_, row_, static_cast<int>(c)) != 0 ? ValueType::kNull
                                                              : types_[c];
  }

  std::string_view text(size_t c) const override {
    const int col = static_cast<int>(c);
    const char* p = PQgetvalue(res_, row_, col);
    const auto n = static_cast<size_t>(PQgetlength(res_, row_, col));
    if (types_[c] != ValueType::kBlob) return {p, n};
    // bytea arrives as "\x" and hex digits: its bytes.
    std::string& out = blobs_[c];
    out.clear();
    if (n >= 2 && p[0] == '\\' && p[1] == 'x') {
      out.reserve((n - 2) / 2);
      for (size_t i = 2; i + 1 < n; i += 2) {
        const int hi = HexValue(p[i]);
        const int lo = HexValue(p[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<char>((hi << 4) | lo));
      }
    }
    return out;
  }

  int64_t integer(size_t c) const override {
    const std::string_view t = text(c);
    int64_t n = 0;
    std::from_chars(t.data(), t.data() + t.size(), n);
    return n;
  }

  double real(size_t c) const override {
    // NaN and Infinity, or anything else, are not a number: NaN, which
    // the engine counts as a bad time.
    double d = 0;
    if (!ParseDecimal(text(c), &d)) return std::numeric_limits<double>::quiet_NaN();
    return d;
  }

 private:
  // The fetcher: every result libpq gives, in order, until the end. After
  // a stop it reads on and drops them, so the query ends cleanly.
  void Fetch() {
    for (;;) {
      PGresult* r = PQgetResult(conn_);
      std::unique_lock<std::mutex> lock(mu_);
      if (r == nullptr) {
        fetched_all_ = true;
        cv_.notify_all();
        return;
      }
      cv_.wait(lock, [this] { return queue_.size() < kQueueMax || stop_; });
      if (stop_) {
        lock.unlock();
        PQclear(r);
        continue;
      }
      queue_.push_back(r);
      cv_.notify_all();
    }
  }

  // The next result, or nullptr at the end.
  PGresult* Take() {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait(lock, [this] { return !queue_.empty() || fetched_all_; });
    if (queue_.empty()) return nullptr;
    PGresult* r = queue_.front();
    queue_.pop_front();
    cv_.notify_all();
    return r;
  }

  // Chunks waiting for the engine: up to 4 x 4096 rows ahead.
  static constexpr size_t kQueueMax = 4;

  PGconn* conn_;
  PGresult* res_;
  PGcancel* cancel_;
  int row_ = -1;
  bool last_ = false;
  std::vector<std::string> names_;
  std::vector<ValueType> types_;
  mutable std::vector<std::string> blobs_;

  std::thread fetcher_;
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<PGresult*> queue_;
  bool fetched_all_ = false;
  bool stop_ = false;
};

class PgConnection final : public Connection {
 public:
  explicit PgConnection(PGconn* conn) : conn_(conn) {}
  ~PgConnection() override { PQfinish(conn_); }


  Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                      std::span<const Param> params,
                                      std::string* error) override {
    const std::string text(sql);
    // The values go as text with no type: the server gives each parameter
    // the type of the column it is compared with.
    std::vector<const char*> values;
    values.reserve(params.size());
    for (const Param& p : params) values.push_back(p.text.c_str());
    if (PQsendQueryParams(conn_, text.c_str(), static_cast<int>(params.size()),
                          nullptr, values.data(), nullptr, nullptr, 0) == 0) {
      error->assign(Message(PQerrorMessage(conn_)));
      return Status(StatusCode::kSourceError);
    }
    PQsetChunkedRowsMode(conn_, kChunkRows);
    PGresult* first = PQgetResult(conn_);
    const ExecStatusType st =
        first != nullptr ? PQresultStatus(first) : PGRES_FATAL_ERROR;
    switch (st) {
      case PGRES_TUPLES_OK:
      case PGRES_TUPLES_CHUNK:
        return std::unique_ptr<Rows>(new PgRows(conn_, first));
      default:
        break;
    }
    error->assign(first != nullptr ? Message(PQresultErrorMessage(first))
                                   : Message(PQerrorMessage(conn_)));
    if (first != nullptr) PQclear(first);
    while (PGresult* r = PQgetResult(conn_)) PQclear(r);
    if (st == PGRES_COMMAND_OK) {
      error->assign("the statement returns no rows");
      return Status(StatusCode::kInvalidArgument);
    }
    return Status(StatusCode::kSourceError);
  }

 private:
  PGconn* conn_;
};

}  // namespace

Result<std::unique_ptr<Connection>> OpenPostgres(std::string_view conninfo,
                                                 std::string* error) {
  const std::string info(conninfo);
  // The connection string must say where to connect, and libpq must not
  // read passwords or settings from files of this machine: a host program
  // that checks the string against an allow-list then sees what is used.
  char* parse_error = nullptr;
  PQconninfoOption* options = PQconninfoParse(info.c_str(), &parse_error);
  if (options == nullptr) {
    error->assign(parse_error != nullptr ? Message(parse_error)
                                         : std::string("out of memory"));
    if (parse_error != nullptr) PQfreemem(parse_error);
    return Status(StatusCode::kInvalidArgument);
  }
  std::vector<const char*> keys;
  std::vector<const char*> values;
  bool has_host = false;
  bool knows_servicefile = false;  // libpq 18 and later.
  for (const PQconninfoOption* o = options; o->keyword != nullptr; ++o) {
    if (std::string_view(o->keyword) == "servicefile") knows_servicefile = true;
    if (o->val == nullptr || o->val[0] == '\0') continue;
    const std::string_view key = o->keyword;
    if (key == "service" || key == "servicefile" || key == "passfile") {
      error->assign("the connection string may not set " + std::string(key));
      PQconninfoFree(options);
      return Status(StatusCode::kInvalidArgument);
    }
    if (key == "host" || key == "hostaddr") has_host = true;
    keys.push_back(o->keyword);
    values.push_back(o->val);
  }
  if (!has_host) {
    error->assign("the connection string must set host");
    PQconninfoFree(options);
    return Status(StatusCode::kInvalidArgument);
  }
#ifdef _WIN32
  constexpr const char* kNoFile = "NUL";
#else
  constexpr const char* kNoFile = "/dev/null";
#endif
  // No ~/.pgpass and no service file: an empty file for each. Before
  // libpq 18 a service file is read only for a service, which the string
  // may not name (PGSERVICE in the environment still can).
  keys.push_back("passfile");
  values.push_back(kNoFile);
  if (knows_servicefile) {
    keys.push_back("servicefile");
    values.push_back(kNoFile);
  }
  keys.push_back(nullptr);
  values.push_back(nullptr);
  PGconn* conn = PQconnectdbParams(keys.data(), values.data(), 0);
  PQconninfoFree(options);
  if (conn == nullptr) {
    error->assign("out of memory");
    return Status(StatusCode::kSourceError);
  }
  if (PQstatus(conn) != CONNECTION_OK) {
    error->assign(Message(PQerrorMessage(conn)));
    PQfinish(conn);
    return Status(StatusCode::kSourceError);
  }
  // Server notices are not printed: a library does not write to stderr.
  PQsetNoticeProcessor(conn, [](void*, const char*) {}, nullptr);
  PGresult* r = PQexec(conn, kSetup);
  const bool ok = r != nullptr && PQresultStatus(r) == PGRES_COMMAND_OK;
  if (!ok) {
    error->assign(r != nullptr ? Message(PQresultErrorMessage(r))
                               : Message(PQerrorMessage(conn)));
  }
  if (r != nullptr) PQclear(r);
  if (!ok) {
    PQfinish(conn);
    return Status(StatusCode::kSourceError);
  }
  return std::unique_ptr<Connection>(new PgConnection(conn));
}

}  // namespace fbmq::internal
