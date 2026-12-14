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
};

// How a database writes SQL.
struct Dialect {
  // The placeholder for parameter n (from 1): "?1", "$1", ...
  std::string (*placeholder)(int n);
};

class Connection {
 public:
  virtual ~Connection() = default;
  virtual const Dialect& dialect() const = 0;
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

}  // namespace fbmq::internal

#endif  // FBMQ_SRC_DRIVERS_DRIVER_H_
