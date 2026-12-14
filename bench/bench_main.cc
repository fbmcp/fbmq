// Author: Ioannis Brant-Ioannidis

// Reads one table with fbmq and with the database's own client library, and
// prints rows per second for each.
//
//   fbmq_bench sqlite <database file> [rows]
//   fbmq_bench postgres <libpq connection string> [rows]
//
// The table `events` is created with `rows` rows (default 3,000,000) when
// it is missing or has another number of rows. The license comes from
// FBMQ_LICENSE or FBMQ_LICENSE_FILE.

#if defined(FBMQ_WITH_POSTGRES)
#include <libpq-fe.h>
#endif
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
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
  for (int64_t i = 0; i < rows; ++i) {
    const int64_t sec = i / 10;
    std::snprintf(ts, sizeof(ts), "2026-11-%02d %02d:%02d:%02d.%03d",
                  static_cast<int>(1 + (sec / 86400) % 28),
                  static_cast<int>((sec / 3600) % 24),
                  static_cast<int>((sec / 60) % 60), static_cast<int>(sec % 60),
                  static_cast<int>((i % 10) * 100));
    std::string host = "web-" + std::to_string(i % 37);
    sqlite3_bind_int64(st, 1, i + 1);
    sqlite3_bind_text(st, 2, ts, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, levels[i % 5], -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, host.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 5, msgs[(i * 7) % 5], -1, SQLITE_STATIC);
    sqlite3_bind_double(st, 6, static_cast<double>(i % 1000) / 7.0);
    sqlite3_bind_int(st, 7, i % 50 == 0 ? 500 : 200);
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
        " FROM generate_series(1, " + std::to_string(rows) + ") g;";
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
                 "usage: fbmq_bench sqlite|postgres <database> [rows]\n");
    return 2;
  }
  const std::string driver = argv[1];
  const std::string path = argv[2];
  const int64_t rows = argc > 3 ? std::atoll(argv[3]) : 3000000;
  std::function<uint64_t()> plain;
  if (driver == "sqlite") {
    if (!std::filesystem::exists(path)) CreateSqlite(path, rows);
    plain = [&] { return PlainSqlite(path); };
#if defined(FBMQ_WITH_POSTGRES)
  } else if (driver == "postgres") {
    if (!CreatePostgres(path, rows)) return 1;
    plain = [&] { return PlainPostgres(path); };
#endif
  } else {
    std::fprintf(stderr, "unknown driver %s\n", driver.c_str());
    return 2;
  }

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

  const int runs = 5;
  uint64_t bytes = 0;
  const double floor_s = Best(runs, [&] { bytes = plain(); });
  const std::string floor_name = "plain " + driver + " (floor)";
  std::printf("%-28s %8.3f s %8.2f M rows/s  (%.0f MB of values)\n",
              floor_name.c_str(), floor_s,
              static_cast<double>(rows) / floor_s / 1e6,
              static_cast<double>(bytes) / 1e6);
  for (const Case& c : cases) {
    auto s = fbmq::Session::Create(ctx, c.spec);
    if (!s.ok()) {
      std::fprintf(stderr, "%s: %s\n", c.name,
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
    std::printf("%-28s %8.3f s %8.2f M rows/s  x%.2f of floor, %llu kept\n",
                c.name, t, static_cast<double>(rows) / t / 1e6, t / floor_s,
                static_cast<unsigned long long>(kept));
  }
  return 0;
}
