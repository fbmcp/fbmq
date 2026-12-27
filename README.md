# fbmq

`fbmq` (v4.0.0) is a C++20 database reader library that executes read-only queries against relational and analytical databases and returns rows as columnar record batches. It provides a C++ API, a C ABI (`libfbmq`), and a NativeAOT-compatible C# binding (`Fbmq`).

For the full documentation index, see [index.md](./index.md).

## Supported Drivers

Each driver is compiled into `fbmq` by default and can be toggled at CMake configure time:

| Driver | CMake Option | Client Library |
| --- | --- | --- |
| `sqlite` | `FBMQ_WITH_SQLITE` | SQLite 3 |
| `postgres` | `FBMQ_WITH_POSTGRES` | PostgreSQL `libpq` >= 17 |
| `sqlserver` | `FBMQ_WITH_SQLSERVER` | ODBC (`unixODBC` + FreeTDS or another SQL Server ODBC driver) |
| `mysql` | `FBMQ_WITH_MYSQL` | MariaDB Connector/C (`libmariadb`) |
| `duckdb` | `FBMQ_WITH_DUCKDB` | DuckDB C library (`libduckdb`) |

## Prerequisites

- CMake >= 3.24
- C++20 and C11 compiler (Clang or GCC)
- Optional PCRE2 (`pcre2-8`) for `Filter::Regex` (`FBMQ_WITH_PCRE2=AUTO` by default)
- Client headers and libraries for each enabled database driver
- .NET 8 SDK or newer to build the C# binding (`bindings/csharp/Fbmq/Fbmq.csproj`)

## Build and Test

Configure and build using the presets in [CMakePresets.json](./CMakePresets.json):

```bash
cmake --preset release
cmake --build --preset release
```

Available presets: `release`, `relwithdebinfo`, `debug`, `asan`, and `tsan`.

Run the test suite (set `FBMQ_LICENSE` before configuring so license-gated tests pass; PostgreSQL tests use `FBMQ_TEST_POSTGRES` or start a local instance via `initdb`/`pg_ctl`):

```bash
export FBMQ_LICENSE="FBM1...."
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

To build only specific drivers or disable tests/benchmarks:

```bash
cmake -B build/custom \
  -DFBMQ_WITH_POSTGRES=OFF \
  -DFBMQ_WITH_SQLSERVER=OFF \
  -DFBMQ_WITH_MYSQL=OFF \
  -DFBMQ_WITH_DUCKDB=OFF \
  -DFBMQ_BUILD_BENCH=OFF
cmake --build build/custom
```

Build the C# binding:

```bash
dotnet build bindings/csharp/Fbmq/Fbmq.csproj -c Release
```

Run the benchmark harness:

```bash
./build/release/bench/fbmq_bench sqlite /tmp/events.db 3000000
```

## Format and Lint

```bash
scripts/lint.sh                        # check every source file (needs uv)
scripts/lint.sh --fix                  # fix what the tools can fix
git config core.hooksPath .githooks    # once per clone: run the check before every commit
```

## Documentation

See [index.md](./index.md) for the complete map of architecture and feature documentation.
