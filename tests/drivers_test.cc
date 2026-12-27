// Author: Ioannis Brant-Ioannidis

// The DuckDB, MySQL/MariaDB and SQL Server drivers, called directly. Each
// test sets up its data with the database's own client, then reads it
// through the driver.
//
// MySQL, MariaDB and SQL Server need a server: FBMQ_TEST_MYSQL,
// FBMQ_TEST_MARIADB and FBMQ_TEST_SQLSERVER name one (a connection string
// for the driver, with a user that may create tables). Without one, its
// tests are skipped.

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

#include "src/core/conn_string.h"
#include "src/core/time.h"
#include "src/drivers/driver.h"
#include "src/engine/sql.h"

#if defined(FBMQ_WITH_DUCKDB)
#include <duckdb.h>
#endif
#if defined(FBMQ_WITH_MYSQL)
#include <mysql.h>
#endif
#if defined(FBMQ_WITH_SQLSERVER)
#include <sql.h>
#include <sqlext.h>
#endif

namespace fbmq::internal {
namespace {

struct Cell {
  ValueType type;
  std::string text;
  bool operator==(const Cell&) const = default;
};
using Table = std::vector<std::vector<Cell>>;

std::ostream& operator<<(std::ostream& os, const Cell& c) {
  return os << static_cast<int>(c.type) << ":" << c.text;
}

// Runs `sql` and reads every row; the cursor of the last row's column
// `cursor` (or -1) goes to *last.
Table ReadAll(Connection& conn, const std::string& sql,
              std::vector<Param> params = {}, std::string* error = nullptr,
              int cursor = -1, std::string* last = nullptr) {
  std::string e;
  Result<std::unique_ptr<Rows>> rows = conn.Query(sql, params, &e);
  if (error != nullptr) *error = e;
  if (!rows.ok()) return {};
  Table out;
  for (;;) {
    bool has = false;
    if (!(*rows)->Next(&has, &e).ok()) {
      if (error != nullptr) *error = e;
      ADD_FAILURE() << e;
      return out;
    }
    if (!has) return out;
    std::vector<Cell> row;
    for (size_t c = 0; c < (*rows)->column_count(); ++c) {
      row.push_back({(*rows)->type(c), std::string((*rows)->text(c))});
    }
    if (cursor >= 0 && last != nullptr) {
      *last = (*rows)->exact_text(static_cast<size_t>(cursor));
    }
    out.push_back(std::move(row));
  }
}

// A read that fails after its first rows must end with an error, never as a
// shorter result: the caller would move its cursor past rows never read.
void ExpectFailsPartway(Connection& conn, const std::string& sql) {
  std::string error;
  auto rows = conn.Query(sql, {}, &error);
  if (!rows.ok()) {
    EXPECT_FALSE(error.empty());
    return;  // Found before the first row: an error all the same.
  }
  bool has = true;
  size_t n = 0;
  Status s = Status::Ok();
  while (has) {
    s = (*rows)->Next(&has, &error);
    if (!s.ok()) break;
    if (has) ++n;
  }
  EXPECT_FALSE(s.ok()) << "ended quietly after " << n << " rows";
  EXPECT_FALSE(error.empty());
}

// The number of a real (a time column reads it), the text it shows, and
// that a cursor on it finds nothing equal to itself.
void ExpectReal(Connection& conn, const std::string& driver,
                const std::string& table, const std::string& column,
                double number, const std::string& shown) {
  const Dialect& d = DialectFor(driver);
  ReadSql r;
  r.table = table;
  r.cursor_column = column;
  const std::vector<std::string> columns = {column};
  r.columns = &columns;
  std::string error;
  std::string cursor;
  {
    auto rows = conn.Query(BuildReadSql(r, d), {}, &error);
    ASSERT_TRUE(rows.ok()) << error;
    bool has = false;
    ASSERT_TRUE((*rows)->Next(&has, &error).ok()) << error;
    ASSERT_TRUE(has);
    EXPECT_EQ((*rows)->type(0), ValueType::kReal);
    EXPECT_NEAR((*rows)->real(0), number, 1e-6) << column;
    EXPECT_EQ((*rows)->text(0), shown) << column;
    cursor = (*rows)->exact_text(0);
    ASSERT_TRUE((*rows)->Next(&has, &error).ok()) << error;
    EXPECT_FALSE(has);
  }
  r.has_after = true;
  EXPECT_TRUE(
      ReadAll(conn, BuildReadSql(r, d), {{ValueType::kReal, cursor}}, &error)
          .empty())
      << column << " > " << cursor;
  EXPECT_TRUE(error.empty()) << error;
}

const char* Env(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && *v != '\0' ? v : nullptr;
}

// ---------------------------------------------------------------------------
// DuckDB
// ---------------------------------------------------------------------------
#if defined(FBMQ_WITH_DUCKDB)

class DuckFile {
 public:
  explicit DuckFile(const std::string& sql) {
    path_ =
        (std::filesystem::temp_directory_path() /
         ("fbmq_duck_" + std::to_string(std::random_device{}()) + ".duckdb"))
            .string();
    std::filesystem::remove(path_);
    duckdb_database db = nullptr;
    duckdb_connection conn = nullptr;
    EXPECT_EQ(duckdb_open(path_.c_str(), &db), DuckDBSuccess);
    EXPECT_EQ(duckdb_connect(db, &conn), DuckDBSuccess);
    duckdb_result r{};
    const duckdb_state s = duckdb_query(conn, sql.c_str(), &r);
    EXPECT_EQ(s, DuckDBSuccess) << duckdb_result_error(&r);
    duckdb_destroy_result(&r);
    duckdb_disconnect(&conn);
    duckdb_close(&db);
  }
  ~DuckFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  const std::string& path() const { return path_; }

 private:
  std::string path_;
};

TEST(DuckdbTest, ReadsEachType) {
  DuckFile f(
      "CREATE TYPE mood AS ENUM ('sad', 'ok', 'happy');"
      "CREATE TABLE t (i INTEGER, b BIGINT, u UBIGINT, h HUGEINT, d DOUBLE,"
      " n DECIMAL(18,3), s VARCHAR, bl BLOB, ok BOOLEAN, dt DATE,"
      " ts TIMESTAMP, tz TIMESTAMPTZ, ns TIMESTAMP_NS, id UUID, m mood);"
      "INSERT INTO t VALUES (1, -9000000000, 18446744073709551615,"
      " -170141183460469231731687303715884105727, 0.1, -0.005,"
      " 'a string longer than twelve', '\\x00\\xFF'::BLOB, true, DATE "
      "'1969-12-31',"
      " TIMESTAMP '2026-11-29 10:00:01.123456', TIMESTAMPTZ '2026-11-29 "
      "10:00:01+02',"
      " TIMESTAMP_NS '2026-11-29 10:00:01.123456789',"
      " '0f8fad5b-d9cb-469f-a165-70867728950e', 'happy');"
      "INSERT INTO t (i) VALUES (2);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Table t = ReadAll(**conn, "SELECT * FROM t ORDER BY i", {}, &error);
  ASSERT_EQ(t.size(), 2u) << error;
  const std::vector<Cell> want = {
      {ValueType::kInteger, "1"},
      {ValueType::kInteger, "-9000000000"},
      {ValueType::kReal, "18446744073709551615"},
      {ValueType::kReal, "-170141183460469231731687303715884105727"},
      {ValueType::kReal, "0.1"},
      {ValueType::kReal, "-0.005"},
      {ValueType::kText, "a string longer than twelve"},
      {ValueType::kBlob, std::string("\0\xFF", 2)},
      {ValueType::kBool, "t"},
      {ValueType::kText, "1969-12-31"},
      {ValueType::kText, "2026-11-29T10:00:01.123456"},
      {ValueType::kText, "2026-11-29T08:00:01.000000Z"},
      {ValueType::kText, "2026-11-29T10:00:01.123456789"},
      {ValueType::kText, "0f8fad5b-d9cb-469f-a165-70867728950e"},
      {ValueType::kText, "happy"},
  };
  EXPECT_EQ(t[0], want);
  EXPECT_EQ(t[1][0], (Cell{ValueType::kInteger, "2"}));
  for (size_t c = 1; c < t[1].size(); ++c) {
    EXPECT_EQ(t[1][c].type, ValueType::kNull) << c;
  }
}

TEST(DuckdbTest, NothingCanWriteOrReachOutside) {
  DuckFile f("CREATE TABLE t (i INTEGER); INSERT INTO t VALUES (1);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  for (const char* sql :
       {"INSERT INTO t VALUES (2)", "DROP TABLE t", "SELECT 1; SELECT 2",
        "SET enable_external_access = true", "ATTACH '/tmp/other.duckdb'"}) {
    ReadAll(**conn, sql, {}, &error);
    EXPECT_FALSE(error.empty()) << sql;
  }
  // No file or URL from a query.
  Result<std::unique_ptr<Rows>> r =
      (*conn)->Query("SELECT * FROM read_csv('/etc/hostname')", {}, &error);
  bool refused = !r.ok();
  if (r.ok()) {
    bool has = false;
    refused = !(*r)->Next(&has, &error).ok();
  }
  EXPECT_TRUE(refused);
  EXPECT_EQ(ReadAll(**conn, "SELECT count(*) FROM t", {}, &error)[0][0].text,
            "1");
  EXPECT_FALSE(OpenDuckdb(":memory:", &error).ok());
}

TEST(DuckdbTest, TheCursorReadsOnlyNewRows) {
  DuckFile f(
      "CREATE TABLE t (id BIGINT, ts TIMESTAMP, n DECIMAL(10,2));"
      "INSERT INTO t SELECT i, TIMESTAMP '2026-01-01' + i * INTERVAL 1 SECOND,"
      " i / 100 FROM range(1, 1001) r(i);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Dialect& d = DialectFor("duckdb");
  for (const char* col : {"id", "ts", "n"}) {
    ReadSql r;
    r.table = "t";
    r.cursor_column = col;
    const int index =
        std::string(col) == "id" ? 0 : (std::string(col) == "ts" ? 1 : 2);
    std::string last;
    // Everything after the 990th row's value.
    r.limit = 990;
    ReadAll(**conn, BuildReadSql(r, d), {}, &error, index, &last);
    ASSERT_TRUE(error.empty()) << error;
    r.has_after = true;
    r.limit = 0;
    const ValueType kind =
        index == 0 ? ValueType::kInteger
                   : (index == 2 ? ValueType::kReal : ValueType::kText);
    const Table rest =
        ReadAll(**conn, BuildReadSql(r, d), {{kind, last}}, &error);
    EXPECT_TRUE(error.empty()) << col << ": " << error;
    EXPECT_EQ(rest.size(), 10u) << col << " after " << last;
  }
}

TEST(DuckdbTest, TimesInEachUnitAndBefore1970) {
  DuckFile f(
      "CREATE TABLE t (s TIMESTAMP_S, ms TIMESTAMP_MS, before TIMESTAMP,"
      " old TIMESTAMP, d DATE);"
      "INSERT INTO t VALUES (TIMESTAMP_S '2026-11-29 10:00:01',"
      " TIMESTAMP_MS '2026-11-29 10:00:01.5', TIMESTAMP '1969-12-31 "
      "23:59:59.25',"
      " TIMESTAMP '0099-01-02 03:04:05', DATE '0099-01-02');");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Table t = ReadAll(**conn, "SELECT * FROM t", {}, &error);
  ASSERT_EQ(t.size(), 1u) << error;
  const std::vector<Cell> want = {
      {ValueType::kText, "2026-11-29T10:00:01"},
      {ValueType::kText, "2026-11-29T10:00:01.500"},
      {ValueType::kText, "1969-12-31T23:59:59.250000"},
      {ValueType::kText, "0099-01-02T03:04:05.000000"},
      {ValueType::kText, "0099-01-02"},
  };
  EXPECT_EQ(t[0], want);
}

// A time handed over as a value reads as its text would: the same instant,
// the same flags, and failing where the text fails.
TEST(DuckdbTest, TimeValuesMatchTheirText) {
  DuckFile f(
      "CREATE TABLE t AS SELECT"
      " make_timestamp(range * 7777777777 - 900000000000000) AS ts,"
      " (make_timestamp(range * 7777777777 - 900000000000000))::TIMESTAMPTZ AS "
      "tz,"
      " (make_timestamp(range * 7777777777 - 900000000000000))::TIMESTAMP_S AS "
      "s,"
      " (make_timestamp(range * 7777777777 - 900000000000000))::TIMESTAMP_MS "
      "AS ms,"
      " (make_timestamp(range * 7777777777 - 900000000000000))::TIMESTAMP_NS "
      "AS ns,"
      " (make_timestamp(range * 7777777777 - 900000000000000))::DATE AS d"
      " FROM range(300);"
      "INSERT INTO t VALUES ('infinity', '-infinity', 'infinity', '-infinity',"
      " 'infinity', 'infinity');"
      "INSERT INTO t VALUES ('1500-01-01', '2300-01-01', '1600-06-01',"
      " '1677-09-21 00:12:44', '2262-04-11 23:47:16', '-0044-03-15');"
      "INSERT INTO t VALUES ('1677-09-21 00:12:43.5', '2262-04-11 23:47:16.9',"
      " '1677-09-22', '2262-04-11', '1970-01-01', '9999-12-31');");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  auto rows = (*conn)->Query("SELECT * FROM t", {}, &error);
  ASSERT_TRUE(rows.ok()) << error;
  int values = 0, failures = 0;
  bool has = false;
  while ((*rows)->Next(&has, &error).ok() && has) {
    for (size_t c = 0; c < (*rows)->column_count(); ++c) {
      int64_t secs = 0, frac = 0;
      bool zone = false;
      const auto kind = (*rows)->time(c, &secs, &frac, &zone);
      ASSERT_NE(kind, Rows::TimeKind::kNotATime) << c;
      for (int offset : {0, 120, -300}) {
        int64_t want = 0, got = 0;
        uint16_t want_f = 0, got_f = 0;
        const bool want_ok = ParseTimeText((*rows)->text(c), offset,
                                           TimeUnit::kSeconds, &want, &want_f);
        const bool got_ok =
            kind == Rows::TimeKind::kValue &&
            WallTimeToNs(secs, frac, zone, offset, &got, &got_f);
        ASSERT_EQ(got_ok, want_ok) << (*rows)->text(c) << " at " << offset;
        if (want_ok) {
          ASSERT_EQ(got, want) << (*rows)->text(c);
          ASSERT_EQ(got_f, want_f) << (*rows)->text(c);
          ++values;
        } else {
          ++failures;
        }
      }
    }
  }
  EXPECT_TRUE(error.empty()) << error;
  EXPECT_GT(values, 1000);
  EXPECT_GT(failures, 20);
}

// Rows come in chunks of 2048: each chunk's values are its own, and a chunk
// with NULLs can follow chunks without any.
TEST(DuckdbTest, ValuesStayRightAcrossChunks) {
  DuckFile f(
      "CREATE TABLE t AS SELECT range AS i,"
      " make_timestamp(range * 1000003 - 86400000000) AS ts,"
      " CASE WHEN range >= 4096 AND range % 2 = 0 THEN NULL"
      " ELSE 'v' || range END AS s FROM range(5000);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Table t = ReadAll(
      **conn,
      "SELECT i, ts, strftime(ts, '%Y-%m-%dT%H:%M:%S.%f'), s FROM t ORDER BY i",
      {}, &error);
  ASSERT_EQ(t.size(), 5000u) << error;
  for (size_t r = 0; r < t.size(); ++r) {
    ASSERT_EQ(t[r][0].text, std::to_string(r));
    // DuckDB's own text for the same time.
    ASSERT_EQ(t[r][1].text, t[r][2].text) << r;
    if (r >= 4096 && r % 2 == 0) {
      ASSERT_EQ(t[r][3].type, ValueType::kNull) << r;
    } else {
      ASSERT_EQ(t[r][3], (Cell{ValueType::kText, "v" + std::to_string(r)}))
          << r;
    }
  }
  EXPECT_EQ(t[0][1].text, "1969-12-31T00:00:00.000000");
}

TEST(DuckdbTest, RealsAreExact) {
  DuckFile f(
      "CREATE TABLE t (f FLOAT, n DECIMAL(18,3));"
      "INSERT INTO t VALUES (0.1, 1764410401.5);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectReal(**conn, "duckdb", "t", "f", 0.1, "0.1");
  ExpectReal(**conn, "duckdb", "t", "n", 1764410401.5, "1764410401.500");
}

TEST(DuckdbTest, AFailurePartwayIsAnError) {
  DuckFile f("CREATE TABLE t AS SELECT range AS i FROM range(1000000);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectFailsPartway(**conn,
                     "SELECT CAST(CASE WHEN i = 900000 THEN 'x' ELSE '1' END "
                     "AS INTEGER) FROM t");
}

TEST(DuckdbTest, AStopEndsALargeReadAtOnce) {
  DuckFile f("CREATE TABLE t AS SELECT range AS i FROM range(5000000);");
  std::string error;
  auto conn = OpenDuckdb(f.path(), &error);
  ASSERT_TRUE(conn.ok()) << error;
  const auto start = std::chrono::steady_clock::now();
  {
    auto rows = (*conn)->Query("SELECT i, i * 2 FROM t", {}, &error);
    ASSERT_TRUE(rows.ok()) << error;
    bool has = false;
    for (int k = 0; k < 10; ++k) ASSERT_TRUE((*rows)->Next(&has, &error).ok());
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(5));
}

#endif  // FBMQ_WITH_DUCKDB

// ---------------------------------------------------------------------------
// MySQL and MariaDB
// ---------------------------------------------------------------------------
#if defined(FBMQ_WITH_MYSQL)

// Runs setup SQL through the client, with write access.
void MysqlExec(const std::string& conn_text,
               const std::vector<std::string>& sql) {
  Settings s;
  std::string error;
  ASSERT_TRUE(ParseKeyValues(conn_text, &s, &error)) << error;
  auto get = [&](const char* k) -> const char* {
    const std::string* v = Find(s, k);
    return v != nullptr ? v->c_str() : nullptr;
  };
  MYSQL* m = mysql_init(nullptr);
  const char* port = get("port");
  ASSERT_NE(mysql_real_connect(
                m, get("host"), get("user"), get("password"), get("database"),
                port != nullptr ? std::atoi(port) : 0, nullptr, 0),
            nullptr)
      << mysql_error(m);
  for (const std::string& q : sql) {
    EXPECT_EQ(mysql_query(m, q.c_str()), 0) << q << ": " << mysql_error(m);
  }
  mysql_close(m);
}

class MysqlTest : public ::testing::TestWithParam<const char*> {
 protected:
  void SetUp() override {
    const char* c = Env(GetParam());
    if (c == nullptr) GTEST_SKIP() << GetParam() << " is not set";
    conn_ = c;
  }
  std::string conn_;
};

TEST_P(MysqlTest, ReadsEachType) {
  MysqlExec(conn_,
            {
                "DROP TABLE IF EXISTS fbmq_types",
                "CREATE TABLE fbmq_types (i INT, b BIGINT, u BIGINT UNSIGNED, "
                "d DOUBLE,"
                " f FLOAT, n DECIMAL(30,10), s VARCHAR(300), t TEXT, bl BLOB,"
                " dt DATETIME(6), ts TIMESTAMP(3) NULL, y YEAR, e "
                "ENUM('a','b'), j JSON)",
                "SET time_zone = '+02:00'",
                "INSERT INTO fbmq_types VALUES (1, -9000000000, "
                "18446744073709551615, 0.1,"
                " 1.5, -0.0000000005, 'ü', REPEAT('x', 5000), X'00FF',"
                " '2026-11-29 10:00:01.123456', NULL, 2026, 'b', '{\"k\": 1}')",
                "INSERT INTO fbmq_types (i) VALUES (2)",
            });
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Table t =
      ReadAll(**conn, "SELECT * FROM fbmq_types ORDER BY i", {}, &error);
  ASSERT_EQ(t.size(), 2u) << error;
  EXPECT_EQ(t[0][0], (Cell{ValueType::kInteger, "1"}));
  EXPECT_EQ(t[0][1], (Cell{ValueType::kInteger, "-9000000000"}));
  EXPECT_EQ(t[0][2], (Cell{ValueType::kReal, "18446744073709551615"}));
  EXPECT_EQ(t[0][3], (Cell{ValueType::kReal, "0.1"}));
  EXPECT_EQ(t[0][4], (Cell{ValueType::kReal, "1.5"}));
  EXPECT_EQ(t[0][5], (Cell{ValueType::kReal, "-0.0000000005"}));
  EXPECT_EQ(t[0][6], (Cell{ValueType::kText, "ü"}));
  EXPECT_EQ(t[0][7], (Cell{ValueType::kText, std::string(5000, 'x')}));
  EXPECT_EQ(t[0][8], (Cell{ValueType::kBlob, std::string("\0\xFF", 2)}));
  EXPECT_EQ(t[0][9], (Cell{ValueType::kText, "2026-11-29 10:00:01.123456"}));
  EXPECT_EQ(t[0][10].type, ValueType::kNull);
  EXPECT_EQ(t[0][11], (Cell{ValueType::kInteger, "2026"}));
  EXPECT_EQ(t[0][12], (Cell{ValueType::kText, "b"}));
  EXPECT_NE(t[0][13].text.find("\"k\""), std::string::npos);
  for (size_t c = 1; c < t[1].size(); ++c)
    EXPECT_EQ(t[1][c].type, ValueType::kNull);
}

TEST_P(MysqlTest, TimesComeInUtc) {
  MysqlExec(conn_,
            {"DROP TABLE IF EXISTS fbmq_tz",
             "CREATE TABLE fbmq_tz (ts TIMESTAMP)", "SET time_zone = '+02:00'",
             "INSERT INTO fbmq_tz VALUES ('2026-11-29 12:00:00')"});
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  EXPECT_EQ(ReadAll(**conn, "SELECT ts FROM fbmq_tz", {}, &error)[0][0].text,
            "2026-11-29 10:00:00");
}

TEST_P(MysqlTest, NothingCanWrite) {
  MysqlExec(conn_,
            {"DROP TABLE IF EXISTS fbmq_w", "CREATE TABLE fbmq_w (i INT)",
             "INSERT INTO fbmq_w VALUES (1)"});
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  for (const char* sql :
       {"INSERT INTO fbmq_w VALUES (2)", "DELETE FROM fbmq_w",
        "SELECT 1; DELETE FROM fbmq_w", "SELECT * FROM fbmq_w FOR UPDATE",
        "CREATE TABLE fbmq_x (i INT)"}) {
    ReadAll(**conn, sql, {}, &error);
    EXPECT_FALSE(error.empty()) << sql;
  }
  auto check = OpenMysql(conn_, &error);
  ASSERT_TRUE(check.ok());
  EXPECT_EQ(
      ReadAll(**check, "SELECT count(*) FROM fbmq_w", {}, &error)[0][0].text,
      "1");
}

TEST_P(MysqlTest, TheConnectionTakesOnlyKnownSettings) {
  std::string error;
  for (const std::string extra :
       {" init-command='DELETE FROM t'", " plugin-dir=/tmp", " default-auth=x",
        " local-infile=1", " option-file=/etc/my.cnf"}) {
    EXPECT_FALSE(OpenMysql(conn_ + extra, &error).ok()) << extra;
    EXPECT_NE(error.find("may not set"), std::string::npos) << error;
  }
  EXPECT_FALSE(OpenMysql("user=x", &error).ok());
  EXPECT_FALSE(OpenMysql(conn_ + " ssl-mode=disabled", &error).ok());
}

TEST_P(MysqlTest, TheCursorReadsOnlyNewRows) {
  std::vector<std::string> setup = {
      "DROP TABLE IF EXISTS fbmq_c",
      "CREATE TABLE fbmq_c (id BIGINT, ts DATETIME(6), n DECIMAL(10,2), s "
      "VARCHAR(20))"};
  std::string values = "INSERT INTO fbmq_c VALUES ";
  for (int i = 1; i <= 100; ++i) {
    if (i > 1) values += ",";
    values += "(" + std::to_string(i) + ", TIMESTAMPADD(MICROSECOND, " +
              std::to_string(i) + ", '2026-01-01'), " + std::to_string(i) +
              " / 100, LPAD('" + std::to_string(i) + "', 5, '0'))";
  }
  setup.push_back(values);
  MysqlExec(conn_, setup);
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Dialect& d = DialectFor("mysql");
  const std::vector<std::pair<const char*, ValueType>> cols = {
      {"id", ValueType::kInteger},
      {"ts", ValueType::kText},
      {"n", ValueType::kReal},
      {"s", ValueType::kText}};
  for (size_t index = 0; index < cols.size(); ++index) {
    ReadSql r;
    r.table = "fbmq_c";
    r.cursor_column = cols[index].first;
    r.limit = 90;
    std::string last;
    ReadAll(**conn, BuildReadSql(r, d), {}, &error, static_cast<int>(index),
            &last);
    ASSERT_TRUE(error.empty()) << error;
    r.limit = 0;
    r.has_after = true;
    const Table rest = ReadAll(**conn, BuildReadSql(r, d),
                               {{cols[index].second, last}}, &error);
    EXPECT_EQ(rest.size(), 10u)
        << cols[index].first << " after " << last << " " << error;
  }
}

TEST_P(MysqlTest, RealsAreExact) {
  MysqlExec(conn_, {"DROP TABLE IF EXISTS fbmq_real",
                    "CREATE TABLE fbmq_real (f FLOAT, n DECIMAL(18,3))",
                    "INSERT INTO fbmq_real VALUES (0.1, 1764410401.5)"});
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectReal(**conn, "mysql", "fbmq_real", "f", 0.1, "0.1");
  ExpectReal(**conn, "mysql", "fbmq_real", "n", 1764410401.5, "1764410401.500");
}

TEST_P(MysqlTest, AWithQueryIsWrapped) {
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  ReadSql r;
  r.query = "WITH q AS (SELECT 1 AS a UNION ALL SELECT 2) SELECT a FROM q";
  r.cursor_column = "a";
  EXPECT_EQ(
      ReadAll(**conn, BuildReadSql(r, DialectFor("mysql")), {}, &error).size(),
      2u)
      << error;
}

TEST_P(MysqlTest, AFailurePartwayIsAnError) {
  MysqlExec(conn_,
            {"DROP TABLE IF EXISTS fbmq_part",
             "CREATE TABLE fbmq_part (i BIGINT PRIMARY KEY)",
             "INSERT INTO fbmq_part WITH RECURSIVE n(i) AS (SELECT 1 UNION"
             " ALL SELECT i + 1 FROM n WHERE i < 1000) SELECT i FROM n"});
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectFailsPartway(
      **conn,
      "SELECT a.i, REPEAT('x', 2000), (SELECT b.i FROM fbmq_part b "
      "WHERE b.i = a.i OR a.i = 900) FROM fbmq_part a ORDER BY a.i");
}

TEST_P(MysqlTest, AStopEndsALargeReadAtOnce) {
  MysqlExec(
      conn_,
      {"DROP TABLE IF EXISTS fbmq_big", "CREATE TABLE fbmq_big (i BIGINT)",
       "INSERT INTO fbmq_big WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL"
       " SELECT i + 1 FROM n WHERE i < 1000) SELECT i FROM n"});
  std::string error;
  auto conn = OpenMysql(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const auto start = std::chrono::steady_clock::now();
  {
    // A billion rows: only a stop that does not read the rest ends soon.
    auto rows = (*conn)->Query(
        "SELECT a.i, b.i, c.i FROM fbmq_big a, fbmq_big b, fbmq_big c", {},
        &error);
    ASSERT_TRUE(rows.ok()) << error;
    bool has = false;
    for (int k = 0; k < 10; ++k) ASSERT_TRUE((*rows)->Next(&has, &error).ok());
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(10));
}

INSTANTIATE_TEST_SUITE_P(Servers, MysqlTest,
                         ::testing::Values("FBMQ_TEST_MYSQL",
                                           "FBMQ_TEST_MARIADB"),
                         [](const auto& info) {
                           return std::string(info.param) == "FBMQ_TEST_MYSQL"
                                      ? "MySQL"
                                      : "MariaDB";
                         });

#endif  // FBMQ_WITH_MYSQL

// ---------------------------------------------------------------------------
// SQL Server
// ---------------------------------------------------------------------------
#if defined(FBMQ_WITH_SQLSERVER)

void SqlServerExec(const std::string& conn_text,
                   const std::vector<std::string>& sql) {
  const char* driver = Env("FBMQ_SQLSERVER_ODBC_DRIVER");
  std::string full =
      std::string("Driver={") +
      (driver != nullptr ? driver : FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT) + "};" +
      conn_text;
  SQLHENV env = nullptr;
  SQLHDBC dbc = nullptr;
  SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env);
  SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION,
                reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);
  SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc);
  const SQLRETURN rc =
      SQLDriverConnect(dbc, nullptr, reinterpret_cast<SQLCHAR*>(full.data()),
                       SQL_NTS, nullptr, 0, nullptr, SQL_DRIVER_NOPROMPT);
  ASSERT_TRUE(rc == SQL_SUCCESS || rc == SQL_SUCCESS_WITH_INFO)
      << "cannot connect";
  for (const std::string& q : sql) {
    SQLHSTMT st = nullptr;
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &st);
    const SQLRETURN qr = SQLExecDirect(
        st, reinterpret_cast<SQLCHAR*>(const_cast<char*>(q.c_str())), SQL_NTS);
    if (qr != SQL_SUCCESS && qr != SQL_SUCCESS_WITH_INFO && qr != SQL_NO_DATA) {
      SQLCHAR state[6] = {}, msg[512] = {};
      SQLINTEGER native = 0;
      SQLSMALLINT len = 0;
      SQLGetDiagRec(SQL_HANDLE_STMT, st, 1, state, &native, msg, sizeof(msg),
                    &len);
      ADD_FAILURE() << q << ": " << msg;
    }
    SQLFreeHandle(SQL_HANDLE_STMT, st);
  }
  SQLDisconnect(dbc);
  SQLFreeHandle(SQL_HANDLE_DBC, dbc);
  SQLFreeHandle(SQL_HANDLE_ENV, env);
}

class SqlServerTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const char* c = Env("FBMQ_TEST_SQLSERVER");
    if (c == nullptr) GTEST_SKIP() << "FBMQ_TEST_SQLSERVER is not set";
    conn_ = c;
  }
  std::string conn_;
};

TEST_F(SqlServerTest, ReadsEachType) {
  SqlServerExec(
      conn_,
      {
          "DROP TABLE IF EXISTS fbmq_types",
          "CREATE TABLE fbmq_types (i INT, b BIGINT, bit BIT, d FLOAT, n "
          "DECIMAL(30,10),"
          " s NVARCHAR(100), t NVARCHAR(MAX), bl VARBINARY(10), dt DATETIME,"
          " dt2 DATETIME2(7), dto DATETIMEOFFSET(3), dd DATE, g "
          "UNIQUEIDENTIFIER)",
          "INSERT INTO fbmq_types VALUES (1, -9000000000, 1, 0.1, 0.5,"
          " NCHAR(252) + NCHAR(241) + NCHAR(55357) + NCHAR(56832),"
          " REPLICATE(CAST(N'x' AS NVARCHAR(MAX)), 50000), 0x00FF,"
          " '2026-11-29T10:00:01.123', '2026-11-29T10:00:01.1234567',"
          " '2026-11-29T10:00:01.123+02:00', '2026-11-29',"
          " '0F8FAD5B-D9CB-469F-A165-70867728950E')",
          "INSERT INTO fbmq_types (i) VALUES (2)",
      });
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Table t =
      ReadAll(**conn, "SELECT * FROM fbmq_types ORDER BY i", {}, &error);
  ASSERT_EQ(t.size(), 2u) << error;
  EXPECT_EQ(t[0][0], (Cell{ValueType::kInteger, "1"}));
  EXPECT_EQ(t[0][1], (Cell{ValueType::kInteger, "-9000000000"}));
  EXPECT_EQ(t[0][2], (Cell{ValueType::kBool, "t"}));
  EXPECT_EQ(t[0][3], (Cell{ValueType::kReal, "0.1"}));
  EXPECT_EQ(t[0][4], (Cell{ValueType::kReal, "0.5000000000"}));
  EXPECT_EQ(t[0][5], (Cell{ValueType::kText, "üñ😀"}));
  EXPECT_EQ(t[0][6], (Cell{ValueType::kText, std::string(50000, 'x')}));
  EXPECT_EQ(t[0][7], (Cell{ValueType::kBlob, std::string("\0\xFF", 2)}));
  EXPECT_EQ(t[0][8], (Cell{ValueType::kText, "2026-11-29T10:00:01.123"}));
  EXPECT_EQ(t[0][9], (Cell{ValueType::kText, "2026-11-29T10:00:01.1234567"}));
  EXPECT_EQ(t[0][10],
            (Cell{ValueType::kText, "2026-11-29T10:00:01.123+02:00"}));
  EXPECT_EQ(t[0][11], (Cell{ValueType::kText, "2026-11-29"}));
  EXPECT_EQ(t[0][12].text.size(), 36u);
  for (size_t c = 1; c < t[1].size(); ++c)
    EXPECT_EQ(t[1][c].type, ValueType::kNull);
}

TEST_F(SqlServerTest, TextIsUtf8BothWays) {
  // Made by the server, so only the driver turns it into UTF-8 and back.
  const std::string want = "üñ😀";
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const std::string made =
      "NCHAR(252) + NCHAR(241) + NCHAR(55357) + NCHAR(56832)";
  EXPECT_EQ(ReadAll(**conn, "SELECT " + made + " AS s", {}, &error),
            (Table{{{ValueType::kText, want}}}));
  EXPECT_EQ(ReadAll(**conn, "SELECT 1 AS x WHERE ? = " + made,
                    {{ValueType::kText, want}}, &error)
                .size(),
            1u)
      << error;
  EXPECT_EQ(ReadAll(**conn, "SELECT 1 AS x WHERE N'üñ😀' = " + made, {}, &error)
                .size(),
            1u)
      << error;
}

TEST_F(SqlServerTest, MoreTypesAndNames) {
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  auto rows = (*conn)->Query(
      "SELECT CAST(-0.5 AS MONEY) AS m, CAST('10:00:01.5' AS TIME(3)) AS t,"
      " CAST('2026-11-29T10:01:00' AS SMALLDATETIME) AS sd,"
      " CAST(N'' AS NVARCHAR(10)) AS e, CAST(200 AS TINYINT) AS ti,"
      " CAST('<a/>' AS XML) AS x, 1 AS [größe]",
      {}, &error);
  ASSERT_TRUE(rows.ok()) << error;
  bool has = false;
  ASSERT_TRUE((*rows)->Next(&has, &error).ok()) << error;
  Rows& r = **rows;
  EXPECT_EQ(r.text(0), "-0.5000");
  EXPECT_EQ(r.type(0), ValueType::kReal);
  EXPECT_EQ(r.text(1).substr(0, 10), "10:00:01.5");
  EXPECT_EQ(r.text(2), "2026-11-29T10:01:00");
  EXPECT_EQ(r.type(3), ValueType::kText);  // Empty, not NULL.
  EXPECT_EQ(r.text(3), "");
  EXPECT_EQ(r.integer(4), 200);
  EXPECT_EQ(r.text(5), "<a/>");
  EXPECT_EQ(r.column_name(6), "größe");
}

TEST_F(SqlServerTest, AStopEndsALargeReadAtOnce) {
  std::string error;
  const auto start = std::chrono::steady_clock::now();
  {
    auto conn = OpenSqlServer(conn_, &error);
    ASSERT_TRUE(conn.ok()) << error;
    auto rows = (*conn)->Query(
        "SELECT a.object_id, b.name FROM sys.all_objects a, sys.all_objects b,"
        " sys.all_objects c",
        {}, &error);
    ASSERT_TRUE(rows.ok()) << error;
    bool has = false;
    for (int k = 0; k < 10; ++k) ASSERT_TRUE((*rows)->Next(&has, &error).ok());
  }
  EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::seconds(10));
}

TEST_F(SqlServerTest, ATextCursorSkipsNothing) {
  // The two types sort punctuation differently.
  for (const std::string type : {"VARCHAR(20)", "NVARCHAR(20)"}) {
    SqlServerExec(conn_, {"DROP TABLE IF EXISTS fbmq_v",
                          "CREATE TABLE fbmq_v (s " + type + ")",
                          "INSERT INTO fbmq_v VALUES ('a-c'), ('ab'), ('ad'), "
                          "('a''z'), ('aa'), ('a b'), ('')"});
    std::string error;
    auto conn = OpenSqlServer(conn_, &error);
    ASSERT_TRUE(conn.ok()) << error;
    const Dialect& d = DialectFor("sqlserver");
    ReadSql r;
    r.table = "fbmq_v";
    r.cursor_column = "s";
    const Table all = ReadAll(**conn, BuildReadSql(r, d), {}, &error);
    ASSERT_EQ(all.size(), 7u) << error;
    r.has_after = true;
    for (size_t i = 0; i < all.size(); ++i) {
      const Table rest = ReadAll(**conn, BuildReadSql(r, d),
                                 {{ValueType::kText, all[i][0].text}}, &error);
      EXPECT_EQ(rest.size(), all.size() - i - 1)
          << type << " after [" << all[i][0].text << "] " << error;
    }
  }
}

TEST_F(SqlServerTest, LongTextKeepsEveryCharacter) {
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  // Around the driver's buffer size, where a pair may be split in two.
  for (const int n : {16380, 16381, 16382, 16383, 16384, 32766}) {
    const Table t = ReadAll(**conn,
                            "SELECT REPLICATE(CAST(N'x' AS NVARCHAR(MAX)), " +
                                std::to_string(n) +
                                ") + NCHAR(55357) + NCHAR(56832) + N'y' AS s",
                            {}, &error);
    ASSERT_EQ(t.size(), 1u) << error;
    EXPECT_TRUE(t[0][0].text ==
                std::string(static_cast<size_t>(n), 'x') + "😀y")
        << n;
  }
}

TEST_F(SqlServerTest, AServerMayStartWithTcp) {
  const size_t at = conn_.find("Server=");
  ASSERT_NE(at, std::string::npos);
  std::string text = conn_;
  text.insert(at + 7, "tcp:");
  std::string error;
  EXPECT_TRUE(OpenSqlServer(text, &error).ok()) << error;
}

TEST_F(SqlServerTest, AReadIsRolledBackUnlessItCommits) {
  SqlServerExec(conn_,
                {"DROP TABLE IF EXISTS fbmq_w", "CREATE TABLE fbmq_w (i INT)",
                 "INSERT INTO fbmq_w VALUES (1)"});
  std::string error;
  {
    auto conn = OpenSqlServer(conn_, &error);
    ASSERT_TRUE(conn.ok()) << error;
    // Tidy, not protection: a query with its own COMMIT would keep it.
    ReadAll(**conn, "DELETE FROM fbmq_w; SELECT 1 AS x", {}, &error);
  }
  auto check = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(check.ok()) << error;
  EXPECT_EQ(
      ReadAll(**check, "SELECT count(*) AS n FROM fbmq_w", {}, &error)[0][0]
          .text,
      "1");
}

TEST_F(SqlServerTest, RealsAreExact) {
  SqlServerExec(conn_, {"DROP TABLE IF EXISTS fbmq_real",
                        "CREATE TABLE fbmq_real (f REAL, n DECIMAL(18,3))",
                        "INSERT INTO fbmq_real VALUES (0.1, 1764410401.5)"});
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectReal(**conn, "sqlserver", "fbmq_real", "f", 0.1, "0.1");
  ExpectReal(**conn, "sqlserver", "fbmq_real", "n", 1764410401.5,
             "1764410401.500");
}

TEST_F(SqlServerTest, AFailurePartwayIsAnError) {
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  ExpectFailsPartway(**conn,
                     "SELECT n, 1 / (n - 900) AS x FROM (SELECT TOP (1000) "
                     "ROW_NUMBER() OVER (ORDER BY a.object_id) AS n FROM "
                     "sys.all_objects a) q");
}

TEST_F(SqlServerTest, TheConnectionNamesNoDriverOrFile) {
  std::string error;
  for (const std::string extra :
       {";Driver={/tmp/evil.so}", ";DSN=x", ";FILEDSN=/tmp/x.dsn",
        ";SAVEFILE=/tmp/x", ";ServerName=x"}) {
    EXPECT_FALSE(OpenSqlServer(conn_ + extra, &error).ok()) << extra;
    EXPECT_NE(error.find("may not set"), std::string::npos) << error;
  }
  EXPECT_FALSE(OpenSqlServer("Database=x", &error).ok());
}

TEST_F(SqlServerTest, TheCursorReadsOnlyNewRows) {
  std::vector<std::string> setup = {
      "DROP TABLE IF EXISTS fbmq_c",
      "CREATE TABLE fbmq_c (id BIGINT, ts DATETIME, ts2 DATETIME2(7), n "
      "DECIMAL(10,2),"
      " s NVARCHAR(20))"};
  std::string values = "INSERT INTO fbmq_c VALUES ";
  for (int i = 1; i <= 100; ++i) {
    if (i > 1) values += ",";
    values += "(" + std::to_string(i) + ", DATEADD(ms, " +
              std::to_string(i * 10) + ", '2026-01-01'), DATEADD(ns, " +
              std::to_string(i * 100) +
              ", CAST('2026-01-01' AS DATETIME2(7))), " + std::to_string(i) +
              " / 100.0, RIGHT('0000' + CAST(" + std::to_string(i) +
              " AS NVARCHAR(5)), 5))";
  }
  setup.push_back(values);
  SqlServerExec(conn_, setup);
  std::string error;
  auto conn = OpenSqlServer(conn_, &error);
  ASSERT_TRUE(conn.ok()) << error;
  const Dialect& d = DialectFor("sqlserver");
  const std::vector<std::pair<const char*, ValueType>> cols = {
      {"id", ValueType::kInteger},
      {"ts", ValueType::kText},
      {"ts2", ValueType::kText},
      {"n", ValueType::kReal},
      {"s", ValueType::kText}};
  for (size_t index = 0; index < cols.size(); ++index) {
    ReadSql r;
    r.table = "dbo.fbmq_c";
    r.cursor_column = cols[index].first;
    r.limit = 90;
    std::string last;
    ReadAll(**conn, BuildReadSql(r, d), {}, &error, static_cast<int>(index),
            &last);
    ASSERT_TRUE(error.empty()) << error;
    r.limit = 0;
    r.has_after = true;
    const Table rest = ReadAll(**conn, BuildReadSql(r, d),
                               {{cols[index].second, last}}, &error);
    EXPECT_EQ(rest.size(), 10u)
        << cols[index].first << " after " << last << " " << error;
  }
}

#endif  // FBMQ_WITH_SQLSERVER

}  // namespace
}  // namespace fbmq::internal
