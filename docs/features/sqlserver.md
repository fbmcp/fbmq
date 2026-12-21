# The SQL Server driver

`driver = "sqlserver"` reads from Microsoft SQL Server through ODBC (`src/drivers/sqlserver.cc`). It is tested with SQL Server 2022 and FreeTDS.
Build it with `FBMQ_WITH_SQLSERVER` (on by default); it needs unixODBC and an ODBC driver for SQL Server at run time: FreeTDS (`brew install freetds`, `apt install tdsodbc`), or Microsoft's ODBC Driver 18 (not tested).

```cpp
fbmq::SourceSpec src{
    .driver = "sqlserver",
    .connection = "Server=db.example,1433;Database=shop;UID=reader;PWD=...",
    .table = "dbo.orders",
    .time_column = "created_at",
    .cursor_column = "id",
};
```

## Read-only is up to the login

**fbmq cannot keep a SQL Server query from writing.** SQL Server has no read-only transaction, and one request may hold more than one statement. So:

- Connect with a login that may only read: a user in `db_datareader` only, or with `SELECT` granted on the tables it needs and nothing else.
- Do not count on the rollback. fbmq reads in a transaction that it rolls back, but a query can send its own `COMMIT`, and then its writes stay.

Table reads are safe whatever the login: fbmq writes the `SELECT` itself, and names are quoted.

## Connection

`connection` is ODBC settings, `key=value` separated by `;`. A value in braces may hold anything; `}}` is a brace.

| Key | Meaning |
|---|---|
| `Server` | Required. `host`, `host,port`, `tcp:host,port` or `host\instance`. |
| `Port` | Default 1433. |
| `Database`, `UID`, `PWD` | The database and the login. |
| `Encrypt`, `TrustServerCertificate`, `TDS_Version`, `ApplicationIntent`, `App`, `LoginTimeout` | Passed to the ODBC driver. |

`Driver`, `DSN`, `FILEDSN`, `SAVEFILE` and any other key are refused: fbmq picks the driver, and no setting may make unixODBC load a library or read or write a file.
The driver is the one named by the `FBMQ_SQLSERVER_ODBC_DRIVER` environment variable (a name from `odbcinst.ini` or a library path), else FreeTDS's library found at build time, else the driver registered as `FreeTDS`.

## Names and queries

Names are quoted with brackets: `[dbo].[orders]`. A row limit is `SELECT TOP (n)`.
A query is wrapped in a derived table for the cursor, so SQL Server's rules for one apply:

- No `WITH` at the start: fbmq refuses it. Use a view, or a subquery.
- No `ORDER BY`, unless the query has `TOP`.
- Every column has a name: `count(*) AS n`.

## Cursor

Prefer an id or a time column as the cursor. A text cursor works on `NVARCHAR` columns, and on `VARCHAR` columns whose values are ASCII.
With other characters in a `VARCHAR` column, SQL Server can compare the cursor in another order than it sorts the column, and rows can be missed.

## Types

| SQL Server type | Kind | Attribute |
|---|---|---|
| `tinyint`, `smallint`, `int`, `bigint` | integer | `42` |
| `bit` | boolean | `true`, `false` |
| `real`, `float` | real | the shortest exact form |
| `decimal`, `numeric`, `money` | real | exact, with its scale |
| `binary`, `varbinary`, `image` | blob | hex |
| `datetime`, `datetime2`, `smalldatetime` | text | `2026-11-29T10:00:01.123`, as many fraction digits as the type has |
| `datetimeoffset` | text | `2026-11-29T10:00:01.123+02:00` |
| `date` | text | `2026-11-29` |
| everything else (`nvarchar`, `varchar`, `uniqueidentifier`, `xml`, `time`) | text | the text, as UTF-8 |

`datetime` and `datetime2` have no zone: they are read in `time_offset_minutes`.
