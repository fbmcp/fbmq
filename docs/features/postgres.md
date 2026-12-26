# PostgreSQL Driver

Implemented in `src/drivers/postgres.cc` and enabled by default via `-DFBMQ_WITH_POSTGRES=ON` (defines `FBMQ_WITH_POSTGRES`). Requires `libpq` 17 or newer (`LIBPQ_HAS_CHUNK_MODE`).

## Connection and Security Rules

- **Driver name:** `"postgres"`
- **`SourceSpec::connection`:** A `libpq` key-value string (`"host=db dbname=shop user=reader"`) or URI (`"postgresql://reader@db/shop"`).
- **Validation via `PQconninfoParse`:**
  - Must set `host` or `hostaddr`; otherwise fails with `StatusCode::kInvalidArgument`.
  - Rejects `service`, `servicefile`, and `passfile` keys.
  - Explicitly passes `passfile=/dev/null` (`NUL` on Windows) and, on `libpq` >= 18 where `servicefile` is recognized, `servicefile=/dev/null` to `PQconnectdbParams`, preventing `~/.pgpass` and service file reads.
  - Other unspecified parameters still inherit `PG*` environment variables from `libpq`.
- **Notice suppression:** Installs a no-op `PQsetNoticeProcessor` so server notices are not written to `stderr`.
- **Session setup (`kSetup`):** Runs immediately after connecting:
  ```sql
  SET TimeZone = 'UTC';
  SET DateStyle = 'ISO, YMD';
  SET IntervalStyle = 'iso_8601';
  SET extra_float_digits = 1;
  SET bytea_output = 'hex';
  SET client_encoding = 'UTF8';
  SET default_transaction_read_only = on;
  BEGIN TRANSACTION READ ONLY
  ```

## Chunked Streaming and Prefetching

- Executes queries with `PQsendQueryParams` (extended query protocol, which permits only one statement) and dialect placeholders `$1` with double-quote identifier quoting (`"..."`).
- Parameters are sent in text format with unspecified OIDs so the server coerces each cursor value to the compared column's type.
- Calls `PQsetChunkedRowsMode(conn, 4096)` so rows arrive in chunks of up to 4096 rows (`PGRES_TUPLES_CHUNK`, terminating with `PGRES_TUPLES_OK`).
- Statements returning `PGRES_COMMAND_OK` (no row set) are rejected with `StatusCode::kInvalidArgument`.
- `PgRows` spawns a dedicated background fetcher thread (`fetcher_`) that calls `PQgetResult` into a bounded queue (`kQueueMax = 4` chunks) while the engine consumes the current chunk.
- If iteration stops early (e.g., `Action::kStopAll`), `~PgRows()` invokes `PQcancel` via a `PGcancel` handle, wakes the fetcher, drains remaining `PGresult`s, and joins the thread.

## Type Mapping

Built-in PostgreSQL type OIDs are mapped in `TypeOf(Oid)`:

| PostgreSQL Type (OID) | `ValueType` | Notes |
| --- | --- | --- |
| `bool` (16) | `kBool` | Server text `"t"` / `"f"` |
| `bytea` (17) | `kBlob` | Hex string starting with `\x` decoded to raw bytes, then hex-encoded in records |
| `int2` (21), `int4` (23), `int8` (20), `oid` (26) | `kInteger` | Parsed with `std::from_chars` when needed |
| `float4` (700), `float8` (701), `numeric` (1700) | `kReal` | Exact text preserved for cursors; `real()` parses via `ParseDecimal` (returns quiet NaN for non-decimal values such as `NaN`/`Infinity`) |
| All other OIDs (including `timestamp`, `timestamptz`, `date`, `text`, `uuid`, `json`) | `kText` | Returned directly as UTF-8 text from `PQgetvalue` |
