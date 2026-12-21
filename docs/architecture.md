# Architecture of fbmq

fbmq is one library (`libfbmq`, static and shared) with a C++ API and a C API on top of it.
A client makes one `Context`, builds a `Session` from it, and calls `Read` on the session as often as it likes.
A driver talks to one kind of database and hands rows to the engine.
The engine does everything that is the same for every database: building the SQL, turning rows into records, times, the cursor, filtering and batching.

## Context

fbmq runs inside its caller's process. It opens the database connection itself, through the database's own client library.

```mermaid
flowchart LR
  app["Caller<br/>(C++ or C)"]
  subgraph proc["Caller's process"]
    api["fbmq API<br/>fbmq.h (C++), fbmq_c.h (C)"]
    lib["libfbmq"]
    drv["Driver<br/>(SQLite, PostgreSQL, MySQL,<br/>SQL Server, DuckDB)"]
  end
  lic[("fbmq.lic<br/>or token string")]
  db[("Database<br/>read only")]
  res["Results: record batches<br/>(time, raw row as JSON, attributes)<br/>and the cursor, or a batch callback"]

  app --> api --> lib
  lic --> lib
  lib --> drv --> db
  lib --> res --> app
```

## Modules

| Path | Responsibility |
|---|---|
| `include/fbmq/` | The public API. `fbmq.h`: Context, SourceSpec, SessionSpec, Session, ReadRequest, Results, licensing. `record.h`: the record batch. `filter.h`: filters. `status.h`: status codes. `fbmq_c.h`, `types_c.h`: the C API. |
| `src/engine/` | `session.cc`: Context, Session, the read loop and `BatchWriter`, which turns rows into a batch. `sql.cc`: quoting names and building the SELECT. `filter_compile.cc`: compiling filters. `regex.cc`: PCRE2. |
| `src/drivers/` | `driver.h`: the `Connection` and `Rows` interfaces every driver implements. `sqlite.cc`: the SQLite driver. `postgres.cc`: the PostgreSQL driver, over libpq. `mysql.cc`: the MySQL and MariaDB driver, over MariaDB Connector/C. `sqlserver.cc`: the SQL Server driver, over ODBC. `duckdb.cc`: the DuckDB driver. |
| `src/core/` | `time.cc`: reading a column value as a time. `number.h`: reading numbers the same in every locale. `names.cc`: status names. `conn_string.cc`: reading MySQL and ODBC connection strings. |
| `src/license/` | License tokens: Ed25519, the compiled-in public keys, where to find the token. |
| `src/capi/` | The C API over the C++ API. |
| `tests/` | GoogleTest tests. |
| `bench/` | `fbmq_bench`, the benchmark harness. |

## Inside a read

```mermaid
flowchart LR
  spec["SessionSpec<br/>source, filter, tags, probes"] --> create["Session::Create<br/>check license and spec,<br/>compile filters"]
  create --> read["Session::Read<br/>(after cursor, max rows)"]
  read --> sql["sql.cc<br/>quoted SELECT,<br/>cursor as a parameter"]
  sql --> conn["Driver<br/>Connection::Query"]
  conn --> rows["Rows::Next<br/>typed column values"]
  rows --> writer["BatchWriter<br/>raw JSON, attributes, time"]
  writer --> eval["Filter, tags, probes<br/>keep or drop the row"]
  eval --> batch["RecordBatch<br/>up to 4096 records"]
  batch --> out["Results or callback"]
```

## Design rules

- fbmq is standalone. It uses no other fbm library; the filter and record shapes are its own.
- A session holds no connection. Each `Read` opens one, reads, and closes it, so a session can be kept for a long time and used from several threads (`tests/read_test.cc` and `tests/postgres_test.cc` check this under ThreadSanitizer).
- A driver gives the engine typed values (null, integer, real, text, blob, boolean) one row at a time. Everything else is the engine's, so a record looks the same whatever the database.
- A driver that holds a date or time as a value may also hand it over as one (`Rows::time`), so the engine need not parse back the text the driver just wrote. `WallTimeToNs` (`src/core/time.cc`) gives the same time and flags as parsing that text. The DuckDB driver does this; the others give text.
- A read either finishes or reports a status. The cursor in the results is set only when every row read was delivered.
