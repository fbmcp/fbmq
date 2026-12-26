# DuckDB Driver

Implemented in `src/drivers/duckdb.cc` and enabled by default via `-DFBMQ_WITH_DUCKDB=ON` (defines `FBMQ_WITH_DUCKDB`). Links against `libduckdb` using DuckDB's C API (`duckdb.h`).

## Connection and Locked Read-Only Configuration

- **Driver name:** `"duckdb"`
- **`SourceSpec::connection`:** File path to a DuckDB database file. Empty paths and `":memory:"` are rejected with `StatusCode::kInvalidArgument`.
- **Configuration applied before `duckdb_open_ext`:**
  - `access_mode = READ_ONLY`
  - `enable_external_access = false` (blocks `read_csv`, `read_parquet`, `ATTACH`, and URL reads)
  - `autoinstall_known_extensions = false`
  - `autoload_known_extensions = false`
  - `lock_configuration = true` (prevents `SET` from re-enabling any restricted option)
- Because DuckDB enforces single-writer / multiple-reader file locking, opening a file fails with `StatusCode::kSourceError` if another process holds it open for writing.

## Query Execution and Streaming Chunks

- Uses `duckdb_extract_statements` and rejects empty queries (`count == 0`) or multi-statement SQL (`count != 1`) with `StatusCode::kInvalidArgument`.
- Prepares the single statement via `duckdb_prepare_extracted_statement` and verifies `duckdb_prepared_statement_type(prep) == DUCKDB_STATEMENT_TYPE_SELECT` (non-SELECT statements fail with `StatusCode::kInvalidArgument`).
- Dialect uses `$1` placeholders, double-quote identifier quoting (`"..."`), and `LIMIT n`.
- Cursor binding: `kInteger` binds with `duckdb_bind_int64`; `kReal` and `kText` bind with `duckdb_bind_varchar_length` (DuckDB casts to the compared column type).
- Executes via `duckdb_execute_prepared_streaming` and pulls data chunks via `duckdb_fetch_chunk`. On early stop, `~DuckRows()` calls `duckdb_interrupt(conn_)` before destroying the chunk and result.

## Supported Column Types

Every result column type is checked against `Supported(duckdb_type)` before returning `DuckRows`. Unsupported types (such as nested `LIST`, `STRUCT`, `MAP`, or `INTERVAL`) fail with `StatusCode::kUnsupported` and a message advising the caller to cast the column to `VARCHAR`.

| DuckDB Type | `ValueType` | Notes |
| --- | --- | --- |
| `BOOLEAN` | `kBool` | `"t"` / `"f"` |
| `TINYINT`, `SMALLINT`, `INTEGER`, `BIGINT`, `UTINYINT`, `USMALLINT`, `UINTEGER` | `kInteger` | Signed 64-bit integer |
| `UBIGINT`, `HUGEINT` | `kInteger` or `kReal` | `kInteger` when fitting in `int64_t`; otherwise `kReal` with full decimal text preserved (`AppendHuge` for 128-bit values) |
| `FLOAT`, `DOUBLE` | `kReal` | Formats `NaN`, `Infinity`, `-Infinity`, or shortest digits (`FLOAT` uses `double` digits in `exact_text()`) |
| `DECIMAL` | `kReal` | Scaled exact decimal text from `SMALLINT`/`INTEGER`/`BIGINT`/`HUGEINT` storage |
| `VARCHAR` | `kText` | UTF-8 string from `duckdb_string_t` |
| `BLOB` | `kBlob` | Raw bytes from `duckdb_string_t` (hex-encoded in records) |
| `DATE` | `kText` | Formatted `YYYY-MM-DD`; also exposes direct `Rows::time()` (`TimeKind::kValue`, no zone) |
| `TIMESTAMP`, `TIMESTAMP_S`, `TIMESTAMP_MS`, `TIMESTAMP_NS`, `TIMESTAMP_TZ` | `kText` | Formatted ISO 8601 (`Z` suffix for `TIMESTAMP_TZ`); `INT64_MAX`/`-INT64_MAX` become `"infinity"`/`"-infinity"` (`TimeKind::kNoTime`); finite values expose direct `Rows::time()` (`TimeKind::kValue`) |
| `UUID` | `kText` | Top bit flipped back from DuckDB's sortable storage and formatted as canonical lowercase hyphenated UUID |
| `ENUM` | `kText` | Dictionary label resolved from `UTINYINT`/`USMALLINT`/`UINTEGER` index |
