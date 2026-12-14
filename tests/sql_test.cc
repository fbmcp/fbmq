// Author: Ioannis Brant-Ioannidis

#include "src/engine/sql.h"

#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace fbmq::internal {
namespace {

const Dialect kDialect{+[](int n) { return "?" + std::to_string(n); }};

TEST(SqlTest, QuotesNames) {
  std::string out;
  EXPECT_TRUE(QuoteIdentifier("a\"b", &out));
  EXPECT_EQ(out, "\"a\"\"b\"");
  out.clear();
  EXPECT_TRUE(QuoteQualified("main.orders", &out));
  EXPECT_EQ(out, "\"main\".\"orders\"");
  out.clear();
  EXPECT_FALSE(QuoteIdentifier("", &out));
  EXPECT_FALSE(QuoteQualified("main.", &out));
  EXPECT_FALSE(QuoteIdentifier(std::string_view("a\0b", 3), &out));
}

TEST(SqlTest, BuildsTableReads) {
  const std::vector<std::string> cols = {"id", "msg"};
  ReadSql r;
  r.table = "log";
  r.columns = &cols;
  EXPECT_EQ(BuildReadSql(r, kDialect), "SELECT \"id\", \"msg\" FROM \"log\"");
  r.cursor_column = "id";
  r.has_after = true;
  r.limit = 500;
  EXPECT_EQ(BuildReadSql(r, kDialect),
            "SELECT \"id\", \"msg\" FROM \"log\" WHERE \"id\" > ?1 ORDER BY "
            "\"id\" LIMIT 500");
}

TEST(SqlTest, WrapsQueries) {
  ReadSql r;
  r.query = "select a from t -- note;\n;; ";
  r.cursor_column = "a";
  EXPECT_EQ(BuildReadSql(r, kDialect),
            "SELECT * FROM (select a from t -- note\n) AS fbmq_q WHERE "
            "\"a\" IS NOT NULL ORDER BY \"a\"");
  EXPECT_EQ(TrimQuery("/* x */ WITH q AS (SELECT 1) SELECT * FROM q;"),
            "/* x */ WITH q AS (SELECT 1) SELECT * FROM q");
  EXPECT_EQ(TrimQuery("SELECTED"), "");
  EXPECT_EQ(TrimQuery("delete from t"), "");
  EXPECT_EQ(TrimQuery("-- only a comment"), "");
}

}  // namespace
}  // namespace fbmq::internal
