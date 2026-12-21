// Author: Ioannis Brant-Ioannidis

#include "src/engine/sql.h"

#include <string>
#include <vector>

#include "gtest/gtest.h"

namespace fbmq::internal {
namespace {

const Dialect& kDialect = DialectFor("sqlite");

TEST(SqlTest, QuotesNames) {
  std::string out;
  EXPECT_TRUE(QuoteIdentifier("a\"b", kDialect, &out));
  EXPECT_EQ(out, "\"a\"\"b\"");
  out.clear();
  EXPECT_TRUE(QuoteQualified("main.orders", kDialect, &out));
  EXPECT_EQ(out, "\"main\".\"orders\"");
  out.clear();
  EXPECT_FALSE(QuoteIdentifier("", kDialect, &out));
  EXPECT_FALSE(QuoteQualified("main.", kDialect, &out));
  EXPECT_FALSE(QuoteIdentifier(std::string_view("a\0b", 3), kDialect, &out));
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

TEST(SqlTest, QuotesAndLimitsInEachDialect) {
  const std::vector<std::string> cols = {"a`b", "c]d"};
  ReadSql r;
  r.table = "dbo.log";
  r.columns = &cols;
  r.cursor_column = "id";
  r.has_after = true;
  r.limit = 10;
  EXPECT_EQ(BuildReadSql(r, DialectFor("postgres")),
            "SELECT \"a`b\", \"c]d\" FROM \"dbo\".\"log\" WHERE \"id\" > $1 "
            "ORDER BY \"id\" LIMIT 10");
  EXPECT_EQ(BuildReadSql(r, DialectFor("duckdb")),
            "SELECT \"a`b\", \"c]d\" FROM \"dbo\".\"log\" WHERE \"id\" > $1 "
            "ORDER BY \"id\" LIMIT 10");
  EXPECT_EQ(BuildReadSql(r, DialectFor("mysql")),
            "SELECT `a``b`, `c]d` FROM `dbo`.`log` WHERE `id` > ? ORDER BY "
            "`id` LIMIT 10");
  EXPECT_EQ(BuildReadSql(r, DialectFor("sqlserver")),
            "SELECT TOP (10) [a`b], [c]]d] FROM [dbo].[log] WHERE [id] > ? "
            "ORDER BY [id]");
}

TEST(SqlTest, SqlServerWrapsNoWith) {
  ReadSql r;
  r.query = "SELECT a FROM t";
  EXPECT_EQ(BuildReadSql(r, DialectFor("sqlserver")),
            "SELECT * FROM (SELECT a FROM t\n) AS fbmq_q");
  r.query = "/* x */ WITH q AS (SELECT 1 AS a) SELECT a FROM q";
  EXPECT_EQ(BuildReadSql(r, DialectFor("sqlserver")), "");
  EXPECT_NE(BuildReadSql(r, DialectFor("mysql")), "");
}

}  // namespace
}  // namespace fbmq::internal
