# The DuckDB driver

`driver = "duckdb"` reads a DuckDB database file through DuckDB's C API (`src/drivers/duckdb.cc`).
Build it with `FBMQ_WITH_DUCKDB` (on by default); it needs `libduckdb` (`brew install duckdb`, or the `libduckdb-*.zip` of a DuckDB release).

```cpp
fbmq::SourceSpec src{
    .driver = "duckdb",
    .connection = "/data/shop.duckdb",
    .table = "main.orders",
    .time_column = "created_at",
    .cursor_column = "id",
};
```

## Connection

`connection` is the path of the database file. `:memory:` is refused: there would be nothing to read.

The file is opened with:

| Setting | Why |
|---|---|
| `access_mode = READ_ONLY` | No write reaches the file. |
| `enable_external_access = false` | A query cannot read other files or URLs (`read_csv`, `read_parquet`, `ATTACH`, `COPY`). |
| `autoinstall_known_extensions`, `autoload_known_extensions` off | No extension is downloaded or loaded on its own. |
| `lock_configuration = true` | No `SET` in a query can turn any of these back. |

DuckDB allows one process to write a file, or many to read it. A read-only open fails while another process has the file open for writing.

## Statements

A statement must be exactly one `SELECT`: DuckDB splits the text itself (`duckdb_extract_statements`), and the prepared statement's type must be SELECT.
Rows stream in chunks (`duckdb_execute_prepared_streaming`), so memory stays bounded however large the result. A stop ends the query at once (`duckdb_interrupt`).

## Types

| DuckDB type | Kind | Attribute |
|---|---|---|
| `TINYINT` ... `BIGINT`, `UTINYINT` ... `UINTEGER` | integer | `42` |
| `UBIGINT`, `HUGEINT` | integer, or real above the int64 range | `18446744073709551615` (exact) |
| `FLOAT`, `DOUBLE` | real | the shortest exact form, `0.1`; `NaN`, `Infinity` |
| `DECIMAL` | real | exact, with its scale: `-0.005` |
| `BOOLEAN` | boolean | `true`, `false` |
| `BLOB` | blob | hex |
| `VARCHAR`, `ENUM`, `UUID` | text | the text |
| `DATE` | text | `2026-11-29` |
| `TIMESTAMP`, `TIMESTAMP_S`, `_MS`, `_NS` | text | `2026-11-29T10:00:01.123456`, as many fraction digits as the type has |
| `TIMESTAMPTZ` | text | in UTC: `2026-11-29T08:00:01.000000Z` |

Any other type (`LIST`, `STRUCT`, `MAP`, `INTERVAL`, `TIME`, ...) is refused with the column's name: cast it to `VARCHAR` in a query.
