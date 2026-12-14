# Reading PostgreSQL fast

## The problem: taking turns

With one thread, a read from PostgreSQL takes turns. The server sends rows until the socket's buffer is full, then waits. The reader turns the rows it has into records, then waits for more.
The buffer is small (8 KB each way for a Unix socket on macOS: `net.local.stream.recvspace` and `sendspace`), so almost no work overlaps: the time is the server's time plus fbmq's time.
A sample of a single-threaded read spent most of its time in `poll`, waiting for the server.

## The fix: a fetcher thread

`PgRows` (`src/drivers/postgres.cc`) starts a fetcher thread for each read.

```mermaid
sequenceDiagram
  participant P as PostgreSQL
  participant F as Fetcher thread (libpq)
  participant Q as Queue (at most 4 chunks)
  participant E as Engine (reading thread)
  P->>F: rows
  F->>Q: chunk of 4096 rows
  P->>F: rows
  Q->>E: chunk
  Note over E: records, filter, batches
  F->>Q: next chunk
  Q->>E: next chunk
```

- The fetcher alone uses the connection after the first chunk. It asks libpq for the next chunk (`PQsetChunkedRowsMode`, 4096 rows) and puts it in a queue.
- The engine takes chunks from the queue in order. A chunk (`PGresult`) does not depend on the connection, so it can be read on the other thread.
- The queue holds at most four chunks. When it is full, the fetcher waits, so memory stays bounded.
- When the read stops early, the reading thread sends a cancel request (`PQcancel`). The fetcher then reads what is left and drops it, and the reading thread joins it.

Now the server sends while the engine builds records, and a read takes about as long as the server needs to send the rows.

## Numbers

From `fbmq_bench postgres` ([benchmarks.md](benchmarks.md)), 3,000,000 rows, a local server. The plain libpq loop runs on one thread, so it is a reference, not a floor: with the fetcher, fbmq reads as fast as the server sends.

| | Single thread | With the fetcher |
|---|---|---|
| All rows | 1.299 s | 0.828 s |
| Filter, with time | 1.556 s | 0.907 s |
| Plain libpq, one thread, nothing else | 0.866 s | |
