// Author: Ioannis Brant-Ioannidis

// Reading rows: tables, queries, the cursor, limits, values, raw text and
// times.

#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "tests/test_db.h"

#include "fbmq/fbmq.h"

namespace fbmq {
namespace {

const char* kOrders =
    "CREATE TABLE orders (id INTEGER PRIMARY KEY, status TEXT, amount REAL,"
    " created_at TEXT, note TEXT);"
    "INSERT INTO orders VALUES (1, 'ok', 10.5, '2026-11-29T10:00:00Z', NULL);"
    "INSERT INTO orders VALUES (2, 'failed', 3, '2026-11-29 11:30:00', 'x');"
    "INSERT INTO orders VALUES (3, 'ok', NULL, 'yesterday', 'a\"b');"
    "INSERT INTO orders VALUES (4, 'failed', 7.25, '2026-11-30', NULL);";

SessionSpec Orders(const TestDb& db) {
  SessionSpec spec;
  spec.source.driver = "sqlite";
  spec.source.connection = db.path();
  spec.source.table = "orders";
  return spec;
}

TEST(ReadTest, ReadsEveryRowOfATableAsRecords) {
  TestDb db("table", kOrders);
  Context ctx;
  auto s = MustCreate(ctx, Orders(db));
  ASSERT_NE(s, nullptr);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.rows_seen(), 4u);
  EXPECT_EQ(r.rows_matched(), 4u);
  // NULL columns are left out; every value is text.
  EXPECT_EQ(Rows(r),
            (std::vector<std::string>{
                "id=1;status=ok;amount=10.5;created_at=2026-11-29T10:00:00Z",
                "id=2;status=failed;amount=3.0;created_at=2026-11-29 "
                "11:30:00;note=x",
                "id=3;status=ok;created_at=yesterday;note=a\"b",
                "id=4;status=failed;amount=7.25;created_at=2026-11-30"}));
  const RecordBatch& b = r.batches()[0];
  EXPECT_EQ(b.line_number(0), 1u);
  EXPECT_EQ(b.line_number(3), 4u);
  EXPECT_EQ(b.byte_offset(2), 0u);
  EXPECT_FALSE(b.has_time(0));
}

TEST(ReadTest, RawTextIsTheRowAsJson) {
  TestDb db("raw", kOrders);
  Context ctx;
  auto s = MustCreate(ctx, Orders(db));
  Results r = s->Read();
  ASSERT_TRUE(r.ok());
  const RecordBatch& b = r.batches()[0];
  EXPECT_EQ(b.raw(0), R"({"id":1,"status":"ok","amount":10.5,)"
                      R"("created_at":"2026-11-29T10:00:00Z","note":null})");
  EXPECT_EQ(b.raw(2), R"({"id":3,"status":"ok","amount":null,)"
                      R"("created_at":"yesterday","note":"a\"b"})");
  // The attribute holds the value itself, not its JSON form.
  EXPECT_EQ(b.attribute(2, "note"), "a\"b");
}

TEST(ReadTest, RawNoneLeavesRawEmptyAndRefusesRawFilters) {
  TestDb db("rawnone", kOrders);
  Context ctx;
  SessionSpec spec = Orders(db);
  spec.raw = RawText::kNone;
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.batches()[0].raw(0), "");
  EXPECT_EQ(r.batches()[0].attribute(0, "status"), "ok");

  spec.filter = Filter::Contains("failed");
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kUnsupported);
  spec.filter = Filter::All();
  spec.tags = {Filter::Regex("x")};
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kUnsupported);
}

TEST(ReadTest, ColumnsPickAndOrderTheAttributes) {
  TestDb db("columns", kOrders);
  Context ctx;
  SessionSpec spec = Orders(db);
  spec.source.columns = {"status", "id"};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read({.max_rows = 2});
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r),
            (std::vector<std::string>{"status=ok;id=1", "status=failed;id=2"}));
  EXPECT_EQ(s->Sql({.max_rows = 2}),
            "SELECT \"status\", \"id\" FROM \"orders\" LIMIT 2");
}

TEST(ReadTest, AQueryIsReadLikeATable) {
  TestDb db("query", kOrders);
  Context ctx;
  SessionSpec spec = Orders(db);
  spec.source.table.clear();
  spec.source.query =
      "  -- failed orders\n SELECT id, upper(status) AS s FROM orders"
      " WHERE status = 'failed';  ";
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r),
            (std::vector<std::string>{"id=2;s=FAILED", "id=4;s=FAILED"}));
}

TEST(ReadTest, TheCursorReadsOnlyNewRowsInOrder) {
  TestDb db("cursor", kOrders);
  Context ctx;
  SessionSpec spec = Orders(db);
  spec.source.cursor_column = "id";
  spec.filter = Filter::AttrEquals("status", "failed");
  auto s = MustCreate(ctx, spec);

  Results first = s->Read({.max_rows = 3});
  ASSERT_TRUE(first.ok()) << first.error();
  EXPECT_EQ(first.rows_seen(), 3u);
  EXPECT_EQ(first.rows_matched(), 1u);
  // The cursor is the last row read, kept or not.
  ASSERT_TRUE(first.cursor().has_value());
  EXPECT_EQ(*first.cursor(), "i:3");

  Results next = s->Read({.after = first.cursor()});
  ASSERT_TRUE(next.ok()) << next.error();
  EXPECT_EQ(next.rows_seen(), 1u);
  EXPECT_EQ(Rows(next),
            (std::vector<std::string>{
                "id=4;status=failed;amount=7.25;created_at=2026-11-30"}));
  EXPECT_EQ(*next.cursor(), "i:4");

  // New rows appear after the cursor.
  db.Exec("INSERT INTO orders VALUES (5, 'failed', 1, '2026-12-01', NULL);");
  Results later = s->Read({.after = next.cursor()});
  EXPECT_EQ(later.rows_seen(), 1u);
  EXPECT_EQ(*later.cursor(), "i:5");
  Results none = s->Read({.after = later.cursor()});
  EXPECT_EQ(none.rows_seen(), 0u);
  EXPECT_FALSE(none.cursor().has_value());

  EXPECT_EQ(s->Sql({.after = "4"}),
            "SELECT * FROM \"orders\" WHERE \"id\" > ?1 ORDER BY \"id\"");
  EXPECT_EQ(s->Sql(),
            "SELECT * FROM \"orders\" WHERE \"id\" IS NOT NULL "
            "ORDER BY \"id\"");
}

TEST(ReadTest, ACursorKeepsItsType) {
  TestDb db("cursortype",
            "CREATE TABLE m (id INTEGER, score REAL, code TEXT);"
            "INSERT INTO m VALUES (9, 1.5, '007'), (10, 2.25, '010'),"
            " (11, 10.0, '100');");
  Context ctx;
  SessionSpec spec;
  // Computed columns have no type affinity: a number compared with text
  // would always be smaller.
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .query = "SELECT id * 1 AS k, score + 0 AS s, code FROM m",
                 .cursor_column = "k"};
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = "i:9"}).rows_seen(), 2u);
  spec.source.cursor_column = "s";
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = "r:2.25"}).rows_seen(), 1u);
  Results r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(*r.cursor(), "r:10");
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = *r.cursor()}).rows_seen(),
            0u);
  // Text with leading zeros stays text.
  spec.source.cursor_column = "code";
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = "t:007"}).rows_seen(), 2u);
}

TEST(ReadTest, ARealCursorIsExact) {
  TestDb db("realcursor",
            "CREATE TABLE f (v REAL);"
            "INSERT INTO f VALUES (0.1 + 0.2), (0.30000000000000010);");
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "f",
                 .cursor_column = "v"};
  auto s = MustCreate(ctx, spec);
  Results first = s->Read({.max_rows = 1});
  // SQLite prints this value as 0.3, which would read it again.
  EXPECT_EQ(*first.cursor(), "r:0.30000000000000004");
  Results next = s->Read({.after = first.cursor()});
  EXPECT_EQ(next.rows_seen(), 1u);
}

TEST(ReadTest, AnInfinityCursorStillWorks) {
  TestDb db("infcursor",
            "CREATE TABLE f (v REAL);"
            "INSERT INTO f VALUES (1.5), (9e999), (-9e999);");
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "f",
                 .cursor_column = "v"};
  auto s = MustCreate(ctx, spec);
  Results first = s->Read({.max_rows = 1});
  EXPECT_EQ(*first.cursor(), "r:-Infinity");
  Results rest = s->Read({.after = first.cursor()});
  ASSERT_TRUE(rest.ok()) << rest.error();
  EXPECT_EQ(rest.rows_seen(), 2u);
  EXPECT_EQ(*rest.cursor(), "r:Infinity");
  EXPECT_EQ(s->Read({.after = rest.cursor()}).rows_seen(), 0u);
}

TEST(ReadTest, AfterMustBeACursorFbmqReturned) {
  TestDb db("badcursor", kOrders);
  Context ctx;
  SessionSpec spec = Orders(db);
  spec.source.cursor_column = "id";
  auto s = MustCreate(ctx, spec);
  for (const char* bad : {"3", "x:3", "i:3.5", "i:", "r:abc", ""}) {
    EXPECT_EQ(s->Read({.after = bad}).status().code(),
              StatusCode::kInvalidArgument)
        << bad;
  }
  EXPECT_EQ(s->Read({.after = "t:"}).rows_seen(), 0u);
}

TEST(ReadTest, NoCursorAfterAnErrorOrForABlob) {
  TestDb db("cursorerr",
            "CREATE TABLE e (id INTEGER PRIMARY KEY, b BLOB);"
            "INSERT INTO e VALUES (1, x'01'), (2, x'02');");
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "e",
                 .cursor_column = "b"};
  Results r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kInvalidArgument);
  EXPECT_FALSE(r.cursor().has_value());
  // A row that fails half way through the read.
  spec.source.table.clear();
  spec.source.query =
      "SELECT id, json(CASE WHEN id = 2 THEN 'x' ELSE '1' END) AS v "
      "FROM e";
  spec.source.cursor_column = "id";
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_EQ(r.rows_seen(), 1u);
  EXPECT_FALSE(r.cursor().has_value());
}

TEST(ReadTest, AfterNeedsACursorColumn) {
  TestDb db("nocursor", kOrders);
  Context ctx;
  auto s = MustCreate(ctx, Orders(db));
  Results r = s->Read({.after = "1"});
  EXPECT_EQ(r.status().code(), StatusCode::kInvalidArgument);
}

TEST(ReadTest, TimesComeFromTextNumbersOrAZoneOffset) {
  TestDb db("times",
            "CREATE TABLE ev (t, kind TEXT);"
            "INSERT INTO ev VALUES ('2026-11-29T10:00:01.5Z', 'iso');"
            "INSERT INTO ev VALUES ('2026-11-29 10:00:01', 'naive');"
            "INSERT INTO ev VALUES ('2026-11-29T12:00:01+02:00', 'offset');"
            "INSERT INTO ev VALUES (1795946401000, 'ms');"
            "INSERT INTO ev VALUES ('soon', 'bad');"
            "INSERT INTO ev VALUES (NULL, 'none');");
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "ev",
                 .time_column = "t",
                 .time_unit = TimeUnit::kMilliseconds,
                 .time_offset_minutes = 60};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  const RecordBatch& b = r.batches()[0];
  ASSERT_EQ(b.size(), 6u);
  constexpr int64_t k10h01 = 1795946401000000000;  // 2026-11-29T10:00:01Z
  EXPECT_EQ(b.timestamp_ns(0), k10h01 + 500000000);
  EXPECT_EQ(b.time_flags(0), kTimePresent | kTimeHasZone);
  // No zone written: one hour east of UTC.
  EXPECT_EQ(b.timestamp_ns(1), k10h01 - 3600000000000);
  EXPECT_EQ(b.time_flags(1), kTimePresent);
  EXPECT_EQ(b.timestamp_ns(2), k10h01);
  EXPECT_EQ(b.timestamp_ns(3), k10h01);
  EXPECT_EQ(b.time_flags(3), kTimePresent | kTimeEpoch);
  EXPECT_FALSE(b.has_time(4));
  EXPECT_FALSE(b.has_time(5));
  // The bad time is counted; NULL is no time, not a bad one.
  EXPECT_EQ(r.bad_times(), 1u);

  spec.filter = Filter::TimeRange(k10h01, k10h01 + 1);
  auto in_range = MustCreate(ctx, spec);
  EXPECT_EQ(in_range->Read().rows_matched(), 2u);
}

TEST(ReadTest, BlobsAreHex) {
  TestDb db("blob",
            "CREATE TABLE b (v BLOB); INSERT INTO b VALUES (x'00ff1a');");
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite", .connection = db.path(), .table = "b"};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok());
  EXPECT_EQ(r.batches()[0].raw(0), R"({"v":"00ff1a"})");
  EXPECT_EQ(r.batches()[0].attribute(0, "v"), "00ff1a");
}

TEST(ReadTest, CallbackModeDeliversBatchesAndCanStop) {
  std::string sql = "CREATE TABLE n (i INTEGER);";
  sql +=
      "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c "
      "WHERE x < 10000) INSERT INTO n SELECT x FROM c;";
  TestDb db("callback", sql);
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "n",
                 .cursor_column = "i"};
  auto s = MustCreate(ctx, spec);

  std::vector<size_t> sizes;
  Results all = s->Read({}, [&](const RecordBatch& b) {
    sizes.push_back(b.size());
    return Action::kContinue;
  });
  ASSERT_TRUE(all.ok());
  EXPECT_TRUE(all.batches().empty());
  EXPECT_EQ(sizes, (std::vector<size_t>{4096, 4096, 1808}));
  EXPECT_EQ(*all.cursor(), "i:10000");

  int calls = 0;
  Results stopped = s->Read({}, [&](const RecordBatch&) {
    ++calls;
    return Action::kStopAll;
  });
  EXPECT_EQ(stopped.status().code(), StatusCode::kCancelled);
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(stopped.rows_seen(), 4096u);
  // Every row read was delivered, so the cursor is safe to keep.
  EXPECT_EQ(*stopped.cursor(), "i:4096");
}

TEST(ReadTest, OneSessionReadsFromSeveralThreads) {
  std::string sql = "CREATE TABLE n (i INTEGER PRIMARY KEY, s TEXT);";
  sql +=
      "WITH RECURSIVE c(x) AS (SELECT 1 UNION ALL SELECT x + 1 FROM c "
      "WHERE x < 20000) INSERT INTO n SELECT x, 'row ' || x FROM c;";
  TestDb db("threads", sql);
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "sqlite",
                 .connection = db.path(),
                 .table = "n",
                 .cursor_column = "i"};
  spec.filter = Filter::Regex("7$", FieldRef::Attr("s")) ||
                Filter::AttrContains("s", "99");
  spec.tags = {Filter::AttrEquals("i", "5")};
  auto s = MustCreate(ctx, spec);
  const Results expected = s->Read();
  ASSERT_TRUE(expected.ok());
  std::vector<std::thread> threads;
  std::vector<std::vector<std::string>> got(4);
  for (size_t t = 0; t < got.size(); ++t) {
    threads.emplace_back([&, t] { got[t] = Rows(s->Read()); });
  }
  for (std::thread& t : threads) t.join();
  for (const auto& rows : got) EXPECT_EQ(rows, Rows(expected));
}

TEST(ReadTest, DatabaseErrorsCarryTheirMessage) {
  Context ctx;
  SessionSpec spec;
  spec.source = {
      .driver = "sqlite", .connection = "/nonexistent/x.db", .table = "t"};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_FALSE(r.error().empty());

  TestDb db("missingtable", "CREATE TABLE t (a);");
  spec.source.connection = db.path();
  spec.source.table = "nope";
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_NE(r.error().find("nope"), std::string::npos);

  spec.source.table = "t";
  spec.source.time_column = "missing";
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kInvalidArgument);
}

TEST(ReadTest, CreateChecksTheSpec) {
  Context ctx;
  SessionSpec spec;
  spec.source = {.driver = "nosuch", .table = "t"};
  EXPECT_EQ(Session::Create(ctx, spec).status().code(), StatusCode::kNotFound);
  spec.source.driver = "sqlite";
  spec.source.table.clear();
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kInvalidArgument);  // Neither table nor query.
  spec.source.table = "t";
  spec.source.query = "SELECT 1";
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kInvalidArgument);  // Both.
  spec.source.table.clear();
  spec.source.query = "DELETE FROM t";
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kInvalidArgument);  // Not a SELECT.
  spec.source.query = "SELECT 1";
  spec.source.columns = {"a"};
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kInvalidArgument);  // Columns go with a table.
  spec.source.columns.clear();
  spec.tags.assign(kMaxTags + 1, Filter::All());
  EXPECT_EQ(Session::Create(ctx, spec).status().code(),
            StatusCode::kLimitExceeded);
}

}  // namespace
}  // namespace fbmq
