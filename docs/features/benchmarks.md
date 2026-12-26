# Benchmarks (`fbmq_bench`)

Implemented in `bench/bench_main.cc` and built by default when `fbmq` is the top-level CMake project (`-DFBMQ_BUILD_BENCH=ON`).

## Purpose

`fbmq_bench` measures throughput (in millions of rows per second) of `fbmq` against the plain native client library for each database engine using an identical `events` table (`id`, `ts`, `level`, `host`, `msg`, `latency_ms`, `status`).

## Usage

```text
fbmq_bench sqlite <database file> [rows]
fbmq_bench duckdb <database file> [rows]
fbmq_bench postgres <libpq connection string> [rows]
fbmq_bench mysql "host=... port=... user=... password=... database=..." [rows]
fbmq_bench sqlserver "Server=...;Port=...;Database=...;UID=...;PWD=..." [rows]
```

- Default `rows` is `3,000,000`. For `mysql` and `sqlserver`, the maximum supported row count is `10,000,000`.
- If the `events` table is missing or has a different row count, `fbmq_bench` creates and populates it before benchmarking.
- The plain native client floor runs first without requiring a license. The `fbmq` benchmark cases require a usable license via `FBMQ_LICENSE`, `FBMQ_LICENSE_FILE`, or standard license paths.

## Measured Cases

Each case runs 5 times (`runs = 5`) and reports the best elapsed time, throughput in M rows/s, and ratio against the plain client floor (`xN.NN of floor`):

1. `plain <driver> (floor)`: Reads `SELECT * FROM events` using the raw client library (`sqlite3_step`, `PQsetChunkedRowsMode(4096)`, `duckdb_fetch_chunk`, `mysql_use_result`, or ODBC `SQLFetch` + `SQLGetData`) and touches every column value.
2. `all rows`: `fbmq::Session::Read` in callback mode with `RawText::kJson`, no time column, no filter.
3. `all rows + time`: Adds `time_column = "ts"`.
4. `filter`: Adds `Filter::AttrEquals("level", "ERROR") || Filter::Contains("reset", Case::kInsensitive)`.
5. `2 tags`: Adds two match tags (`status == "500"` and `msg` contains `"slow"`).
6. `all rows + time, no raw`: Sets `RawText::kNone` with `time_column = "ts"`.
