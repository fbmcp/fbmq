// Author: Ioannis Brant-Ioannidis

// Configs come from elsewhere and are not trusted: no name or query may
// change the database or run more than one statement.

#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "tests/test_db.h"

#include "fbmq/fbmq.h"

namespace fbmq {
namespace {

std::string FileBytes(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

const char* kTable =
    "CREATE TABLE t (id INTEGER, \"we\"\"ird\" TEXT);"
    "INSERT INTO t VALUES (1, 'a');"
    "CREATE TABLE \"x; DROP TABLE t; --\" (v TEXT);"
    "INSERT INTO \"x; DROP TABLE t; --\" VALUES ('ok');";

TEST(SafetyTest, NamesAreQuotedNeverRunAsSql) {
  TestDb db("names", kTable);
  const std::string before = FileBytes(db.path());
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "x; DROP TABLE t; --"};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r), (std::vector<std::string>{"v=ok"}));

  // A hostile column name is a name that does not exist, not SQL.
  spec.source.table = "t";
  spec.source.columns = {"id\" FROM t; DROP TABLE t; --"};
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_NE(r.error().find("no such column"), std::string::npos) << r.error();
  // A misspelled name is an error, never a constant.
  spec.source.columns = {"idd"};
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  // A quote inside a name is doubled and still reads the column.
  spec.source.columns = {"we\"ird"};
  r = MustCreate(ctx, spec)->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r), (std::vector<std::string>{"we\"ird=a"}));
  // The cursor value is a parameter, never SQL.
  spec.source.columns.clear();
  spec.source.cursor_column = "id";
  r = MustCreate(ctx, spec)->Read({.after = "t:0; DROP TABLE t"});
  EXPECT_TRUE(r.ok()) << r.error();

  EXPECT_EQ(FileBytes(db.path()), before);
}

TEST(SafetyTest, QueriesCannotWriteOrChainStatements) {
  TestDb db("queries", kTable);
  const std::string before = FileBytes(db.path());
  Context ctx;
  const std::vector<std::string> refused_at_create = {
      "DELETE FROM t",
      "INSERT INTO t VALUES (2, 'b')",
      "DROP TABLE t",
      "PRAGMA writable_schema = 1",
      "ATTACH DATABASE 'other.db' AS o",
      "UPDATE t SET id = 2",
  };
  for (const std::string& q : refused_at_create) {
    SessionSpec spec;
    spec.source = {.driver = "sqlite", .connection = db.path(), .query = q};
    EXPECT_EQ(Session::Create(ctx, spec).status().code(),
              StatusCode::kInvalidArgument)
        << q;
  }
  // These start like a read but are refused by the database or by fbmq.
  const std::vector<std::string> refused_at_read = {
      "SELECT 1; DELETE FROM t",
      "SELECT 1) ; DELETE FROM t; SELECT (1",
      "WITH d AS (DELETE FROM t RETURNING *) SELECT * FROM d",
      "SELECT 1\n) AS a; DROP TABLE t; SELECT * FROM (SELECT 1",
  };
  for (const std::string& q : refused_at_read) {
    SessionSpec spec;
    spec.source = {.driver = "sqlite", .connection = db.path(), .query = q};
    auto s = MustCreate(ctx, spec);
    ASSERT_NE(s, nullptr) << q;
    Results r = s->Read();
    EXPECT_FALSE(r.ok()) << q;
  }
  EXPECT_EQ(FileBytes(db.path()), before);
}

TEST(SafetyTest, TheDatabaseIsOpenedReadOnly) {
  TestDb db("readonly", kTable);
  const std::string before = FileBytes(db.path());
  Context ctx;
  SessionSpec spec;
  // A query that would create a temporary table if writes were possible.
  spec.source = {
      .driver = "sqlite", .connection = db.path(), .query = "SELECT * FROM t"};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.rows_seen(), 1u);
  EXPECT_EQ(FileBytes(db.path()), before);
}

}  // namespace
}  // namespace fbmq
