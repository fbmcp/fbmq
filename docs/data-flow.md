# Data flow

This follows one `Read` from the request to the record batches.

```mermaid
sequenceDiagram
  participant C as Caller
  participant S as Session
  participant Q as sql.cc
  participant D as Driver
  participant W as BatchWriter
  C->>S: Read(after, max_rows)
  S->>Q: BuildReadSql(table or query, columns, cursor, limit)
  Q-->>S: SELECT ... WHERE "id" > ?1 ORDER BY "id" LIMIT n  (as the database writes it)
  S->>D: Open connection, Query(sql, [after])
  loop every row
    D-->>S: typed column values
    S->>W: raw JSON, attributes, time
    S->>S: cursor = this row's cursor value
    S->>S: filter, tags, probes
    alt kept
      W-->>W: row stays in the batch
    else dropped
      W-->>W: row rolled back
    end
    opt batch full (4096 rows)
      S-->>C: callback(batch), or keep it in the results
    end
  end
  S-->>C: Results: status, counters, cursor, batches
```

## 1. The SQL

`BuildReadSql` (`src/engine/sql.cc:84`) writes one SELECT.

- A table: `SELECT <columns or *> FROM <table>`. Every name is quoted ([safety](features/safety.md)).
- A query: `SELECT * FROM (<query>\n) AS fbmq_q`. The query is checked first: it must start with `SELECT` or `WITH` after comments, and a trailing `;` is removed.
- With a cursor column, the first read adds `WHERE <cursor> IS NOT NULL ORDER BY <cursor>`, and later reads add `WHERE <cursor> > ?1 ORDER BY <cursor>` (`$1` for PostgreSQL and DuckDB, `?` for MySQL and SQL Server, and `TOP` instead of `LIMIT` for SQL Server). The cursor value is always a bound parameter.
- `max_rows` adds `LIMIT n`.

`Session::Sql` returns this text without running it.

## 2. The rows

The driver opens a connection, sends the statement and hands the rows over one at a time (`src/drivers/`).
For each row it gives the engine each column's type (null, integer, real, text, blob, boolean) and value.
The PostgreSQL driver fetches the next chunks of rows on a second thread while the engine works on the current one ([performance/postgres.md](performance/postgres.md)).
Column positions for the time and cursor columns are looked up once, from the column names; a missing one is `InvalidArgument`.

## 3. Row to record

`BatchWriter` (`src/engine/session.cc:194`) appends the row to the current batch. See [record.md](features/record.md) for the exact shape.

- The raw text is the row as one compact JSON object, unless the session asked for `RawText::kNone`.
- Each non-NULL column becomes one attribute. A text value points into the raw JSON when it needed no escaping, so it costs no copy.
- The time column, when set, is read as a time ([sources.md](features/sources.md#times)). A value that is not a time counts in `bad_times` and leaves the record without a time.
- The cursor column's value is saved as a cursor token, for `Results::cursor` ([sources.md](features/sources.md#the-cursor)).

## 4. Filter

The compiled filter and tags are tested on the record. The row stays when the filter or any tag passes; else it is rolled back (`DropRow`, `session.cc:325`) and its bytes are reused by the next row.
An explain session (probes) keeps every row with its masks.

## 5. Delivery

A batch is full at 4096 records or 1 GiB of heap.
Without a callback, full batches are kept in the `Results`. With a callback, each full batch is passed to it and then dropped; `Action::kStopAll` ends the read with status `Cancelled`.
At the end the results hold the status, the counters (`rows_seen`, `rows_matched`, `rows_tagged`, `bad_times`) and the cursor of the last row read.
The cursor covers rows that were read but dropped by the filter, so the next read does not read them again.
After an error the results have no cursor: rows read since the last delivered batch were never delivered, and the next read must return them again.
