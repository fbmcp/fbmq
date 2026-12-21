// Author: Ioannis Brant-Ioannidis

// The contract between the engine and a database driver.
//
// A driver opens a read-only connection and runs one query. The engine
// pulls the rows one at a time and reads each column's value in place:
// values stay valid until the next call to Next().

#ifndef FBMQ_SRC_DRIVERS_DRIVER_H_
#define FBMQ_SRC_DRIVERS_DRIVER_H_

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "fbmq/status.h"

namespace fbmq::internal {

enum class ValueType : uint8_t { kNull, kInteger, kReal, kText, kBlob, kBool };

// A statement parameter: the value as text, and the type it was read with.
struct Param {
  ValueType type = ValueType::kText;
  std::string text;
};

// The rows of one query.
class Rows {
 public:
  virtual ~Rows() = default;
  // Moves to the next row. *has_row is false at the end. A failure returns
  // kSourceError and sets *error.
  virtual Status Next(bool* has_row, std::string* error) = 0;
  virtual size_t column_count() const = 0;
  virtual std::string_view column_name(size_t c) const = 0;
  // The current row's values.
  virtual ValueType type(size_t c) const = 0;
  // kInteger, kReal and kText as text (the database's own rendering of
  // numbers); kBlob as its bytes; kBool as "t" or "f".
  virtual std::string_view text(size_t c) const = 0;
  virtual int64_t integer(size_t c) const = 0;
  virtual double real(size_t c) const = 0;
  // The value as exact text, for a cursor: the next read compares the
  // column with it, so it must not be rounded.
  virtual std::string exact_text(size_t c) const {
    return std::string(text(c));
  }
  // A date or time the database holds as a value, which text() shows as
  // ISO 8601: kValue with `secs` since 1970 and `frac_ns`, and whether
  // the text ends in 'Z'. The engine then need not parse the text back.
  // kNotATime for any other value, which the engine reads from its text;
  // kNoTime for a value the text of which is no time ("infinity").
  enum class TimeKind : uint8_t { kNotATime, kValue, kNoTime };
  virtual TimeKind time(size_t c, int64_t* secs, int64_t* frac_ns,
                        bool* has_zone) const {
    (void)c, (void)secs, (void)frac_ns, (void)has_zone;
    return TimeKind::kNotATime;
  }
};

// How a database writes SQL.
struct Dialect {
  // The placeholder for parameter n (from 1): "?1", "$1", "?".
  std::string (*placeholder)(int n);
  // How a name is quoted: `"a"`, `` `a` `` or `[a]`. A closing character
  // inside the name is doubled.
  char quote_open = '"';
  char quote_close = '"';
  // SQL Server: "SELECT TOP (n)" instead of "LIMIT n", and no WITH inside
  // the derived table a query is wrapped in.
  bool top = false;
};

// The dialect of a driver ("postgres", "sqlite", "duckdb", "mysql",
// "sqlserver"), whether or not this build has it. The one place that says
// how each database writes SQL.
const Dialect& DialectFor(std::string_view driver);

class Connection {
 public:
  virtual ~Connection() = default;
  // Runs one read-only statement. A statement that could write, or more
  // than one statement, is refused. A failure sets *error to the
  // database's message.
  virtual Result<std::unique_ptr<Rows>> Query(std::string_view sql,
                                              std::span<const Param> params,
                                              std::string* error) = 0;
};

// The drivers. Each opens its database read-only.
Result<std::unique_ptr<Connection>> OpenSqlite(std::string_view path,
                                               std::string* error);
Result<std::unique_ptr<Connection>> OpenPostgres(std::string_view conninfo,
                                                 std::string* error);
Result<std::unique_ptr<Connection>> OpenSqlServer(std::string_view conn,
                                                  std::string* error);
Result<std::unique_ptr<Connection>> OpenMysql(std::string_view conn,
                                              std::string* error);
Result<std::unique_ptr<Connection>> OpenDuckdb(std::string_view path,
                                               std::string* error);

}  // namespace fbmq::internal

#endif  // FBMQ_SRC_DRIVERS_DRIVER_H_
