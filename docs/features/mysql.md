# MySQL and MariaDB Driver

Implemented in `src/drivers/mysql.cc` and enabled by default via `-DFBMQ_WITH_MYSQL=ON` (defines `FBMQ_WITH_MYSQL`). Links against MariaDB Connector/C (`libmariadb`).

## Connection and Security Rules

- **Driver name:** `"mysql"` (connects to both MySQL and MariaDB servers).
- **`SourceSpec::connection`:** Space-separated key-value pairs parsed by `ParseKeyValues` (single-quoted values support `\'` and `\\`).
- **Allowed keys (case-insensitive, no duplicates):**
  `host`, `port`, `user`, `password`, `database`, `ssl-mode`, `ssl-ca`, `connect-timeout`.
  - `host` is required and must be non-empty.
  - `port` must be an integer in `0..65535`.
  - `connect-timeout` defaults to `15` seconds.
  - `ssl-mode` defaults to `"preferred"` and accepts `"preferred"`, `"required"`, or `"verify-identity"`. `"required"` and `"verify-identity"` enable `MYSQL_OPT_SSL_ENFORCE`; `"verify-identity"` also enables `MYSQL_OPT_SSL_VERIFY_SERVER_CERT`. `ssl-ca` sets `MYSQL_OPT_SSL_CA`.
- **Client options:**
  - Disables `MYSQL_OPT_LOCAL_INFILE` (`0`) so a server cannot request local files.
  - Sets character set to `utf8mb4`.
  - Connects with client flags `0` (no `CLIENT_MULTI_STATEMENTS`, no `CLIENT_LOCAL_FILES`, no option files read).
- **Read-only session setup:**
  ```sql
  SET SESSION time_zone = '+00:00'
  SET SESSION TRANSACTION READ ONLY
  START TRANSACTION READ ONLY
  ```

## Prepared Statement Execution and Streaming

- Uses server-side prepared statements (`mysql_stmt_init`, `mysql_stmt_prepare`, `mysql_stmt_execute`), which restrict execution to a single statement.
- Dialect uses backtick identifier quoting (`` `...` ``), `?` parameter placeholders, and `LIMIT n`.
- Verifies `mysql_stmt_param_count(stmt) == params.size()` so user queries cannot contain stray `?` placeholders.
- Verifies `mysql_stmt_result_metadata(stmt) != nullptr` (statements returning no result set fail with `StatusCode::kInvalidArgument`).
- Fetches rows unbuffered via `mysql_stmt_fetch` into per-column bound buffers (256-byte initial text buffer; truncated values are re-fetched in full with `mysql_stmt_fetch_column`).
- On early stop, `~MysqlRows()` calls `mariadb_cancel(mysql_)` before `mysql_stmt_close(stmt_)` to avoid draining unread rows over the network.

## Type Mapping and Cursor Handling

| MySQL/MariaDB Field Type | `ValueType` | Notes |
| --- | --- | --- |
| `TINY`, `SHORT`, `INT24`, `LONG`, `YEAR`, `LONGLONG` (signed or `<= INT64_MAX`) | `kInteger` | Fetched as `MYSQL_TYPE_LONGLONG` |
| `UNSIGNED LONGLONG` (`> INT64_MAX`) | `kReal` | Formatted as exact unsigned decimal text (`huge = true`) so cursors stay exact |
| `FLOAT`, `DOUBLE` | `kReal` | Fetched as `MYSQL_TYPE_DOUBLE`; `FLOAT` displays shortest `float` digits while `exact_text()` uses full `double` digits |
| `DECIMAL`, `NEWDECIMAL` | `kReal` | Fetched as exact text; `real()` parses with `ParseDecimal` |
| `BIT` | `kBlob` | Fetched as raw bytes |
| `BLOB` variants, `STRING`/`VAR_STRING`/`VARCHAR` with binary charset (`charsetnr == 63`) | `kBlob` | Raw bytes (hex-encoded in records) |
| Non-binary strings, dates/times, `JSON`, `ENUM`, `SET` | `kText` | UTF-8 text |

Cursor parameter binding:
- `kInteger` -> `MYSQL_TYPE_LONGLONG`.
- `kReal` -> `MYSQL_TYPE_NEWDECIMAL` (exact decimal comparison on the server).
- `kText` -> `MYSQL_TYPE_STRING`.
