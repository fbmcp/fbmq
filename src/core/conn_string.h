// Author: Ioannis Brant-Ioannidis

// Reading connection strings into settings that the driver then checks
// against the keys it allows. A driver never hands a connection string to
// its client library as written: an unknown key could load a library, read
// a file of this machine or run SQL when connecting.

#ifndef FBMQ_SRC_CORE_CONN_STRING_H_
#define FBMQ_SRC_CORE_CONN_STRING_H_

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fbmq::internal {

// Keys are lower case; values as written, without their quotes.
using Settings = std::vector<std::pair<std::string, std::string>>;

// "host=db port=3306 user=reader password='a b\'c'": spaces between
// settings, a value in single quotes may hold spaces, \' and \\.
bool ParseKeyValues(std::string_view text, Settings* out, std::string* error);

// "Server=db;Database=shop;PWD={a;b}}c}": semicolons between settings, a
// value in braces may hold anything, }} is a brace.
bool ParseOdbc(std::string_view text, Settings* out, std::string* error);

// An ODBC value, in braces when it needs them.
std::string OdbcValue(std::string_view value);

// False, with the key named in *error, when a key is not in `allowed` or
// is set twice.
bool OnlyKeys(const Settings& settings,
              std::initializer_list<std::string_view> allowed,
              std::string* error);

// The value of a key, or nullptr.
const std::string* Find(const Settings& settings, std::string_view key);

}  // namespace fbmq::internal

#endif  // FBMQ_SRC_CORE_CONN_STRING_H_
