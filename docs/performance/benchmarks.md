# Benchmarks

`bench/bench_main.cc` builds `fbmq_bench`. It reads one table five times per case and prints the best time.

```sh
FBMQ_LICENSE=... cmake --preset release
cmake --build --preset release
./build/release/bench/fbmq_bench sqlite /tmp/events.db                       # creates 3,000,000 rows the first time
./build/release/bench/fbmq_bench postgres "host=/tmp/pg port=5432 dbname=postgres"   # creates the table events
```

The table `events` has seven columns: an integer id, a time, a level, a host, a message, a real latency and an integer status.
In SQLite the time is text; in PostgreSQL it is `timestamptz`.

The first line is the database's own client library with nothing else: SQLite stepping every row and fetching every column as text, or libpq fetching every row in chunks of 4096 on one thread and touching every value.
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
