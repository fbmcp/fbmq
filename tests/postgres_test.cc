// Author: Ioannis Brant-Ioannidis

// The PostgreSQL driver, against a real server (FBMQ_TEST_POSTGRES; see
// tests/CMakeLists.txt). Each test works in a schema of its own.

#include <libpq-fe.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "fbmq/fbmq.h"
#include "fbmq/fbmq_c.h"
#include "gtest/gtest.h"

namespace fbmq {
namespace {

std::string ServerInfo() {
  const char* v = std::getenv("FBMQ_TEST_POSTGRES");
  return v != nullptr ? v : "";
}

// A schema of its own, created with write access and dropped at the end.
class TestPg {
 public:
  explicit TestPg(const std::string& sql) {
    static std::atomic<int> counter{0};
    schema_ = "fbmq_t_" + std::to_string(::getpid()) + "_" +
              std::to_string(counter++);
    Exec("DROP SCHEMA IF EXISTS " + schema_ + " CASCADE; CREATE SCHEMA " +
         schema_ + "; SET search_path TO " + schema_ + "; " + sql);
  }
  ~TestPg() { Exec("DROP SCHEMA IF EXISTS " + schema_ + " CASCADE"); }
  TestPg(const TestPg&) = delete;
  TestPg& operator=(const TestPg&) = delete;

  // What fbmq connects with: the server, with this schema on the path.
  std::string connection() const {
    return ServerInfo() + " options='-c search_path=" + schema_ + "'";
  }

  // Runs SQL in the schema with write access; returns the first value of
  // the last result.
  std::string Exec(const std::string& sql) const {
    PGconn* c = PQconnectdb(ServerInfo().c_str());
    std::string out;
    if (PQstatus(c) != CONNECTION_OK) {
      ADD_FAILURE() << "Cannot reach the test server (FBMQ_TEST_POSTGRES): "
                    << PQerrorMessage(c);
    } else {
      PQsetNoticeProcessor(c, [](void*, const char*) {}, nullptr);
      PGresult* r = PQexec(
          c, ("SET search_path TO " + schema_ + "; " + sql).c_str());
      const ExecStatusType st = PQresultStatus(r);
      if (st != PGRES_COMMAND_OK && st != PGRES_TUPLES_OK) {
        ADD_FAILURE() << PQresultErrorMessage(r) << "\n" << sql;
      } else if (st == PGRES_TUPLES_OK && PQntuples(r) > 0) {
        out = PQgetvalue(r, 0, 0);
      }
      PQclear(r);
    }
    PQfinish(c);
    return out;
  }

  SessionSpec Spec(std::string table) const {
    SessionSpec spec;
    spec.source.driver = "postgres";
    spec.source.connection = connection();
    spec.source.table = std::move(table);
    return spec;
  }

 private:
  std::string schema_;
};

std::unique_ptr<Session> MustCreate(const Context& ctx, SessionSpec spec) {
  Result<std::unique_ptr<Session>> s = Session::Create(ctx, std::move(spec));
  EXPECT_TRUE(s.ok()) << StatusCodeName(s.status().code());
  return s.ok() ? std::move(*s) : nullptr;
}

std::vector<std::string> Rows(const Results& r) {
  std::vector<std::string> out;
  for (const RecordBatch& b : r.batches()) {
    for (size_t i = 0; i < b.size(); ++i) {
      std::string row;
      for (uint32_t a = b.attr_begin(i); a < b.attr_begin(i) + b.attr_count(i);
           ++a) {
        if (!row.empty()) row += ';';
        row += std::string(b.attr_key(a)) + "=" + std::string(b.attr_value(a));
      }
      out.push_back(std::move(row));
    }
  }
  return out;
}

using V = std::vector<std::string>;

TEST(PostgresTest, TheDriverIsBuiltIn) {
  EXPECT_EQ(fbmq_has_driver("postgres"), 1);
  ASSERT_FALSE(ServerInfo().empty())
      << "Set FBMQ_TEST_POSTGRES, or install PostgreSQL so the tests can "
         "start a server.";
}

TEST(PostgresTest, ValuesOfEachType) {
  TestPg db(
      "CREATE TABLE v (i int4, b int8, n numeric, f float8, ok bool, s text,"
      " vc varchar(10), raw bytea, tz timestamptz, ts timestamp, d date,"
      " j jsonb, u uuid, nothing text);"
      "INSERT INTO v VALUES (1, 9000000000, 12.50, 0.1, true, 'a\"b',"
      " 'x', '\\x00ff1a', '2026-11-29 12:00:01.5+02', '2026-11-29 10:00:01',"
      " '2026-11-29', '{\"k\": [1, 2]}',"
      " 'a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11', NULL);");
  Context ctx;
  auto s = MustCreate(ctx, db.Spec("v"));
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r),
            V{"i=1;b=9000000000;n=12.50;f=0.1;ok=true;s=a\"b;vc=x;raw=00ff1a;"
              "tz=2026-11-29 10:00:01.5+00;ts=2026-11-29 10:00:01;"
              "d=2026-11-29;j={\"k\": [1, 2]};"
              "u=a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11"});
  EXPECT_EQ(r.batches()[0].raw(0),
            R"({"i":1,"b":9000000000,"n":12.50,"f":0.1,"ok":true,)"
            R"("s":"a\"b","vc":"x","raw":"00ff1a",)"
            R"("tz":"2026-11-29 10:00:01.5+00","ts":"2026-11-29 10:00:01",)"
            R"("d":"2026-11-29","j":"{\"k\": [1, 2]}",)"
            R"("u":"a0eebc99-9c0b-4ef8-bb6d-6bb9bd380a11","nothing":null})");
}

TEST(PostgresTest, Times) {
  TestPg db(
      "CREATE TABLE t (id int, tz timestamptz, ts timestamp, ms bigint,"
      " f float8);"
      "INSERT INTO t VALUES (1, '2026-11-29 10:00:01Z', '2026-11-29 11:00:01',"
      " 1795946401000, 1795946401.25), (2, NULL, NULL, NULL, NULL),"
      " (3, 'infinity', 'infinity', NULL, 'NaN');");
  constexpr int64_t k10h01 = 1795946401000000000;
  Context ctx;
  SessionSpec spec = db.Spec("t");
  spec.source.time_column = "tz";
  Results r = MustCreate(ctx, spec)->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  const RecordBatch& b = r.batches()[0];
  EXPECT_EQ(b.timestamp_ns(0), k10h01);
  EXPECT_EQ(b.time_flags(0), kTimePresent | kTimeHasZone);
  EXPECT_FALSE(b.has_time(1));
  EXPECT_FALSE(b.has_time(2));
  EXPECT_EQ(r.bad_times(), 1u);  // infinity

  spec.source.time_column = "ts";
  spec.source.time_offset_minutes = 60;
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.batches()[0].timestamp_ns(0), k10h01);
  EXPECT_EQ(r.batches()[0].time_flags(0), kTimePresent);

  spec.source.time_column = "ms";
  spec.source.time_unit = TimeUnit::kMilliseconds;
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.batches()[0].timestamp_ns(0), k10h01);

  spec.source.time_column = "f";
  spec.source.time_unit = TimeUnit::kSeconds;
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.batches()[0].timestamp_ns(0), k10h01 + 250000000);
  EXPECT_EQ(r.bad_times(), 1u);  // NaN
}

TEST(PostgresTest, TheCursorReadsOnlyNewRows) {
  TestPg db(
      "CREATE TABLE o (id bigint, status text, at timestamptz);"
      "INSERT INTO o SELECT g, CASE WHEN g % 2 = 0 THEN 'failed' ELSE 'ok'"
      " END, '2026-11-29 10:00:00Z'::timestamptz + g * interval '1 second'"
      " FROM generate_series(1, 5) g;");
  Context ctx;
  SessionSpec spec = db.Spec("o");
  spec.source.cursor_column = "id";
  spec.filter = Filter::AttrEquals("status", "failed");
  auto s = MustCreate(ctx, spec);
  EXPECT_EQ(s->Sql({.after = "i:1"}),
            "SELECT * FROM \"o\" WHERE \"id\" > $1 ORDER BY \"id\"");
  Results first = s->Read({.max_rows = 3});
  ASSERT_TRUE(first.ok()) << first.error();
  EXPECT_EQ(first.rows_seen(), 3u);
  EXPECT_EQ(first.rows_matched(), 1u);
  EXPECT_EQ(*first.cursor(), "i:3");
  Results next = s->Read({.after = first.cursor()});
  EXPECT_EQ(next.rows_seen(), 2u);
  EXPECT_EQ(*next.cursor(), "i:5");
  db.Exec("INSERT INTO o VALUES (6, 'failed', now())");
  EXPECT_EQ(s->Read({.after = next.cursor()}).rows_matched(), 1u);

  // A time cursor: the server gives the parameter the column's type.
  spec.source.cursor_column = "at";
  spec.filter = Filter::All();
  auto by_time = MustCreate(ctx, spec);
  Results t = by_time->Read({.max_rows = 2});
  ASSERT_TRUE(t.ok()) << t.error();
  EXPECT_EQ(*t.cursor(), "t:2026-11-29 10:00:02+00");
  EXPECT_EQ(by_time->Read({.after = t.cursor()}).rows_seen(), 4u);

  // A computed column in a query.
  spec.source.table.clear();
  spec.source.query = "SELECT id * 10 AS k, id / 3.0 AS q FROM o";
  spec.source.cursor_column = "k";
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = "i:40"}).rows_seen(), 2u);
  // A numeric cursor keeps every digit.
  spec.source.cursor_column = "q";
  Results q = MustCreate(ctx, spec)->Read({.max_rows = 1});
  EXPECT_EQ(*q.cursor(), "r:0.33333333333333333333");
  EXPECT_EQ(MustCreate(ctx, spec)->Read({.after = q.cursor()}).rows_seen(),
            5u);
}

TEST(PostgresTest, ANaNOrInfinityCursorStillWorks) {
  TestPg db(
      "CREATE TABLE f (v float8);"
      "INSERT INTO f VALUES (1.5), ('Infinity'), ('NaN');");
  Context ctx;
  SessionSpec spec = db.Spec("f");
  spec.source.cursor_column = "v";
  auto s = MustCreate(ctx, spec);
  Results two = s->Read({.max_rows = 2});
  EXPECT_EQ(*two.cursor(), "r:Infinity");
  Results last = s->Read({.after = two.cursor()});
  ASSERT_TRUE(last.ok()) << last.error();
  EXPECT_EQ(last.rows_seen(), 1u);
  EXPECT_EQ(*last.cursor(), "r:NaN");
  // NaN sorts after every number, so nothing comes after it.
  Results none = s->Read({.after = last.cursor()});
  EXPECT_TRUE(none.ok()) << none.error();
  EXPECT_EQ(none.rows_seen(), 0u);
}

TEST(PostgresTest, RowsComeInBatchesAndAStopCancels) {
  TestPg db(
      "CREATE TABLE n (i int PRIMARY KEY);"
      "INSERT INTO n SELECT generate_series(1, 10000);");
  Context ctx;
  SessionSpec spec = db.Spec("n");
  spec.source.cursor_column = "i";
  auto s = MustCreate(ctx, spec);
  std::vector<size_t> sizes;
  Results all = s->Read({}, [&](const RecordBatch& b) {
    sizes.push_back(b.size());
    return Action::kContinue;
  });
  ASSERT_TRUE(all.ok()) << all.error();
  EXPECT_EQ(sizes, (std::vector<size_t>{4096, 4096, 1808}));
  EXPECT_EQ(*all.cursor(), "i:10000");

  Results stopped =
      s->Read({}, [](const RecordBatch&) { return Action::kStopAll; });
  EXPECT_EQ(stopped.status().code(), StatusCode::kCancelled);
  EXPECT_EQ(*stopped.cursor(), "i:4096");
  // The next read is unaffected.
  EXPECT_EQ(s->Read({.after = stopped.cursor()}).rows_seen(), 5904u);
}

TEST(PostgresTest, FiltersAndTags) {
  TestPg db(
      "CREATE TABLE log (id int, level text, msg text);"
      "INSERT INTO log VALUES (1, 'INFO', 'started'), (2, 'WARN', 'slow'),"
      " (3, 'ERROR', 'timeout after 30s'), (4, 'error', 'disk full');");
  Context ctx;
  SessionSpec spec = db.Spec("log");
  spec.filter = Filter::AttrEquals("level", "error", Case::kInsensitive);
  spec.tags = {Filter::Contains("\"msg\":\"slow\"")};
  auto s = MustCreate(ctx, spec);
  Results r = s->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(r.record_count(), 3u);
  EXPECT_EQ(r.rows_matched(), 2u);
  EXPECT_EQ(r.rows_tagged(), 1u);
  EXPECT_EQ(r.batches()[0].tag_masks()[0], 2u);
}

TEST(PostgresTest, NothingCanWrite) {
  TestPg db(
      "CREATE TABLE t (id int, \"we\"\"ird\" text);"
      "INSERT INTO t VALUES (1, 'a');"
      "CREATE TABLE \"x; DROP TABLE t; --\" (v text);"
      "INSERT INTO \"x; DROP TABLE t; --\" VALUES ('ok');"
      "CREATE SEQUENCE s;");
  Context ctx;
  Results r = MustCreate(ctx, db.Spec("x; DROP TABLE t; --"))->Read();
  ASSERT_TRUE(r.ok()) << r.error();
  EXPECT_EQ(Rows(r), V{"v=ok"});

  SessionSpec spec = db.Spec("t");
  spec.source.columns = {"we\"ird"};
  EXPECT_EQ(Rows(MustCreate(ctx, spec)->Read()), V{"we\"ird=a"});
  spec.source.columns = {"id\" FROM t; DROP TABLE t; --"};
  EXPECT_EQ(MustCreate(ctx, spec)->Read().status().code(),
            StatusCode::kSourceError);
  spec.source.columns.clear();
  spec.source.cursor_column = "id";
  r = MustCreate(ctx, spec)->Read({.after = "t:0; DROP TABLE t"});
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);  // not an integer

  const std::vector<std::string> refused = {
      "SELECT 1; DELETE FROM t",
      "WITH d AS (DELETE FROM t RETURNING *) SELECT * FROM d",
      "SELECT nextval('s')",
      "SELECT set_config('transaction_read_only', 'off', true)",
      "SELECT 1\n) AS a; DROP TABLE t; SELECT * FROM (SELECT 1",
      "SELECT * FROM t FOR UPDATE",
  };
  for (const std::string& q : refused) {
    SessionSpec qs = db.Spec("");
    qs.source.table.clear();
    qs.source.query = q;
    auto s = MustCreate(ctx, qs);
    ASSERT_NE(s, nullptr) << q;
    Results qr = s->Read();
    EXPECT_FALSE(qr.ok()) << q;
  }
  EXPECT_EQ(db.Exec("SELECT count(*) FROM t"), "1");
  EXPECT_EQ(db.Exec("SELECT last_value FROM s"), "1");
  EXPECT_EQ(db.Exec("SELECT is_called::text FROM s"), "false");
}

TEST(PostgresTest, ErrorsCarryTheServerMessage) {
  TestPg db("CREATE TABLE t (a int);");
  Context ctx;
  SessionSpec spec = db.Spec("nope");
  Results r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_NE(r.error().find("does not exist"), std::string::npos) << r.error();

  spec.source.table = "t";
  spec.source.columns = {"A"};  // Quoted, so case matters.
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);

  spec.source.connection = "host=/nonexistent port=1 user=fbmq";
  spec.source.columns.clear();
  r = MustCreate(ctx, spec)->Read();
  EXPECT_EQ(r.status().code(), StatusCode::kSourceError);
  EXPECT_FALSE(r.error().empty());
}

TEST(PostgresTest, TheConnectionMustNameItsHostAndUsesNoFiles) {
  TestPg db("CREATE TABLE t (a int);");
  Context ctx;
  SessionSpec spec = db.Spec("t");
  for (const char* bad :
       {"dbname=x user=fbmq", "host=db service=prod", "host=db passfile=/tmp/p",
        "postgresql:///x?user=fbmq"}) {
    spec.source.connection = bad;
    Results r = MustCreate(ctx, spec)->Read();
    EXPECT_NE(r.status().code(), StatusCode::kOk) << bad;
    EXPECT_FALSE(r.error().empty()) << bad;
  }
  spec.source.connection = "host=db port=1 user=fbmq dbname=x 'unbalanced";
  EXPECT_NE(MustCreate(ctx, spec)->Read().status().code(), StatusCode::kOk);
}

TEST(PostgresTest, OneSessionReadsFromSeveralThreads) {
  TestPg db(
      "CREATE TABLE n (i int, s text);"
      "INSERT INTO n SELECT g, 'row ' || g FROM generate_series(1, 20000) g;");
  Context ctx;
  SessionSpec spec = db.Spec("n");
  spec.source.cursor_column = "i";
  spec.filter = Filter::AttrContains("s", "99");
  auto s = MustCreate(ctx, spec);
  const std::vector<std::string> expected = Rows(s->Read());
  ASSERT_FALSE(expected.empty());
  std::vector<std::vector<std::string>> got(4);
  std::vector<std::thread> threads;
  for (size_t t = 0; t < got.size(); ++t) {
    threads.emplace_back([&, t] { got[t] = Rows(s->Read()); });
  }
  for (std::thread& t : threads) t.join();
  for (const auto& rows : got) EXPECT_EQ(rows, expected);
}

}  // namespace
}  // namespace fbmq
