# Safety and Hardening

`fbmq` enforces layered defenses across SQL construction, connection string validation, database driver configuration, and binary compilation.

## SQL Construction and Quoting (`src/engine/sql.cc`)

- **Identifier quoting:** Every table name (`QuoteQualified`, splitting on `.`) and column name (`QuoteIdentifier`) is wrapped in the dialect's identifier delimiters (`"..."` for SQLite/PostgreSQL/DuckDB, `` `...` `` for MySQL, `[...]` for SQL Server). Any embedded closing delimiter is doubled. Empty names, empty dot-separated segments, and embedded NUL bytes are rejected.
- **Query validation and wrapping (`TrimQuery` / `BuildReadSql`):**
  - Skips leading whitespace and SQL comments (`--` and `/* ... */`) and requires the query to begin with the keyword `SELECT` or `WITH`.
  - Strips trailing whitespace and semicolons and wraps the query as `SELECT * FROM (<body\n>) AS fbmq_q`. The trailing newline ensures a `--` comment on the last line of the user query does not comment out `) AS fbmq_q`.
  - Cursor values are never interpolated into SQL; they are always bound as statement parameters (`?1`, `$1`, or `?`).

## Connection String Restrictions (`src/core/conn_string.cc` and Drivers)

Drivers never pass arbitrary unvalidated connection options straight to client libraries:

- **SQLite:** Opens paths directly with `SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX` (no URI parsing).
- **DuckDB:** Rejects empty paths and `:memory:`; opens only local files with `access_mode=READ_ONLY`, `enable_external_access=false`, `autoinstall_known_extensions=false`, `autoload_known_extensions=false`, and `lock_configuration=true`.
- **PostgreSQL:** Parses with `PQconninfoParse`, requires `host` or `hostaddr`, rejects `service`, `servicefile`, and `passfile`, and explicitly overrides `passfile` (and `servicefile` on libpq >= 18) to `/dev/null` (`NUL` on Windows).
- **MySQL/MariaDB:** Parses with `ParseKeyValues` and allows only `host`, `port`, `user`, `password`, `database`, `ssl-mode`, `ssl-ca`, and `connect-timeout` (no duplicates, no NUL bytes). Disables `MYSQL_OPT_LOCAL_INFILE`, multi-statements, and option files.
- **SQL Server:** Parses with `ParseOdbc` and allows only `server`, `port`, `database`, `uid`, `pwd`, `encrypt`, `trustservercertificate`, `tds_version`, `app`, `applicationintent`, and `logintimeout` (no duplicates, no NUL bytes). Rejects `driver`, `dsn`, `filedsn`, and `savefile`. Zero-fills the assembled UTF-8 and UTF-16 connection strings in memory immediately after `SQLDriverConnectW`.

## Read-Only and Single-Statement Enforcement

| Driver | Single-Statement Enforcement | Read-Only Enforcement |
| --- | --- | --- |
| `sqlite` | `sqlite3_prepare_v3` tail check (`OnlySpaceOrComments`) | `SQLITE_OPEN_READONLY`, `SQLITE_DBCONFIG_DEFENSIVE`, `ENABLE_LOAD_EXTENSION=0`, `PRAGMA query_only = 1`, `sqlite3_stmt_readonly(stmt)` |
| `postgres` | Extended query protocol (`PQsendQueryParams`) | `SET default_transaction_read_only = on; BEGIN TRANSACTION READ ONLY` |
| `mysql` | Server-side prepared statement (`mysql_stmt_prepare`) + `CLIENT_MULTI_STATEMENTS` off + param count check | `SET SESSION TRANSACTION READ ONLY; START TRANSACTION READ ONLY` |
| `duckdb` | `duckdb_extract_statements` (`count == 1`) + `DUCKDB_STATEMENT_TYPE_SELECT` | `access_mode=READ_ONLY`, `enable_external_access=false`, `lock_configuration=true` |
| `sqlserver` | None at protocol level (rejects `WITH` queries and `SQLNumResultCols == 0`) | `SQL_MODE_READ_ONLY` + `SQL_AUTOCOMMIT_OFF` + `SQL_ROLLBACK` on close; **requires a read-only database login** because SQL Server allows a query to issue `COMMIT` |

## Binary Hardening (`cmake/FbmqHardening.cmake` & `cmake/FbmqFlags.cmake`)

- Enabled by default (`FBMQ_HARDEN=ON`, automatically off in sanitizer/fuzzer builds):
  - Unix: `-fstack-protector-strong`, `-fstack-clash-protection` (when supported).
  - Linux non-Debug: `-D_FORTIFY_SOURCE=2`, `-Wl,-z,relro`, `-Wl,-z,now`, `-Wl,-z,noexecstack`.
  - MSVC: `/GS`, `/guard:cf`, `/DYNAMICBASE`, `/NXCOMPAT`.
- Library objects compile with `-fno-exceptions -fno-rtti` and hidden symbol visibility (`CXX_VISIBILITY_PRESET hidden`).
