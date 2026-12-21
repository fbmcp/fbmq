// Author: Ioannis Brant-Ioannidis

#include "src/engine/sql.h"

#include <cctype>

namespace fbmq::internal {

namespace {

bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

// Skips spaces and comments from the front.
std::string_view SkipLeading(std::string_view s) {
  for (;;) {
    while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
    if (s.starts_with("--")) {
      const size_t nl = s.find('\n');
      s = nl == std::string_view::npos ? std::string_view() : s.substr(nl + 1);
    } else if (s.starts_with("/*")) {
      const size_t end = s.find("*/", 2);
      s = end == std::string_view::npos ? std::string_view()
                                        : s.substr(end + 2);
    } else {
      return s;
    }
  }
}

bool StartsWithWord(std::string_view s, std::string_view word) {
  if (s.size() < word.size()) return false;
  for (size_t i = 0; i < word.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(s[i])) != word[i]) {
      return false;
    }
  }
  return s.size() == word.size() ||
         !(std::isalnum(static_cast<unsigned char>(s[word.size()])) ||
           s[word.size()] == '_');
}

std::string Numbered(int n) { return "?" + std::to_string(n); }
std::string Dollar(int n) { return "$" + std::to_string(n); }
std::string Plain(int /*n*/) { return "?"; }

}  // namespace

const Dialect& DialectFor(std::string_view driver) {
  static const Dialect kPostgres{&Dollar, '"', '"', false};
  static const Dialect kSqlite{&Numbered, '"', '"', false};
  // DuckDB takes $1 like PostgreSQL.
  static const Dialect kDuckdb{&Dollar, '"', '"', false};
  // In MySQL a double-quoted word is a string unless ANSI_QUOTES is on.
  static const Dialect kMysql{&Plain, '`', '`', false};
  // Brackets, whatever QUOTED_IDENTIFIER is; ODBC takes a plain "?".
  static const Dialect kSqlServer{&Plain, '[', ']', true};
  if (driver == "postgres") return kPostgres;
  if (driver == "duckdb") return kDuckdb;
  if (driver == "mysql") return kMysql;
  if (driver == "sqlserver") return kSqlServer;
  return kSqlite;
}

bool QuoteIdentifier(std::string_view name, const Dialect& dialect,
                     std::string* out) {
  if (name.empty()) return false;
  out->push_back(dialect.quote_open);
  for (char c : name) {
    if (c == '\0') return false;
    if (c == dialect.quote_close) out->push_back(c);
    out->push_back(c);
  }
  out->push_back(dialect.quote_close);
  return true;
}

bool QuoteQualified(std::string_view name, const Dialect& dialect,
                    std::string* out) {
  size_t start = 0;
  for (;;) {
    const size_t dot = name.find('.', start);
    const std::string_view part = name.substr(
        start, dot == std::string_view::npos ? std::string_view::npos
                                             : dot - start);
    if (!QuoteIdentifier(part, dialect, out)) return false;
    if (dot == std::string_view::npos) return true;
    out->push_back('.');
    start = dot + 1;
  }
}

std::string TrimQuery(std::string_view query) {
  const std::string_view body = SkipLeading(query);
  if (!StartsWithWord(body, "SELECT") && !StartsWithWord(body, "WITH")) {
    return {};
  }
  while (!query.empty() && (IsSpace(query.back()) || query.back() == ';')) {
    query.remove_suffix(1);
  }
  return std::string(query);
}

std::string BuildReadSql(const ReadSql& r, const Dialect& dialect) {
  std::string sql = "SELECT ";
  if (dialect.top && r.limit != 0) {
    sql += "TOP (";
    sql += std::to_string(r.limit);
    sql += ") ";
  }
  std::string cursor;
  if (!r.cursor_column.empty() &&
      !QuoteIdentifier(r.cursor_column, dialect, &cursor)) {
    return {};
  }
  if (!r.table.empty()) {
    if (r.columns == nullptr || r.columns->empty()) {
      sql += '*';
    } else {
      for (size_t i = 0; i < r.columns->size(); ++i) {
        if (i != 0) sql += ", ";
        if (!QuoteIdentifier((*r.columns)[i], dialect, &sql)) return {};
      }
    }
    sql += " FROM ";
    if (!QuoteQualified(r.table, dialect, &sql)) return {};
  } else {
    const std::string body = TrimQuery(r.query);
    if (body.empty()) return {};
    // SQL Server takes no WITH inside a derived table.
    if (dialect.top && StartsWithWord(SkipLeading(body), "WITH")) return {};
    // The newline ends a "--" comment the query may close with.
    sql += "* FROM (";
    sql += body;
    sql += "\n) AS fbmq_q";
  }
  if (!cursor.empty()) {
    sql += " WHERE ";
    sql += cursor;
    if (r.has_after) {
      sql += " > ";
      sql += dialect.placeholder(1);
    } else {
      sql += " IS NOT NULL";
    }
    sql += " ORDER BY ";
    sql += cursor;
  }
  if (r.limit != 0 && !dialect.top) {
    sql += " LIMIT ";
    sql += std::to_string(r.limit);
  }
  return sql;
}

}  // namespace fbmq::internal
