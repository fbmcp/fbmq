# SQL Server Driver

Implemented in `src/drivers/sqlserver.cc` and enabled by default via `-DFBMQ_WITH_SQLSERVER=ON` (defines `FBMQ_WITH_SQLSERVER`). Links against ODBC (`unixODBC` on Unix, system ODBC on Windows).

## Driver Selection and Connection String

- **Driver name:** `"sqlserver"`
- **ODBC driver selection:** Uses the `FBMQ_SQLSERVER_ODBC_DRIVER` environment variable when set and non-empty; otherwise uses the build-time default `FBMQ_SQLSERVER_ODBC_DRIVER_DEFAULT` (the discovered `tdsodbc` library path, or `"FreeTDS"` if not found at configure time).
- **`SourceSpec::connection`:** Semicolon-delimited ODBC key-value settings parsed by `ParseOdbc` (`{...}` bracing with `}}` escaping).
- **Allowed keys (case-insensitive, no duplicates):**
  `server`, `port`, `database`, `uid`, `pwd`, `encrypt`, `trustservercertificate`, `tds_version`, `app`, `applicationintent`, `logintimeout`.
  - `server` is required. A leading `tcp:` / `TCP:` prefix on `server` is stripped for FreeTDS compatibility.
  - Keys such as `driver`, `dsn`, `filedsn`, and `savefile` are rejected with `StatusCode::kInvalidArgument`.
- **Login handling:** Connects with `SQLDriverConnectW` (`SQL_DRIVER_NOPROMPT`) and a default 15-second `SQL_ATTR_LOGIN_TIMEOUT`. Both the UTF-8 and UTF-16 connection strings are zero-filled in memory immediately after `SQLDriverConnectW` returns.

## Read-Only Limitation

SQL Server does not provide a read-only transaction mode, and a single SQL Server request can contain multiple statements or an explicit `COMMIT`.

- `fbmq` sets `SQL_ATTR_ACCESS_MODE = SQL_MODE_READ_ONLY`, disables autocommit (`SQL_AUTOCOMMIT_OFF`), and calls `SQLEndTran(..., SQL_ROLLBACK)` on disconnect.
- Because a query could still issue its own `COMMIT`, **callers must use a read-only SQL Server login**.
- SQL dialect uses `[...]` bracket quoting, `?` parameter placeholders, and `SELECT TOP (n)` instead of `LIMIT n`. Queries starting with `WITH` are rejected because SQL Server does not permit CTEs inside derived tables.

## Query Execution and Type Handling

- Executes statements via `SQLExecDirectW` after converting SQL to UTF-16 (`SQLWCHAR`). Rejects queries with `SQLNumResultCols == 0` (`StatusCode::kInvalidArgument`).
- Fetches rows forward-only with `SQLFetch` and reads columns via `SQLGetData` (streaming long `SQL_C_WCHAR` and `SQL_C_BINARY` values in 32 KiB chunks).
- On early stop, `~OdbcRows()` calls `SQLCancel` before freeing the statement handle.

| ODBC SQL Type | `ValueType` | Notes |
| --- | --- | --- |
| `SQL_TINYINT`, `SQL_SMALLINT`, `SQL_INTEGER`, `SQL_BIGINT` | `kInteger` | Fetched as `SQL_C_SBIGINT` |
| `SQL_BIT` | `kBool` | Fetched as `SQL_C_BIT` -> `"t"` / `"f"` |
| `SQL_REAL`, `SQL_FLOAT`, `SQL_DOUBLE` | `kReal` | Fetched as `SQL_C_DOUBLE`; `SQL_REAL` displays shortest `float` digits while `exact_text()` uses full `double` digits for cursor comparison |
| `SQL_DECIMAL`, `SQL_NUMERIC` | `kReal` | Fetched as wide text; leading `.` / `-.` normalized to `0.` / `-0.` |
| `SQL_TYPE_TIMESTAMP`, `SQL_TIMESTAMP` | `kText` | Fetched as `SQL_C_TYPE_TIMESTAMP`, formatted as ISO 8601 `YYYY-MM-DDTHH:MM:SS[.frac]` with column scale digits |
| `SQL_TYPE_DATE`, `SQL_DATE` | `kText` | Fetched as `SQL_C_TYPE_DATE`, formatted as `YYYY-MM-DD` |
| `SQL_SS_TIMESTAMPOFFSET` (-155) | `kText` | Fetched as text; normalized to ISO 8601 (`T` separator, no space before offset) |
| `SQL_BINARY`, `SQL_VARBINARY`, `SQL_LONGVARBINARY` | `kBlob` | Fetched as raw `SQL_C_BINARY` bytes |
| All other types (including `SQL_SS_TIME2` -154, `VARCHAR`, `NVARCHAR`) | `kText` | Fetched as `SQL_C_WCHAR` and converted from UTF-16 to UTF-8 |

Cursor parameter binding:
- `kInteger` -> `SQL_C_SBIGINT` / `SQL_BIGINT`.
- `kReal` -> `SQL_C_CHAR` / `SQL_VARCHAR`.
- `kText` -> ASCII strings bind as `SQL_C_CHAR` / `SQL_VARCHAR` (preserving `VARCHAR` collation order); non-ASCII strings bind as UTF-16 `SQL_C_WCHAR` / `SQL_WVARCHAR`.
