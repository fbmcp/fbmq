// Author: Ioannis Brant-Ioannidis

// Reads one table with fbmq and with the database's own client library, and
// prints rows per second for each.
//
//   fbmq_bench sqlite <database file> [rows]
//   fbmq_bench duckdb <database file> [rows]
//   fbmq_bench postgres <libpq connection string> [rows]
//   fbmq_bench mysql "host=... port=... user=... password=... database=..."
//   [rows] fbmq_bench sqlserver
//   "Server=...;Port=...;Database=...;UID=...;PWD=..." [rows]
//
// The table `events` is created with `rows` rows (default 3,000,000) when
// it is missing or has another number of rows. Every engine gets the same
// rows. The plain client's time (the floor) is measured first and needs no
// license; fbmq's own cases need one, from FBMQ_LICENSE or FBMQ_LICENSE_FILE.

#if defined(FBMQ_WITH_POSTGRES)
#include <libpq-fe.h>
#endif
#include <sqlite3.h>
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

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "fbmq/fbmq.h"

namespace {

void CreateSqlite(const std::string& path, int64_t rows) {
  sqlite3* db = nullptr;
  sqlite3_open(path.c_str(), &db);
  sqlite3_exec(db,
               "PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF;"
               "CREATE TABLE events (id INTEGER PRIMARY KEY, ts TEXT,"
               " level TEXT, host TEXT, msg TEXT, latency_ms REAL,"
               " status INTEGER);",
               nullptr, nullptr, nullptr);
  sqlite3_exec(db, "BEGIN", nullptr, nullptr, nullptr);
  sqlite3_stmt* st = nullptr;
  sqlite3_prepare_v2(db, "INSERT INTO events VALUES (?,?,?,?,?,?,?)", -1, &st,
                     nullptr);
  const char* levels[] = {"INFO", "INFO", "INFO", "WARN", "ERROR"};
  const char* msgs[] = {"request served", "cache miss for key user:1234",
                        "slow query on orders", "connection reset by peer",
                        "user \"admin\" signed in"};
  char ts[32];
  for (int64_t g = 1; g <= rows; ++g) {
    const int64_t sec = g / 10;
    std::snprintf(ts, sizeof(ts), "2026-11-%02d %02d:%02d:%02d.%03d",
                  static_cast<int>(1 + (sec / 86400) % 28),
                  static_cast<int>((sec / 3600) % 24),
                  static_cast<int>((sec / 60) % 60), static_cast<int>(sec % 60),
                  static_cast<int>((g % 10) * 100));
    std::string host = "web-" + std::to_string(g % 37);
    sqlite3_bind_int64(st, 1, g);
    sqlite3_bind_text(st, 2, ts, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, levels[g % 5], -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, msgs[(g * 7) % 5], -1, SQLITE_STATIC);
    sqlite3_bind_double(st, 6, static_cast<double>(g % 1000) / 7.0);
    sqlite3_bind_int(st, 7, g % 50 == 0 ? 500 : 200);
    sqlite3_step(st);
    sqlite3_reset(st);
  }
  sqlite3_finalize(st);
  sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr);
  sqlite3_close(db);
}

// The floor: step every row and touch every column's text, nothing else.
#if defined(FBMQ_WITH_POSTGRES)
bool CreatePostgres(const std::string& info, int64_t rows) {
  PGconn* c = PQconnectdb(info.c_str());
  if (PQstatus(c) != CONNECTION_OK) {
    std::fprintf(stderr, "%s", PQerrorMessage(c));
    PQfinish(c);
    return false;
  }
  PQsetNoticeProcessor(c, [](void*, const char*) {}, nullptr);
  PGresult* r = PQexec(c, "SELECT count(*) FROM events");
  const bool same = PQresultStatus(r) == PGRES_TUPLES_OK &&
                    std::atoll(PQgetvalue(r, 0, 0)) == rows;
  PQclear(r);
  bool ok = true;
  if (!same) {
    const std::string sql =
        "DROP TABLE IF EXISTS events;"
        "CREATE TABLE events (id bigint PRIMARY KEY, ts timestamptz,"
        " level text, host text, msg text, latency_ms float8, status int);"
        "INSERT INTO events SELECT g,"
        " '2026-11-01'::timestamptz + (g / 10) * interval '1 second'"
        "   + (g % 10) * interval '100 milliseconds',"
        " (ARRAY['INFO','INFO','INFO','WARN','ERROR'])[g % 5 + 1],"
        " 'web-' || (g % 37),"
        " (ARRAY['request served','cache miss for key user:1234',"
        "   'slow query on orders','connection reset by peer',"
        "   'user \"admin\" signed in'])[(g * 7) % 5 + 1],"
        " (g % 1000) / 7.0, CASE WHEN g % 50 = 0 THEN 500 ELSE 200 END"
        " FROM generate_series(1, " +
        std::to_string(rows) + ") g;";
    for (const char* step : {sql.c_str(), "VACUUM ANALYZE events"}) {
      r = PQexec(c, step);
      ok = PQresultStatus(r) == PGRES_COMMAND_OK;
      if (!ok) std::fprintf(stderr, "%s", PQresultErrorMessage(r));
      PQclear(r);
      if (!ok) break;
    }
  }
  PQfinish(c);
  return ok;
}

// The floor: fetch every row in chunks and touch every value, nothing else.
uint64_t PlainPostgres(const std::string& info) {
  PGconn* c = PQconnectdb(info.c_str());
  PQsendQueryParams(c, "SELECT * FROM events", 0, nullptr, nullptr, nullptr,
                    nullptr, 0);
  PQsetChunkedRowsMode(c, 4096);
  uint64_t bytes = 0;
  while (PGresult* r = PQgetResult(c)) {
    const int rows = PQntuples(r), cols = PQnfields(r);
    for (int i = 0; i < rows; ++i) {
      for (int k = 0; k < cols; ++k) {
        if (PQgetvalue(r, i, k) != nullptr) {
          bytes += static_cast<uint64_t>(PQgetlength(r, i, k));
        }
      }
    }
    PQclear(r);
  }
  PQfinish(c);
  return bytes;
}
#endif

// The same rows on every engine: row g (1-based) is at 2026-11-01 plus g/10
// seconds and (g%10)*100 ms.
#define FBMQ_LEVEL(g) "'INFO','INFO','INFO','WARN','ERROR'"
const char* kMsgs =
    "'request served','cache miss for key user:1234','slow query on orders',"
    "'connection reset by peer','user \"admin\" signed in'";

#if defined(FBMQ_WITH_DUCKDB)
bool CreateDuckdb(const std::string& path, int64_t rows) {
  duckdb_database db = nullptr;
  duckdb_connection c = nullptr;
  if (duckdb_open(path.c_str(), &db) != DuckDBSuccess ||
      duckdb_connect(db, &c) != DuckDBSuccess) {
    std::fprintf(stderr, "cannot open %s\n", path.c_str());
    return false;
  }
  duckdb_result r;
  bool ok = true;
  const bool same =
      duckdb_query(c, "SELECT count(*) FROM events", &r) == DuckDBSuccess &&
      duckdb_value_int64(&r, 0, 0) == rows;
  duckdb_destroy_result(&r);
  if (!same) {
    const std::string sql =
        std::string(
            "CREATE OR REPLACE TABLE events AS SELECT g AS id,"
            " TIMESTAMP '2026-11-01' + to_microseconds((g // 10) *"
            " 1000000 + (g % 10) * 100000) AS ts,"
            " ([") +
        FBMQ_LEVEL(g) +
        "])[g % 5 + 1] AS level,"
        " 'web-' || (g % 37) AS host, ([" +
        kMsgs +
        "])[(g * 7) % 5 + 1] AS msg, (g % 1000) / 7.0 AS latency_ms,"
        " CASE WHEN g % 50 = 0 THEN 500 ELSE 200 END AS status"
        " FROM range(1, " +
        std::to_string(rows + 1) + ") t(g)";
    ok = duckdb_query(c, sql.c_str(), &r) == DuckDBSuccess;
    if (!ok) std::fprintf(stderr, "%s\n", duckdb_result_error(&r));
    duckdb_destroy_result(&r);
  }
  duckdb_disconnect(&c);
  duckdb_close(&db);
  return ok;
}

// The floor: stream every chunk, as fbmq does, and touch every value.
uint64_t PlainDuckdb(const std::string& path) {
  duckdb_database db = nullptr;
  duckdb_connection c = nullptr;
  duckdb_config cfg = nullptr;
  duckdb_create_config(&cfg);
  duckdb_set_config(cfg, "access_mode", "READ_ONLY");
  duckdb_open_ext(path.c_str(), &db, cfg, nullptr);
  duckdb_destroy_config(&cfg);
  duckdb_connect(db, &c);
  duckdb_prepared_statement p = nullptr;
  duckdb_prepare(c, "SELECT * FROM events", &p);
  duckdb_result r;
  duckdb_execute_prepared_streaming(p, &r);
  uint64_t bytes = 0;
  const idx_t cols = duckdb_column_count(&r);
  while (duckdb_data_chunk chunk = duckdb_fetch_chunk(r)) {
    const idx_t n = duckdb_data_chunk_get_size(chunk);
    for (idx_t k = 0; k < cols; ++k) {
      duckdb_vector v = duckdb_data_chunk_get_vector(chunk, k);
      duckdb_logical_type t = duckdb_vector_get_column_type(v);
      const bool text = duckdb_get_type_id(t) == DUCKDB_TYPE_VARCHAR;
      duckdb_destroy_logical_type(&t);
      uint64_t* valid = duckdb_vector_get_validity(v);
      void* data = duckdb_vector_get_data(v);
      for (idx_t i = 0; i < n; ++i) {
        if (!duckdb_validity_row_is_valid(valid, i)) continue;
        bytes +=
            text
                ? duckdb_string_t_length(static_cast<duckdb_string_t*>(data)[i])
                : 8;
      }
    }
    duckdb_destroy_data_chunk(&chunk);
  }
  duckdb_destroy_result(&r);
  duckdb_destroy_prepare(&p);
  duckdb_disconnect(&c);
  duckdb_close(&db);
  return bytes;
}
#endif

// "key=value key=value", the fbmq MySQL connection string.
std::map<std::string, std::string> Pairs(const std::string& text) {
  std::map<std::string, std::string> out;
  std::istringstream in(text);
  std::string item;
  while (in >> item) {
    const auto eq = item.find('=');
    if (eq != std::string::npos) out[item.substr(0, eq)] = item.substr(eq + 1);
  }
  return out;
}

#if defined(FBMQ_WITH_MYSQL)
// Connects as fbmq does: utf8mb4, TLS when the server offers it.
MYSQL* MysqlConnect(const std::string& info) {
  auto kv = Pairs(info);
  MYSQL* m = mysql_init(nullptr);
  const my_bool off = 0;
  mysql_optionsv(m, MYSQL_SET_CHARSET_NAME, "utf8mb4");
  mysql_optionsv(m, MYSQL_OPT_SSL_VERIFY_SERVER_CERT, &off);
  const unsigned port = kv.count("port") ? std::stoul(kv["port"]) : 3306;
  if (mysql_real_connect(m, kv["host"].c_str(), kv["user"].c_str(),
                         kv["password"].c_str(), kv["database"].c_str(), port,
                         nullptr, 0) == nullptr) {
    std::fprintf(stderr, "%s\n", mysql_error(m));
    mysql_close(m);
    return nullptr;
  }
  return m;
}

bool CreateMysql(const std::string& info, int64_t rows) {
  MYSQL* m = MysqlConnect(info);
  if (m == nullptr) return false;
  bool same = false;
  if (mysql_query(m, "SELECT count(*) FROM events") == 0) {
    MYSQL_RES* res = mysql_store_result(m);
    MYSQL_ROW row = mysql_fetch_row(res);
    same = row != nullptr && std::atoll(row[0]) == rows;
    mysql_free_result(res);
  }
  bool ok = true;
  if (!same) {
    // Digits crossed seven times give the numbers 1 to 10,000,000.
    std::string g = "a.i";
    std::string from = "fbmq_bench_digits a";
    const char* names = "bcefhk";
    int64_t scale = 10;
    for (int k = 0; k < 6 && scale < rows * 10; ++k, scale *= 10) {
      g += std::string(" + ") + std::to_string(scale) + " * " + names[k] + ".i";
      from += std::string(", fbmq_bench_digits ") + names[k];
    }
    const std::string sql =
        std::string(
            "INSERT INTO events SELECT g,"
            " TIMESTAMPADD(MICROSECOND, (g % 10) * 100000,"
            " TIMESTAMPADD(SECOND, g DIV 10, '2026-11-01')),"
            " ELT(g % 5 + 1, ") +
        FBMQ_LEVEL(g) +
        "), CONCAT('web-', g % 37),"
        " ELT((g * 7) % 5 + 1, " +
        kMsgs +
        "), (g % 1000) / 7e0,"
        " IF(g % 50 = 0, 500, 200) FROM (SELECT " +
        g + " + 1 AS g FROM " + from + ") n WHERE g <= " + std::to_string(rows);
    for (const std::string& q :
         {std::string("DROP TABLE IF EXISTS events"),
          std::string("CREATE TABLE events (id BIGINT PRIMARY KEY,"
                      " ts DATETIME(3), level VARCHAR(8), host VARCHAR(16),"
                      " msg VARCHAR(64), latency_ms DOUBLE, status INT)"
                      " CHARACTER SET utf8mb4"),
          // A plain table: MySQL cannot read one temporary table twice in a
          // query.
          std::string("DROP TABLE IF EXISTS fbmq_bench_digits"),
          std::string("CREATE TABLE fbmq_bench_digits (i INT)"),
          std::string("INSERT INTO fbmq_bench_digits VALUES "
                      "(0),(1),(2),(3),(4),(5),(6),(7),(8),(9)"),
          sql, std::string("DROP TABLE fbmq_bench_digits"),
          std::string("ANALYZE TABLE events")}) {
      if (mysql_query(m, q.c_str()) != 0) {
        std::fprintf(stderr, "%s\n", mysql_error(m));
        ok = false;
        break;
      }
      if (MYSQL_RES* res = mysql_store_result(m)) mysql_free_result(res);
    }
  }
  mysql_close(m);
  return ok;
}

// The floor: stream the rows over the text protocol and touch every value.
uint64_t PlainMysql(const std::string& info) {
  MYSQL* m = MysqlConnect(info);
  if (m == nullptr) return 0;
  mysql_query(m, "SELECT * FROM events");
  MYSQL_RES* res = mysql_use_result(m);
  const unsigned cols = mysql_num_fields(res);
  uint64_t bytes = 0;
  while (MYSQL_ROW row = mysql_fetch_row(res)) {
    const unsigned long* len = mysql_fetch_lengths(res);
    for (unsigned k = 0; k < cols; ++k) {
      if (row[k] != nullptr) bytes += len[k];
    }
  }
  mysql_free_result(res);
  mysql_close(m);
  return bytes;
}
#endif

#if defined(FBMQ_WITH_SQLSERVER)
struct Odbc {
  SQLHENV env = SQL_NULL_HENV;
  SQLHDBC dbc = SQL_NULL_HDBC;
  SQLHSTMT st = SQL_NULL_HSTMT;
  ~Odbc() {
    if (st) SQLFreeHandle(SQL_HANDLE_STMT, st);
    if (dbc) {
      SQLDisconnect(dbc);
      SQLFreeHandle(SQL_HANDLE_DBC, dbc);
    }
    if (env) SQLFreeHandle(SQL_HANDLE_ENV, env);
  }
  // Through the same ODBC driver as fbmq.
  bool Open(const std::string& info) {
    const char* d = std::getenv("FBMQ_SQLSERVER_ODBC_DRIVER");
    std::string full = std::string("Driver={") +
                       (d && *d ? d : FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT) +
                       "};" + info;
    SQLAllocHandle(SQL_HANDLE_ENV, SQL_NULL_HANDLE, &env);
    SQLSetEnvAttr(env, SQL_ATTR_ODBC_VERSION,
                  reinterpret_cast<SQLPOINTER>(SQL_OV_ODBC3), 0);
    SQLAllocHandle(SQL_HANDLE_DBC, env, &dbc);
    const SQLRETURN rc =
        SQLDriverConnect(dbc, nullptr, reinterpret_cast<SQLCHAR*>(full.data()),
                         SQL_NTS, nullptr, 0, nullptr, SQL_DRIVER_NOPROMPT);
    if (!SQL_SUCCEEDED(rc)) {
      SQLCHAR state[6], msg[512];
      SQLINTEGER native;
      SQLSMALLINT n;
      SQLGetDiagRec(SQL_HANDLE_DBC, dbc, 1, state, &native, msg, sizeof(msg),
                    &n);
      std::fprintf(stderr, "%s\n", msg);
      return false;
    }
    SQLAllocHandle(SQL_HANDLE_STMT, dbc, &st);
    return true;
  }
  bool Exec(const std::string& sql) {
    SQLFreeStmt(st, SQL_CLOSE);
    const SQLRETURN rc = SQLExecDirect(
        st, reinterpret_cast<SQLCHAR*>(const_cast<char*>(sql.c_str())),
        SQL_NTS);
    if (!SQL_SUCCEEDED(rc) && rc != SQL_NO_DATA) {
      SQLCHAR state[6], msg[512];
      SQLINTEGER native;
      SQLSMALLINT n;
      SQLGetDiagRec(SQL_HANDLE_STMT, st, 1, state, &native, msg, sizeof(msg),
                    &n);
      std::fprintf(stderr, "%s\n", msg);
      return false;
    }
    return true;
  }
};

bool CreateSqlServer(const std::string& info, int64_t rows) {
  Odbc o;
  if (!o.Open(info)) return false;
  bool same = false;
  if (o.Exec("SELECT count_big(*) FROM events") &&
      SQL_SUCCEEDED(SQLFetch(o.st))) {
    SQLBIGINT n = 0;
    SQLGetData(o.st, 1, SQL_C_SBIGINT, &n, sizeof(n), nullptr);
    same = n == rows;
  }
  if (same) return true;
  const std::string sql =
      std::string("DROP TABLE IF EXISTS events;"
                  " WITH d AS (SELECT i FROM (VALUES (0),(1),(2),(3),(4),(5),(6),(7),(8),(9)) v(i)),"
                  " n AS (SELECT TOP (") + std::to_string(rows) +
      ") CAST(ROW_NUMBER() OVER (ORDER BY (SELECT NULL)) AS bigint) AS g"
      " FROM d a, d b, d c, d e, d f, d h, d k)"
      " SELECT g AS id, CAST(DATEADD(millisecond, (g % 10) * 100,"
      " DATEADD(second, g / 10, CAST('2026-11-01' AS datetime2(3)))) AS datetime2(3)) AS ts,"
      " CAST(CHOOSE(g % 5 + 1, " FBMQ_LEVEL(g) ") AS varchar(8)) AS level,"
      " CAST(CONCAT('web-', g % 37) AS varchar(16)) AS host,"
      " CAST(CHOOSE((g * 7) % 5 + 1, " + std::string(kMsgs) + ") AS nvarchar(64)) AS msg,"
      " CAST(g % 1000 AS float) / 7 AS latency_ms,"
      " CASE WHEN g % 50 = 0 THEN 500 ELSE 200 END AS status INTO events FROM n;";
  return o.Exec(sql);
}

// The floor: fetch every row forward-only, each value as text.
uint64_t PlainSqlServer(const std::string& info) {
  Odbc o;
  if (!o.Open(info) || !o.Exec("SELECT * FROM events")) return 0;
  SQLSMALLINT cols = 0;
  SQLNumResultCols(o.st, &cols);
  char buf[512];
  uint64_t bytes = 0;
  while (SQL_SUCCEEDED(SQLFetch(o.st))) {
    for (SQLUSMALLINT k = 1; k <= cols; ++k) {
      SQLLEN ind = 0;
      if (SQL_SUCCEEDED(
              SQLGetData(o.st, k, SQL_C_CHAR, buf, sizeof(buf), &ind)) &&
          ind > 0) {
        bytes += static_cast<uint64_t>(ind);
      }
    }
  }
  return bytes;
}
#endif

uint64_t PlainSqlite(const std::string& path) {
  sqlite3* db = nullptr;
  sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
  sqlite3_stmt* st = nullptr;
  sqlite3_prepare_v2(db, "SELECT * FROM events", -1, &st, nullptr);
  uint64_t bytes = 0;
  const int n = sqlite3_column_count(st);
  while (sqlite3_step(st) == SQLITE_ROW) {
    for (int c = 0; c < n; ++c) {
      sqlite3_column_text(st, c);
      bytes += static_cast<uint64_t>(sqlite3_column_bytes(st, c));
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(db);
  return bytes;
}

double Best(int runs, const std::function<void()>& fn) {
  double best = 1e30;
  for (int i = 0; i < runs; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    fn();
    best = std::min(best, std::chrono::duration<double>(
                              std::chrono::steady_clock::now() - t0)
                              .count());
  }
  return best;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr,
                 "usage: fbmq_bench sqlite|duckdb|postgres|mysql|sqlserver"
                 " <database> [rows]\n");
    return 2;
  }
  const std::string driver = argv[1];
  const std::string path = argv[2];
  const int64_t rows = argc > 3 ? std::atoll(argv[3]) : 3000000;
  if ((driver == "mysql" || driver == "sqlserver") && rows > 10000000) {
    std::fprintf(stderr, "%s: at most 10,000,000 rows\n", driver.c_str());
    return 2;
  }
  std::function<uint64_t()> plain;
  if (driver == "sqlite") {
    if (!std::filesystem::exists(path)) CreateSqlite(path, rows);
    plain = [&] { return PlainSqlite(path); };
#if defined(FBMQ_WITH_POSTGRES)
  } else if (driver == "postgres") {
    if (!CreatePostgres(path, rows)) return 1;
    plain = [&] { return PlainPostgres(path); };
#endif
#if defined(FBMQ_WITH_DUCKDB)
  } else if (driver == "duckdb") {
    if (!CreateDuckdb(path, rows)) return 1;
    plain = [&] { return PlainDuckdb(path); };
#endif
#if defined(FBMQ_WITH_MYSQL)
  } else if (driver == "mysql") {
    if (!CreateMysql(path, rows)) return 1;
    plain = [&] { return PlainMysql(path); };
#endif
#if defined(FBMQ_WITH_SQLSERVER)
  } else if (driver == "sqlserver") {
    if (!CreateSqlServer(path, rows)) return 1;
    plain = [&] { return PlainSqlServer(path); };
#endif
  } else {
    std::fprintf(stderr, "unknown driver %s\n", driver.c_str());
    return 2;
  }

  const int runs = 5;
  uint64_t bytes = 0;
  const double floor_s = Best(runs, [&] { bytes = plain(); });
  const std::string floor_name = "plain " + driver + " (floor)";
  std::printf("%-28s %8.3f s %8.2f M rows/s  (%.0f MB of values)\n",
              floor_name.c_str(), floor_s,
              static_cast<double>(rows) / floor_s / 1e6,
              static_cast<double>(bytes) / 1e6);
  std::fflush(stdout);

  fbmq::Context ctx;
  if (!ctx.license_info().usable) {
    std::fprintf(stderr, "No usable fbmq license.\n");
    return 1;
  }
  struct Case {
    const char* name;
    fbmq::SessionSpec spec;
  };
  fbmq::SessionSpec base;
  base.source.driver = driver;
  base.source.connection = path;
  base.source.table = "events";
  std::vector<Case> cases;
  cases.push_back({"all rows", base});
  fbmq::SessionSpec timed = base;
  timed.source.time_column = "ts";
  cases.push_back({"all rows + time", timed});
  fbmq::SessionSpec filtered = timed;
  filtered.filter = fbmq::Filter::AttrEquals("level", "ERROR") ||
                    fbmq::Filter::Contains("reset", fbmq::Case::kInsensitive);
  cases.push_back({"filter", filtered});
  fbmq::SessionSpec tagged = timed;
  tagged.tags = {fbmq::Filter::AttrEquals("status", "500"),
                 fbmq::Filter::AttrContains("msg", "slow")};
  cases.push_back({"2 tags", tagged});
  fbmq::SessionSpec bare = timed;
  bare.raw = fbmq::RawText::kNone;
  cases.push_back({"all rows + time, no raw", bare});

  for (const Case& c : cases) {
    auto s = fbmq::Session::Create(ctx, c.spec);
    if (!s.ok()) {
      std::fprintf(
          stderr, "%s: %s\n", c.name,
          std::string(fbmq::StatusCodeName(s.status().code())).c_str());
      return 1;
    }
    uint64_t kept = 0;
    const double t = Best(runs, [&] {
      kept = 0;
      fbmq::Results r = (*s)->Read({}, [&](const fbmq::RecordBatch& b) {
        kept += b.size();
        return fbmq::Action::kContinue;
      });
      if (!r.ok()) std::fprintf(stderr, "%s\n", std::string(r.error()).c_str());
    });
    // Only the filter drops rows; match tags only mark them.
    if (std::string(c.name) != "filter" &&
        kept != static_cast<uint64_t>(rows)) {
      std::fprintf(stderr, "%s: read %llu rows, not %lld\n", c.name,
                   static_cast<unsigned long long>(kept),
                   static_cast<long long>(rows));
      return 1;
    }
    std::printf("%-28s %8.3f s %8.2f M rows/s  x%.2f of floor, %llu kept\n",
                c.name, t, static_cast<double>(rows) / t / 1e6, t / floor_s,
                static_cast<unsigned long long>(kept));
  }
  return 0;
}
