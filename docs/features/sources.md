# Sources

A `SourceSpec` (`include/fbmq/fbmq.h:132`) says where the rows come from.

| Field | Meaning |
|---|---|
| `driver` | The database kind: `duckdb`, `mysql` (MySQL and MariaDB), `postgres`, `sqlite` or `sqlserver`. `Drivers()` lists the drivers built in. An unknown name is `NotFound`. |
| `connection` | How to reach the database. `sqlite`, `duckdb`: the path of the database file. `postgres`: a libpq connection string. `mysql`: `key=value` settings. `sqlserver`: ODBC settings. |
| `table` | A table to read. Dots separate a schema from the table (`main.orders`). |
| `columns` | With `table`: the columns to read, in this order. Empty: every column. |
| `query` | One read-only `SELECT` or `WITH ... SELECT` statement, instead of a table. |
| `time_column` | The column that holds the row's time. Empty: records have no time. |
| `time_unit` | For a time stored as a number: seconds (default), milliseconds, microseconds or nanoseconds. |
| `time_offset_minutes` | For times written without a zone: minutes east of UTC, from -1440 to 1440. |
| `cursor_column` | A column that only grows, such as an id. See [The cursor](#the-cursor). |

Exactly one of `table` and `query` is set; `columns` goes with `table` only.
`Session::Create` checks all of this, and builds the SQL once, so a bad config fails there and not at the first read.

## Drivers

| Driver | Connection | Notes |
|---|---|---|
| `sqlite` | A file path. | Opened read-only. Built when `FBMQ_WITH_SQLITE` is on (the default). |
| `postgres` | A libpq connection string, `host=db.example port=5432 dbname=shop user=reader` or `postgresql://reader@db.example/shop`. | Every read runs in a read-only transaction. Built when `FBMQ_WITH_POSTGRES` is on (the default). See [postgres.md](postgres.md). |
| `duckdb` | A file path. | Opened read-only, with no access to other files or URLs. Built when `FBMQ_WITH_DUCKDB` is on (the default). See [duckdb.md](duckdb.md). |
| `mysql` | `host=db.example port=3306 user=reader password=... database=shop` | MySQL and MariaDB. Every read runs in a read-only transaction. Built when `FBMQ_WITH_MYSQL` is on (the default). See [mysql.md](mysql.md). |
| `sqlserver` | `Server=db.example,1433;Database=shop;UID=reader;PWD=...` | Over ODBC. **Read-only only with a read-only login.** Built when `FBMQ_WITH_SQLSERVER` is on (the default). See [sqlserver.md](sqlserver.md). |

## Tables and queries

A table read is `SELECT <columns or *> FROM <table>`.
A query read wraps the query: `SELECT * FROM (<query>) AS fbmq_q`, so the cursor and the limit work the same for both.
`Session::Sql(request)` returns the exact SQL of a read without running it.

## The cursor

With `cursor_column` set, every read is in the cursor's order and `Results::cursor()` is a token for the cursor value of the last row read.
Store the token as it is and pass it back as `ReadRequest::after`: the next read returns only rows after it.

```cpp
fbmq::Results first = session->Read();                       // WHERE "id" IS NOT NULL ORDER BY "id"
fbmq::Results next = session->Read({.after = first.cursor()}); // WHERE "id" > ?1 ORDER BY "id"
```

The token is `<kind>:<value>`, for example `i:42`, `r:0.30000000000000004` or `t:2026-11-29 10:00:02+00`.

| Kind | The value was | Compared as |
|---|---|---|
| `i` | An integer. | SQLite: an integer. |
| `r` | A real or a numeric, with every digit, so it is never rounded. `NaN`, `Infinity` and `-Infinity` as PostgreSQL writes them. | SQLite: a real. |
| `t` | Anything else, as text. | SQLite: text. |

PostgreSQL ignores the kind: the server gives the parameter the cursor column's own type, so a time cursor is compared as a time.
A token fbmq did not make (`42`, `x:1`, `i:3.5`) is `InvalidArgument`.

- Rows where the cursor is NULL are never read.
- The cursor counts rows that the filter dropped, so they are not read again.
- `ReadRequest::max_rows` limits a read (`LIMIT n`); the cursor then says where to go on.
- After an error the results have no cursor. Keep the previous one: the rows since then were not all delivered.
- A read with no rows has no cursor. Keep the previous one.
- The value is always a bound parameter, never part of the SQL.
- The kind keeps a computed column in a SQLite query right. Such a column has no type of its own, and SQLite puts every number before every text, so a number compared with text would be wrong.
- Use a column whose values are unique and grow with every new row (an id). With a column that can repeat (an update time), rows that share the last value and arrive later are not read.
- A blob cursor value is `InvalidArgument`.

## Times

The time column's value becomes the record's `timestamp_ns`:

| Value | Read as | Time flags |
|---|---|---|
| NULL | No time. | none |
| Integer or real | An epoch in `time_unit`. | present, epoch |
| Text of digits, `-` allowed | An epoch in `time_unit`. | present, epoch |
| ISO text | `YYYY-MM-DD`, then optionally `T`, `t` or a space and `HH:MM`, `:SS`, a fraction after `.` or `,` (to nanoseconds; more digits are dropped), then `Z`, `+HH:MM`, `-HHMM` or nothing. | present, plus has-zone when a zone is written |
| Anything else | No time, and counted in `Results::bad_times()`. | none |

Text without a zone is in `time_offset_minutes`. A blob, a boolean, `NaN` or `infinity` is a bad time.
A real epoch is exact to the nanosecond: the whole units and the fraction are converted apart.
The code is `src/core/time.cc`.
