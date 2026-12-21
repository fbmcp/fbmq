// Author: Ioannis Brant-Ioannidis

// The SQL Server driver, over ODBC (unixODBC with FreeTDS, or any SQL
// Server ODBC driver).
//
// SQL Server has no read-only transaction, and one request may hold more
// than one statement, so fbmq cannot keep a query from writing: the login
// must be read-only (docs/features/sqlserver.md). fbmq reads inside a
// transaction that it rolls back, but that is no protection: a query can
// send its own COMMIT.
//
// The connection string names the server, never the driver: fbmq picks the
// ODBC driver (FBMQ_SQLSERVER_ODBC_DRIVER, else the one found at build
// time), and refuses any key it does not know, so a config cannot make
// unixODBC load a library or read a DSN file.

#if defined(_WIN32)
#include <windows.h>
#endif
#include <sql.h>
#include <sqlext.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "src/core/conn_string.h"
#include "src/core/number.h"
#include "src/drivers/driver.h"

#if !defined(FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT)
#define FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT "FreeTDS"
#endif

namespace fbmq::internal {

namespace {

// datetimeoffset (msodbcsql's SQL_SS_TIMESTAMPOFFSET).
constexpr SQLSMALLINT kSqlTimestampOffset = -155;
// time (msodbcsql's SQL_SS_TIME2).
constexpr SQLSMALLINT kSqlTime2 = -154;

bool Ok(SQLRETURN rc) { return rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO; }

std::string Diagnostics(SQLSMALLINT type, SQLHANDLE handle) {
  std::string out;
  for (SQLSMALLINT i = 1; i <= 5; ++i) {
    SQLCHAR state[6] = {};
    SQLINTEGER native = 0;
    SQLCHAR msg[1024] = {};
    SQLSMALLINT len = 0;
    if (!Ok(SQLGetDiagRec(type, handle, i, state, &native, msg, sizeof(msg),
                          &len))) {
      break;
    }
    if (!out.empty()) out += "; ";
    out += reinterpret_cast<const char*>(msg);
  }
  return out.empty() ? "SQL Server error" : out;
}

// UTF-16 (SQLWCHAR, two bytes in unixODBC) to UTF-8, and back.
void AppendUtf8(const SQLWCHAR* p, size_t n, std::string* out) {
  for (size_t i = 0; i < n; ++i) {
    uint32_t c = p[i];
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && p[i + 1] >= 0xDC00 &&
        p[i + 1] <= 0xDFFF) {
      c = 0x10000 + ((c - 0xD800) << 10) + (p[i + 1] - 0xDC00);
      ++i;
    } else if (c >= 0xD800 && c <= 0xDFFF) {
      c = 0xFFFD;
    }
    if (c < 0x80) {
      out->push_back(static_cast<char>(c));
    } else if (c < 0x800) {
      out->push_back(static_cast<char>(0xC0 | (c >> 6)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
      out->push_back(static_cast<char>(0xE0 | (c >> 12)));
      out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out->push_back(static_cast<char>(0xF0 | (c >> 18)));
      out->push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out->push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }
}

std::vector<SQLWCHAR> ToUtf16(std::string_view s) {
  std::vector<SQLWCHAR> out;
  out.reserve(s.size() + 1);
  size_t i = 0;
  while (i < s.size()) {
    const auto b = static_cast<unsigned char>(s[i]);
    uint32_t c = 0xFFFD;
    size_t len = 1;
    if (b < 0x80) {
      c = b;
    } else if ((b >> 5) == 6 && i + 1 < s.size()) {
      c = ((b & 0x1F) << 6) | (s[i + 1] & 0x3F);
      len = 2;
    } else if ((b >> 4) == 14 && i + 2 < s.size()) {
      c = ((b & 0x0F) << 12) | ((s[i + 1] & 0x3F) << 6) | (s[i + 2] & 0x3F);
      len = 3;
    } else if ((b >> 3) == 30 && i + 3 < s.size()) {
      c = ((b & 0x07) << 18) | ((s[i + 1] & 0x3F) << 12) |
          ((s[i + 2] & 0x3F) << 6) | (s[i + 3] & 0x3F);
      len = 4;
    }
    i += len;
    if (c >= 0x10000) {
      c -= 0x10000;
      out.push_back(static_cast<SQLWCHAR>(0xD800 + (c >> 10)));
      out.push_back(static_cast<SQLWCHAR>(0xDC00 + (c & 0x3FF)));
    } else {
      out.push_back(static_cast<SQLWCHAR>(c));
    }
  }
  out.push_back(0);
  return out;
}

// How a column is fetched.
enum class Fetch : uint8_t { kInteger, kBit, kDouble, kNumeric, kTimestamp,
                             kDate, kOffset, kBinary, kText };

struct Column {
  std::string name;
  Fetch fetch = Fetch::kText;
  ValueType type = ValueType::kText;
  SQLSMALLINT digits = 0;  // Fraction digits of a timestamp.
  bool is_float = false;   // real: shown with its own shortest digits.
};

// v with at least `width` digits, zero-padded: what printf's "%0*u"
// writes, without its cost per call.
void Pad(std::string* out, unsigned v, int width) {
  char digits[10];
  int n = 0;
  do {
    digits[n++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v != 0);
  if (width > n) out->append(static_cast<size_t>(width - n), '0');
  while (n > 0) out->push_back(digits[--n]);
}

class OdbcRows final : public Rows {
 public:
  OdbcRows(SQLHSTMT stmt, std::vector<Column> columns)
      : stmt_(stmt), columns_(std::move(columns)) {
    values_.resize(columns_.size());
    nulls_.resize(columns_.size());
    ints_.resize(columns_.size());
    reals_.resize(columns_.size());
  }
  ~OdbcRows() override {
    if (!done_) SQLCancel(stmt_);
    SQLFreeHandle(SQL_HANDLE_STMT, stmt_);
  }

  Status Next(bool* has_row, std::string* error) override {
    const SQLRETURN rc = SQLFetch(stmt_);
    if (rc == SQL_NO_DATA) {
      done_ = true;
      *has_row = false;
      return Status::Ok();
    }
    if (!Ok(rc)) {
      error->assign(Diagnostics(SQL_HANDLE_STMT, stmt_));
      *has_row = false;
      return Status(StatusCode::kSourceError);
    }
    for (size_t c = 0; c < columns_.size(); ++c) {
      if (!Read(c, error)) {
        *has_row = false;
        return Status(StatusCode::kSourceError);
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
    return nulls_[c] ? ValueType::kNull : columns_[c].type;
  }
  std::string_view text(size_t c) const override { return values_[c]; }
  int64_t integer(size_t c) const override { return ints_[c]; }
  double real(size_t c) const override { return reals_[c]; }
  // A real compares as a float: 0.1 is stored as 0.10000000149011612.
  std::string exact_text(size_t c) const override {
    if (!columns_[c].is_float) return values_[c];
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), reals_[c]);
    return std::string(buf, r.ptr);
  }

 private:
  // Reads column c of the current row into values_[c] (and ints_ or
  // reals_). Long values come in parts.
  bool Read(size_t c, std::string* error) {
    const auto col = static_cast<SQLUSMALLINT>(c + 1);
    std::string& out = values_[c];
    out.clear();
    nulls_[c] = false;
    SQLLEN ind = 0;
    SQLRETURN rc = SQL_SUCCESS;
    switch (columns_[c].fetch) {
      case Fetch::kInteger: {
        SQLBIGINT v = 0;
        rc = SQLGetData(stmt_, col, SQL_C_SBIGINT, &v, sizeof(v), &ind);
        if (Ok(rc) && ind != SQL_NULL_DATA) {
          ints_[c] = v;
          out = std::to_string(v);
        }
        break;
      }
      case Fetch::kBit: {
        unsigned char v = 0;
        rc = SQLGetData(stmt_, col, SQL_C_BIT, &v, sizeof(v), &ind);
        if (Ok(rc) && ind != SQL_NULL_DATA) out = v != 0 ? "t" : "f";
        break;
      }
      case Fetch::kDouble: {
        double v = 0;
        rc = SQLGetData(stmt_, col, SQL_C_DOUBLE, &v, sizeof(v), &ind);
        if (Ok(rc) && ind != SQL_NULL_DATA) {
          reals_[c] = v;
          char buf[32];
          const auto r = columns_[c].is_float
                             ? std::to_chars(buf, buf + sizeof(buf),
                                             static_cast<float>(v))
                             : std::to_chars(buf, buf + sizeof(buf), v);
          out.assign(buf, r.ptr);
        }
        break;
      }
      case Fetch::kTimestamp: {
        SQL_TIMESTAMP_STRUCT t{};
        rc = SQLGetData(stmt_, col, SQL_C_TYPE_TIMESTAMP, &t, sizeof(t), &ind);
        if (Ok(rc) && ind != SQL_NULL_DATA) {
          // ISO, with as many fraction digits as the column has, so a
          // cursor compares back exactly (datetime takes at most 3).
          Pad(&out, static_cast<unsigned>(t.year), 4);
          out.push_back('-');
          Pad(&out, t.month, 2);
          out.push_back('-');
          Pad(&out, t.day, 2);
          out.push_back('T');
          Pad(&out, t.hour, 2);
          out.push_back(':');
          Pad(&out, t.minute, 2);
          out.push_back(':');
          Pad(&out, t.second, 2);
          const int digits = columns_[c].digits;
          if (digits > 0) {
            // The fraction is in ns: its first `digits` of nine.
            out.push_back('.');
            const size_t at = out.size();
            Pad(&out, static_cast<unsigned>(t.fraction), 9);
            out.resize(at + static_cast<size_t>(digits > 9 ? 9 : digits));
          }
        }
        break;
      }
      case Fetch::kDate: {
        SQL_DATE_STRUCT d{};
        rc = SQLGetData(stmt_, col, SQL_C_TYPE_DATE, &d, sizeof(d), &ind);
        if (Ok(rc) && ind != SQL_NULL_DATA) {
          Pad(&out, static_cast<unsigned>(d.year), 4);
          out.push_back('-');
          Pad(&out, d.month, 2);
          out.push_back('-');
          Pad(&out, d.day, 2);
        }
        break;
      }
      case Fetch::kBinary: {
        if (!Parts(c, SQL_C_BINARY, error)) return false;
        return true;
      }
      case Fetch::kNumeric:
      case Fetch::kOffset:
      case Fetch::kText: {
        if (!Parts(c, SQL_C_WCHAR, error)) return false;
        // Some drivers write 0.5 as ".5".
        if (!nulls_[c] && columns_[c].fetch == Fetch::kNumeric) {
          if (out.starts_with('.')) out.insert(0, 1, '0');
          if (out.starts_with("-.")) out.insert(1, 1, '0');
          if (!ParseDecimal(out, &reals_[c])) reals_[c] = 0;
        }
        if (!nulls_[c] && columns_[c].fetch == Fetch::kOffset) {
          // "2026-11-29 10:00:01.1234567 +02:00" -> "...T10:00:01.1234567+02:00".
          if (out.size() > 10 && out[10] == ' ') out[10] = 'T';
          const size_t sp = out.rfind(' ');
          if (sp != std::string::npos && sp > 10) out.erase(sp, 1);
        }
        return true;
      }
    }
    if (!Ok(rc)) {
      error->assign(Diagnostics(SQL_HANDLE_STMT, stmt_));
      return false;
    }
    nulls_[c] = ind == SQL_NULL_DATA;
    return true;
  }

  // Text and binary values: as many SQLGetData calls as the value needs.
  bool Parts(size_t c, SQLSMALLINT ctype, std::string* error) {
    const auto col = static_cast<SQLUSMALLINT>(c + 1);
    std::string& out = values_[c];
    const bool wide = ctype == SQL_C_WCHAR;
    // All UTF-16 first: a character of two units may be split by a part.
    units_.clear();
    auto finish = [&]() {
      if (wide) AppendUtf8(units_.data(), units_.size(), &out);
      return true;
    };
    for (;;) {
      SQLLEN ind = 0;
      const SQLRETURN rc =
          SQLGetData(stmt_, col, ctype, buf_, sizeof(buf_), &ind);
      if (rc == SQL_NO_DATA) return finish();
      if (!Ok(rc)) {
        error->assign(Diagnostics(SQL_HANDLE_STMT, stmt_));
        return false;
      }
      if (ind == SQL_NULL_DATA) {
        nulls_[c] = true;
        return true;
      }
      // What this call returned: all of it, or the buffer less the
      // terminator when more is left.
      size_t got = 0;
      const size_t room = wide ? sizeof(buf_) - sizeof(SQLWCHAR) : sizeof(buf_);
      if (ind == SQL_NO_TOTAL || static_cast<size_t>(ind) > room) {
        got = room;
      } else {
        got = static_cast<size_t>(ind);
      }
      if (wide) {
        const auto* p = reinterpret_cast<const SQLWCHAR*>(buf_);
        units_.insert(units_.end(), p, p + got / sizeof(SQLWCHAR));
      } else {
        out.append(buf_, got);
      }
      if (rc == SQL_SUCCESS) return finish();  // Not truncated: all read.
    }
  }

  SQLHSTMT stmt_;
  std::vector<Column> columns_;
  std::vector<std::string> values_;
  std::vector<bool> nulls_;
  std::vector<int64_t> ints_;
  std::vector<double> reals_;
  std::vector<SQLWCHAR> units_;
  bool done_ = false;
  alignas(SQLWCHAR) char buf_[32768];
};

Column Describe(SQLHSTMT stmt, SQLUSMALLINT col) {
  Column out;
  SQLWCHAR name[512] = {};
  SQLSMALLINT name_len = 0;
  SQLSMALLINT sql_type = 0;
  SQLULEN size = 0;
  SQLSMALLINT digits = 0;
  SQLSMALLINT nullable = 0;
  if (Ok(SQLDescribeColW(stmt, col, name, 512, &name_len, &sql_type, &size,
                         &digits, &nullable)) &&
      name_len > 0) {
    AppendUtf8(name, static_cast<size_t>(std::min<int>(name_len, 511)),
               &out.name);
  }
  out.digits = digits;
  switch (sql_type) {
    case SQL_TINYINT:
    case SQL_SMALLINT:
    case SQL_INTEGER:
    case SQL_BIGINT:
      out.fetch = Fetch::kInteger;
      out.type = ValueType::kInteger;
      break;
    case SQL_BIT:
      out.fetch = Fetch::kBit;
      out.type = ValueType::kBool;
      break;
    case SQL_REAL:
    case SQL_FLOAT:
    case SQL_DOUBLE:
      out.fetch = Fetch::kDouble;
      out.type = ValueType::kReal;
      out.is_float = sql_type == SQL_REAL;
      break;
    case SQL_DECIMAL:
    case SQL_NUMERIC:
      // As text: exact, however many digits.
      out.fetch = Fetch::kNumeric;
      out.type = ValueType::kReal;
      break;
    case SQL_TYPE_TIMESTAMP:
    case SQL_TIMESTAMP:
      out.fetch = Fetch::kTimestamp;
      break;
    case SQL_TYPE_DATE:
    case SQL_DATE:
      out.fetch = Fetch::kDate;
      break;
    case kSqlTimestampOffset:
      out.fetch = Fetch::kOffset;
      break;
    case SQL_BINARY:
    case SQL_VARBINARY:
    case SQL_LONGVARBINARY:
      out.fetch = Fetch::kBinary;
      out.type = ValueType::kBlob;
      break;
    case kSqlTime2:
    default:
      out.fetch = Fetch::kText;
      break;
  }
  return out;
}

class OdbcConnection final : public Connection {
 public:
  OdbcConnection(SQLHENV env, SQLHDBC dbc) : env_(env), dbc_(dbc) {}
  ~OdbcConnection() override {
    // Whatever the read did, nothing of it stays.
    SQLEndTran(SQL_HANDLE_DBC, dbc_, SQL_ROLLBACK);
    SQLDisconnect(dbc_);
    SQLFreeHandle(SQL_HANDLE_DBC, dbc_);
    SQLFreeHandle(SQL_HANDLE_ENV, env_);
  }

  Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                      std::span<const Param> params,
                                      std::string* error) override {
    SQLHSTMT stmt = SQL_NULL_HSTMT;
    if (!Ok(SQLAllocHandle(SQL_HANDLE_STMT, dbc_, &stmt))) {
      error->assign(Diagnostics(SQL_HANDLE_DBC, dbc_));
      return Status(StatusCode::kSourceError);
    }
    auto fail = [&](StatusCode code) -> Status {
      error->assign(Diagnostics(SQL_HANDLE_STMT, stmt));
      SQLFreeHandle(SQL_HANDLE_STMT, stmt);
      return Status(code);
    };
    // Kept alive until the statement ran.
    std::vector<std::vector<SQLWCHAR>> texts;
    std::vector<SQLBIGINT> ints(params.size());
    std::vector<std::string> numbers(params.size());
    std::vector<SQLLEN> lens(params.size());
    texts.reserve(params.size());
    for (size_t i = 0; i < params.size(); ++i) {
      const Param& p = params[i];
      const auto n = static_cast<SQLUSMALLINT>(i + 1);
      SQLRETURN rc = SQL_SUCCESS;
      if (p.type == ValueType::kInteger) {
        const auto [ptr, ec] = std::from_chars(
            p.text.data(), p.text.data() + p.text.size(), ints[i]);
        if (ec != std::errc() || ptr != p.text.data() + p.text.size()) {
          SQLFreeHandle(SQL_HANDLE_STMT, stmt);
          error->assign("the cursor is not a number");
          return Status(StatusCode::kSourceError);
        }
        lens[i] = 0;
        rc = SQLBindParameter(stmt, n, SQL_PARAM_INPUT, SQL_C_SBIGINT,
                              SQL_BIGINT, 0, 0, &ints[i], 0, &lens[i]);
      } else if (p.type == ValueType::kReal) {
        // As text, which SQL Server converts to the column's type exactly.
        numbers[i] = p.text;
        lens[i] = static_cast<SQLLEN>(numbers[i].size());
        rc = SQLBindParameter(stmt, n, SQL_PARAM_INPUT, SQL_C_CHAR,
                              SQL_VARCHAR, numbers[i].size(), 0,
                              numbers[i].data(), lens[i], &lens[i]);
      } else {
        // ASCII as VARCHAR: SQL Server then compares with the column's own
        // rules, the ones ORDER BY uses. An NVARCHAR value would turn a
        // VARCHAR column into NVARCHAR, whose order differs ("a'z" sorts
        // elsewhere), and rows would be skipped.
        if (std::all_of(p.text.begin(), p.text.end(), [](char ch) {
              return static_cast<unsigned char>(ch) < 0x80;
            })) {
          numbers[i] = p.text;
          lens[i] = static_cast<SQLLEN>(numbers[i].size());
          rc = SQLBindParameter(
              stmt, n, SQL_PARAM_INPUT, SQL_C_CHAR, SQL_VARCHAR,
              std::max<size_t>(numbers[i].size(), 1), 0, numbers[i].data(),
              lens[i], &lens[i]);
          if (!Ok(rc)) return fail(StatusCode::kSourceError);
          continue;
        }
        texts.push_back(ToUtf16(p.text));
        std::vector<SQLWCHAR>& w = texts.back();
        lens[i] = static_cast<SQLLEN>((w.size() - 1) * sizeof(SQLWCHAR));
        rc = SQLBindParameter(stmt, n, SQL_PARAM_INPUT, SQL_C_WCHAR,
                              SQL_WVARCHAR, w.size() - 1, 0, w.data(),
                              lens[i], &lens[i]);
      }
      if (!Ok(rc)) return fail(StatusCode::kSourceError);
    }
    std::vector<SQLWCHAR> text = ToUtf16(sql);
    if (!Ok(SQLExecDirectW(stmt, text.data(), SQL_NTS))) {
      return fail(StatusCode::kSourceError);
    }
    SQLSMALLINT n = 0;
    if (!Ok(SQLNumResultCols(stmt, &n))) return fail(StatusCode::kSourceError);
    if (n == 0) {
      SQLFreeHandle(SQL_HANDLE_STMT, stmt);
      error->assign("the query returns no rows");
      return Status(StatusCode::kInvalidArgument);
    }
    std::vector<Column> columns;
    columns.reserve(static_cast<size_t>(n));
    for (SQLSMALLINT c = 1; c <= n; ++c) {
      columns.push_back(Describe(stmt, static_cast<SQLUSMALLINT>(c)));
    }
    return std::unique_ptr<Rows>(
        std::make_unique<OdbcRows>(stmt, std::move(columns)));
  }

 private:
  SQLHENV env_;
  SQLHDBC dbc_;
};

std::string OdbcDriver() {
  const char* env = std::getenv("FBMQ_SQLSERVER_ODBC_DRIVER");
  return env != nullptr && *env != '\0' ? env
                                        : FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT;
}

}  // namespace

Result<std::unique_ptr<Connection>> OpenSqlServer(std::string_view text,
                                                  std::string* error) {
  Settings settings;
  if (!ParseOdbc(text, &settings, error)) {
    return Status(StatusCode::kInvalidArgument);
  }
  // No driver, DSN, FILEDSN or SAVEFILE: fbmq picks the driver, and no
  // setting may make it load a library, or read or write a file.
  if (!OnlyKeys(settings,
                {"server", "port", "database", "uid", "pwd", "encrypt",
                 "trustservercertificate", "tds_version", "app",
                 "applicationintent", "logintimeout"},
                error)) {
    return Status(StatusCode::kInvalidArgument);
  }
  if (Find(settings, "server") == nullptr) {
    error->assign("the connection string must set server");
    return Status(StatusCode::kInvalidArgument);
  }
  std::string full = "Driver=" + OdbcValue(OdbcDriver()) + ";";
  for (const auto& [k, v] : settings) {
    // FreeTDS does not know the "tcp:" that Microsoft's strings may have.
    const bool tcp = k == "server" && (v.starts_with("tcp:") || v.starts_with("TCP:"));
    full += k + "=" + OdbcValue(tcp ? v.substr(4) : v) + ";";
  }

  SQLHENV env = SQL_NULL_HENV;
  SQLHDBC dbc = SQL_NULL_HDBC;
  if (!Ok(SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env))) {
    error->assign("cannot start ODBC");
    return Status(StatusCode::kSourceError);
  }
  SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION,
                reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);
  if (!Ok(SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc))) {
    error->assign(Diagnostics(SQL_HANDLE_ENV, env));
    SQLFreeHandle(SQL_HANDLE_ENV, env);
    return Status(StatusCode::kSourceError);
  }
  SQLSetConnectAttr(dbc, SQL_ATTR_LOGIN_TIMEOUT,
                    reinterpret_cast<SQLPOINTER>(static_cast<SQLULEN>(15)), 0);
  std::vector<SQLWCHAR> wide = ToUtf16(full);
  // Wiped after use: it holds the password.
  std::fill(full.begin(), full.end(), '\0');
  const SQLRETURN rc =
      SQLDriverConnectW(dbc, nullptr, wide.data(), SQL_NTS, nullptr, 0,
                        nullptr, SQL_DRIVER_NOPROMPT);
  std::fill(wide.begin(), wide.end(), 0);
  if (!Ok(rc)) {
    error->assign(Diagnostics(SQL_HANDLE_DBC, dbc));
    SQLFreeHandle(SQL_HANDLE_DBC, dbc);
    SQLFreeHandle(SQL_HANDLE_ENV, env);
    return Status(StatusCode::kSourceError);
  }
  auto conn = std::make_unique<OdbcConnection>(env, dbc);
  // A hint to the driver, and one transaction that is always rolled back.
  SQLSetConnectAttr(dbc, SQL_ATTR_ACCESS_MODE,
                    reinterpret_cast<SQLPOINTER>(SQL_MODE_READ_ONLY), 0);
  if (!Ok(SQLSetConnectAttr(dbc, SQL_ATTR_AUTOCOMMIT,
                            reinterpret_cast<SQLPOINTER>(SQL_AUTOCOMMIT_OFF),
                            0))) {
    error->assign(Diagnostics(SQL_HANDLE_DBC, dbc));
    return Status(StatusCode::kSourceError);
  }
  return std::unique_ptr<Connection>(std::move(conn));
}

}  // namespace fbmq::internal
