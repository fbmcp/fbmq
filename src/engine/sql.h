// Author: Ioannis Brant-Ioannidis

// Building the SQL of a read. Names that come from a config (tables,
// columns) are always quoted; values (the cursor) are always parameters.

#ifndef FBMQ_SRC_ENGINE_SQL_H_
#define FBMQ_SRC_ENGINE_SQL_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "src/drivers/driver.h"

namespace fbmq::internal {

// "a" -> "\"a\"" (or `a`, [a], as the dialect quotes); the closing quote
// inside is doubled. Rejects an empty name and NUL with false.
bool QuoteIdentifier(std::string_view name, const Dialect& dialect,
                     std::string* out);

// "main.orders" -> "\"main\".\"orders\"". False for an empty part or NUL.
bool QuoteQualified(std::string_view name, const Dialect& dialect,
                    std::string* out);

struct ReadSql {
  // Exactly one of table and query.
  std::string_view table;
  const std::vector<std::string>* columns = nullptr;
  std::string_view query;
  std::string_view cursor_column;  // Empty: no cursor.
  bool has_after = false;          // Adds "cursor > <placeholder 1>".
  uint64_t limit = 0;              // 0: none.
};

// The statement, or "" when a name cannot be quoted, or the query cannot
// be wrapped in this dialect.
std::string BuildReadSql(const ReadSql& r, const Dialect& dialect);

// The query without trailing semicolons and spaces, or "" when it does
// not start with SELECT or WITH (after spaces and comments).
std::string TrimQuery(std::string_view query);

}  // namespace fbmq::internal

#endif  // FBMQ_SRC_ENGINE_SQL_H_
