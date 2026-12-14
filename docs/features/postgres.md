# The PostgreSQL driver

`driver = "postgres"` reads from PostgreSQL through libpq (`src/drivers/postgres.cc`).
It needs libpq 17 or newer at build time, for reading rows in chunks; libpq 17 talks to every PostgreSQL server version still in use.

```cpp
fbmq::SourceSpec src{
    .driver = "postgres",
    .connection = "host=db.example dbname=shop user=reader sslmode=require",
    .table = "public.orders",
    .time_column = "created_at",
    .cursor_column = "id",
};
```

## Connection

`connection` is a libpq connection string: `key=value` pairs or a `postgresql://` URI.
Anything it leaves out, libpq takes from its usual places: the `PG*` environment variables (`PGHOST`, `PGPASSWORD`, ...), `~/.pgpass` and `pg_service.conf`.

Every read opens its own connection and sets, for that connection only:

| Setting | Why |
|---|---|
| `TimeZone = 'UTC'` | `timestamptz` values arrive in UTC, as `2026-11-29 10:00:01+00`. |
| `DateStyle = 'ISO, YMD'` | Dates and times arrive in ISO form, which the time reader reads. |
| `IntervalStyle = 'iso_8601'` | Intervals arrive in ISO 8601 form, `P1DT2H`. |
| `extra_float_digits = 1` | Floats arrive with every digit needed to be exact. |
| `bytea_output = 'hex'` | `bytea` arrives as hex. |
| `client_encoding = 'UTF8'` | Text arrives as UTF-8, like every record. |
| `default_transaction_read_only = on`, then `BEGIN TRANSACTION READ ONLY` | Nothing can write ([safety.md](safety.md#postgresql)). |

Server notices are dropped; fbmq never writes to stderr.

## Names

Every name is quoted, so it matches exactly, with case: the table `Orders` is not `orders`.
PostgreSQL folds unquoted names to lower case when it creates them, so write names as the catalog has them (usually lower case).
`schema.table` reads that schema's table; a bare table name follows the connection's `search_path`.

## Types

Values arrive in PostgreSQL's text form, which is what a record holds.

| PostgreSQL type | Kind | Attribute |
|---|---|---|
| `smallint`, `integer`, `bigint`, `oid` | integer | `42` |
| `real`, `double precision`, `numeric` | real | `0.1`, `12.50` (numeric keeps its scale) |
| `boolean` | boolean | `true`, `false` |
| `bytea` | blob | lowercase hex, `00ff1a` |
| `timestamptz` | text | `2026-11-29 10:00:01.5+00` |
| `timestamp`, `date`, `time` | text | `2026-11-29 10:00:01`, `2026-11-29` |
| `json`, `jsonb` | text | the JSON text, as a string in the raw JSON |
| everything else (`text`, `varchar`, `uuid`, `interval`, arrays, ...) | text | PostgreSQL's text form |

A time column can be `timestamptz` (has a zone), `timestamp` or `date` (in `time_offset_minutes`), or a number (an epoch in `time_unit`).
`infinity` and `NaN` are bad times.

## Cursor

`WHERE "id" > $1 ORDER BY "id"`, where the server gives `$1` the type of the cursor column.
So any type with an order works as a cursor: integers, `numeric`, `timestamptz`, text.
A float or numeric cursor can be `NaN` or `Infinity` (tokens `r:NaN`, `r:Infinity`). PostgreSQL sorts `NaN` after every number, so once a cursor is `NaN`, rows with ordinary values are not read any more.
An index on the cursor column lets the server read in order without sorting.

## Reading

Rows come in chunks of 4096, so a read of any size holds only a few chunks.
A second thread fetches the next chunks while the engine works on the current one ([performance/postgres.md](../performance/postgres.md)).
When a read stops early (a callback returns `kStopAll`), the driver asks the server to cancel the query, then closes the connection.

## Tests

`tests/postgres_test.cc` runs against a real server. Each test creates a schema of its own and drops it at the end.
`tests/CMakeLists.txt` takes the server from `FBMQ_TEST_POSTGRES` (a libpq connection string for a user that can create schemas) at configure time. Without it, it looks for an installed PostgreSQL server and starts a throwaway one for the test run (`tests/postgres_server.cmake`): a new data folder, a Unix socket in the build folder, no TCP port.
