<!-- Author: Ioannis Brant-Ioannidis -->

> [!IMPORTANT]
>
> AI-generated code is allowed. What is **not** allowed is submitting code you do not understand. You
> are 100% responsible for every line, however it was produced.

# fbmq

fbmq is a fast bare metal reader for databases: a C++20 library with a C API.
It reads the rows of a table or of a query from SQLite or PostgreSQL and returns every row as a record: an optional timestamp plus key-value attributes, one per column.
On the way it keeps only the rows that pass a filter, and it can remember where it stopped (a cursor), so the next read returns only new rows.

```cpp
fbmq::Context ctx;
auto session = fbmq::Session::Create(ctx, {
    .source = {.driver = "sqlite", .connection = "shop.db", .table = "orders",
               .time_column = "created_at", .cursor_column = "id"},
    .filter = fbmq::Filter::AttrEquals("status", "failed"),
});
fbmq::Results first = (*session)->Read();
fbmq::Results next = (*session)->Read({.after = first.cursor()});  // only rows added since
```

## Build, test, run

```sh
cmake --preset release
cmake --build --preset release
ctest --preset release
```

You need CMake 3.24+, a C++20 compiler and each driver's client library: SQLite 3, libpq 17 or newer, DuckDB, MariaDB Connector/C and unixODBC (`brew install sqlite libpq duckdb mariadb-connector-c unixodbc freetds`). Each driver can be left out: `-DFBMQ_WITH_SQLITE=OFF`, `-DFBMQ_WITH_POSTGRES=OFF`, `-DFBMQ_WITH_DUCKDB=OFF`, `-DFBMQ_WITH_MYSQL=OFF`, `-DFBMQ_WITH_SQLSERVER=OFF`. GoogleTest is downloaded at configure time, for tests only. PCRE2 is optional, for regex filters (`brew install pcre2`).
Other presets: `relwithdebinfo`, `debug`, `asan`, `tsan`.

Reading needs a license token (`FBMQ_LICENSE`, `FBMQ_LICENSE_FILE` or `fbmq.lic`). The tests need a real one: set `FBMQ_LICENSE` before configuring. See [docs/features/licensing.md](docs/features/licensing.md).

`fbmq_driver_tests` checks the DuckDB, MySQL/MariaDB and SQL Server drivers directly, without a license. The server tests run when `FBMQ_TEST_MYSQL`, `FBMQ_TEST_MARIADB` and `FBMQ_TEST_SQLSERVER` name a server (a connection string for the driver, with a user that may create tables), and are skipped otherwise.

The PostgreSQL tests need a server. They start their own when a PostgreSQL server is installed (`brew install postgresql@18`), or use the one named by `FBMQ_TEST_POSTGRES` (a libpq connection string) at configure time.

## Documentation

- [docs/architecture.md](docs/architecture.md): the modules of fbmq and how they connect.
- [docs/data-flow.md](docs/data-flow.md): one read followed from the SQL to the record batches.
- Features:
  - [docs/features/sources.md](docs/features/sources.md): drivers, tables and queries, the cursor, times.
  - [docs/features/postgres.md](docs/features/postgres.md): the PostgreSQL driver.
  - [docs/features/mysql.md](docs/features/mysql.md): the MySQL and MariaDB driver.
  - [docs/features/sqlserver.md](docs/features/sqlserver.md): the SQL Server driver, and why its login must be read-only.
  - [docs/features/duckdb.md](docs/features/duckdb.md): the DuckDB driver.
  - [docs/features/record.md](docs/features/record.md): how a row becomes a record, batches and results.
  - [docs/features/filters.md](docs/features/filters.md): filters, match tags and explain probes.
  - [docs/features/safety.md](docs/features/safety.md): why a config cannot change the database.
  - [docs/features/licensing.md](docs/features/licensing.md): license tokens and checks.
  - [docs/features/c-api.md](docs/features/c-api.md): the C API.
- Performance:
  - [docs/performance/memory.md](docs/performance/memory.md): one heap per batch, no allocation per value.
  - [docs/performance/postgres.md](docs/performance/postgres.md): fetching the next rows while the current ones are turned into records.
  - [docs/performance/benchmarks.md](docs/performance/benchmarks.md): the benchmark harness and its numbers.

## License

MIT, see [LICENSE](LICENSE).
