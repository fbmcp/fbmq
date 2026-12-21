# Benchmarks

`bench/bench_main.cc` builds `fbmq_bench`. It reads one table five times per case and prints the best time.

```sh
FBMQ_LICENSE=... cmake --preset release
cmake --build --preset release
./build/release/bench/fbmq_bench sqlite /tmp/events.db                       # creates 3,000,000 rows the first time
./build/release/bench/fbmq_bench postgres "host=/tmp/pg port=5432 dbname=postgres"   # creates the table events
./build/release/bench/fbmq_bench duckdb /tmp/events.duckdb
./build/release/bench/fbmq_bench mysql "host=127.0.0.1 port=3306 user=root password=... database=bench"
./build/release/bench/fbmq_bench sqlserver "Server=127.0.0.1;Port=1433;Database=tempdb;UID=sa;PWD=..."
```

A third argument sets the number of rows (MySQL and SQL Server: at most 10,000,000). Every engine gets the same rows: row `g` (from 1) is at 2026-11-01 plus
`g / 10` seconds and `(g % 10) * 100` ms, with level, host, message, latency and status derived from `g`. The table is
made again when it has another number of rows (SQLite: only when the file is missing).

The plain client loop runs first and needs no license. fbmq's own cases then need one; without it the program prints
the plain loop's time and stops.

The table `events` has seven columns: an integer id, a time, a level, a host, a message, a real latency and an integer status.
In SQLite the time is text; in PostgreSQL it is `timestamptz`.

The first line is the database's own client library with nothing else: SQLite stepping every row and fetching every column as text, libpq fetching every row in chunks of 4096 on one thread, DuckDB streaming chunks, MariaDB Connector/C streaming the text protocol (`mysql_use_result`, utf8mb4, TLS when the server offers it, as fbmq connects), or ODBC through the same driver as fbmq fetching each value as text. Each touches every value.
Only for SQLite and DuckDB is it a floor. For PostgreSQL fbmq fetches on a second thread; for MySQL and MariaDB it uses
prepared statements, the binary protocol; for SQL Server it fetches typed values. There the plain loop is a reference.
A case that keeps every row stops the program when it reads another number of rows than asked for.
Each fbmq case is shown as a multiple of it. For SQLite it is a floor. For PostgreSQL it is not: fbmq fetches on a second thread, which the plain loop does not.

## SQLite

Apple M4, macOS 15, SQLite 3.53.1, release build, 3,000,000 rows (241 MB of values):

| Case | Time | Rows per second | Of plain SQLite |
|---|---|---|---|
| Plain SQLite | 0.826 s | 3.63 M | 1.00 |
| All rows | 1.103 s | 2.72 M | 1.34 |
| All rows, with time | 1.156 s | 2.59 M | 1.40 |
| Filter (`level = ERROR` or raw contains `reset`), with time | 1.317 s | 2.28 M | 1.60 |
| Two match tags, with time | 1.273 s | 2.36 M | 1.54 |
| All rows, with time, no raw text | 0.907 s | 3.31 M | 1.10 |

SQLite runs in the reading thread, so its time and fbmq's add up. Of fbmq's own share, building the raw JSON is the largest part, which is why `RawText::kNone` is the fastest case.

## PostgreSQL

The same machine, PostgreSQL 18.1 on a Unix socket, libpq 18.1, 3,000,000 rows (241 MB of values):

| Case | Time | Rows per second | Of plain libpq |
|---|---|---|---|
| Plain libpq | 0.866 s | 3.46 M | 1.00 |
| All rows | 0.828 s | 3.62 M | 0.96 |
| All rows, with time | 0.837 s | 3.58 M | 0.97 |
| Filter, with time | 0.907 s | 3.31 M | 1.05 |
| Two match tags, with time | 0.848 s | 3.54 M | 0.98 |
| All rows, with time, no raw text | 0.833 s | 3.60 M | 0.96 |

fbmq reads as fast as the server sends: its fetcher thread keeps the server sending while the records are built ([postgres.md](postgres.md)). Without that thread, all rows took 1.299 s.

## The other engines

10,000,000 rows, Apple M4, macOS 15.7, the servers in Docker Desktop on the same machine, best of 5:

| Engine | Plain client | All rows | All rows, no raw text | Filter (20% kept) | All rows, of plain |
|---|---|---|---|---|---|
| DuckDB 2.0.1, file | 0.307 s | 2.478 s | 1.823 s | 3.043 s | 8.06 |
| SQLite 3, file | 2.751 s | 3.582 s | 3.045 s | 4.379 s | 1.30 |
| PostgreSQL 17, TCP | 5.079 s | 5.289 s | 5.297 s | 6.271 s | 1.04 |
| MariaDB 11.8, TCP | 8.213 s | 6.393 s | 5.006 s | 5.167 s | 0.78 |
| MySQL 8.4, TCP | 17.334 s | 14.527 s | 15.370 s | 15.026 s | 0.84 |
| SQL Server 2022, FreeTDS 1.6.5, TCP | 16.370 s | 9.536 s | 8.976 s | 10.269 s | 0.58 |

- **DuckDB is the furthest from its plain client.** DuckDB hands over about 30 M rows a second, and fbmq builds about 4 M
  records a second from them. The plain loop only reads each vector; fbmq turns every value into a record field, with
  its raw text. Most of the time is now in building the records, which every driver shares.
- **DuckDB was twice as slow before.** The first measurement (4.520 s for all rows, 14 times the plain client) spent
  over a third of fbmq's time in `snprintf`, writing each timestamp as text, and asked DuckDB for each column's data
  three times a value. The driver now writes the digits itself (the same text, checked against `snprintf` on 48
  million values) and looks the data up once a chunk of rows. It also hands times to the engine as values, so the
  engine need not parse back the text it just wrote (a small gain). The DuckDB and SQL Server rows above are from
  the run after these changes (ingestion-benchmarks, `2026-12-21-sources-relay`); the other rows from the first.
- **SQL Server** writes its dates and times without `snprintf` too. Its server runs under amd64 emulation on the
  arm64 laptop, so its numbers vary more than the others' between runs; the change cannot explain all of the
  11.8 → 9.5 s.
- **MySQL, MariaDB and SQL Server beat the plain loop,** because fbmq reads binary, typed values and the loop reads
  text. There the server sets the pace.

The numbers above them, for SQLite and PostgreSQL, were measured on rows counted from 0; the rows are now counted from
1, a change too small to move them.
