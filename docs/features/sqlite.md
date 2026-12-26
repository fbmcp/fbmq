# SQLite Driver

Implemented in `src/drivers/sqlite.cc` and enabled by default via `-DFBMQ_WITH_SQLITE=ON` (defines `FBMQ_WITH_SQLITE`).

## Connection and Read-Only Enforcement

- **Driver name:** `"sqlite"`
- **`SourceSpec::connection`:** File path to a SQLite database file.
- **Open flags:** `sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX, nullptr)`. URI mode is intentionally omitted so `file:...?mode=rw` strings cannot bypass read-only opening.
- **Hardening configuration applied on open:**
  - `SQLITE_DBCONFIG_DEFENSIVE = 1`
  - `SQLITE_DBCONFIG_ENABLE_LOAD_EXTENSION = 0`
  - `SQLITE_DBCONFIG_DQS_DML = 0` and `SQLITE_DBCONFIG_DQS_DDL = 0` (double-quoted names are treated strictly as identifiers, never as string literals)
  - `PRAGMA query_only = 1`

## Query Execution and Validation

- Uses `sqlite3_prepare_v3` with dialect placeholders `?1` and double-quote identifier quoting (`"..."`).
- Rejects empty statements (`StatusCode::kInvalidArgument`).
- Checks the statement `tail` pointer and rejects any trailing content other than whitespace, semicolons, or SQL comments (`--` and `/* ... */`) with `"only one statement is allowed"`.
- Verifies `sqlite3_stmt_readonly(stmt) != 0`; statements that could write fail with `StatusCode::kInvalidArgument`.
- Steps rows synchronously via `sqlite3_step` and finalizes the statement on `SqliteRows` destruction.

## Type Mapping and Cursor Handling

| SQLite Storage Class | `ValueType` | Text / Value Notes |
| --- | --- | --- |
| `SQLITE_INTEGER` | `kInteger` | `sqlite3_column_int64` and `sqlite3_column_text` |
| `SQLITE_FLOAT` | `kReal` | `sqlite3_column_double`; `exact_text()` formats via `std::to_chars` (or `"Infinity"` / `"-Infinity"`) to avoid SQLite's 15-digit rounding in cursors |
| `SQLITE_TEXT` | `kText` | UTF-8 bytes via `sqlite3_column_text` + `sqlite3_column_bytes` |
| `SQLITE_BLOB` | `kBlob` | Raw bytes via `sqlite3_column_blob` + `sqlite3_column_bytes` (hex-encoded in records) |
| `SQLITE_NULL` | `kNull` | Omitted from record attributes; `null` in JSON raw text |

When binding cursor parameters (`Param`):
- `kInteger` binds with `sqlite3_bind_int64`.
- `kReal` binds with `sqlite3_bind_double` (`"Infinity"`/`"-Infinity"` map to `+/-HUGE_VAL`; `"NaN"` binds as NULL; numeric text is parsed via locale-independent `ParseReal`).
- `kText` binds with `sqlite3_bind_text(..., SQLITE_TRANSIENT)`.
