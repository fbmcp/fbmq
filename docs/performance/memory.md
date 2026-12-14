# Memory

fbmq keeps the cost per row to a few appends to arrays that are already allocated.

- **Columns, not objects.** A batch is one array per field (`include/fbmq/record.h`). A row adds one entry to each, and its text goes into the batch's one heap.
- **Keys once per batch.** The column names are written into the heap when a batch starts. Every attribute key is a span pointing at them.
- **Values once.** The raw JSON is written first. A text value that needs no escaping is then a span into the raw text, not a copy. Only escaped values (with `"`, `\` or control bytes) are copied a second time, unescaped.
- **Dropped rows cost nothing later.** A row the filter drops is rolled back (`BatchWriter::DropRow`): the arrays and the heap shrink to where they were, and the next row reuses the space.
- **Reused batches.** With a callback, the same batch is cleared and refilled, so memory stays at one batch (up to 4096 rows, at most 1 GiB of heap) however many rows are read.
- **No raw text when it is not needed.** `RawText::kNone` skips building the JSON; values are then copied into the heap directly. A read without raw text is about 20% faster ([benchmarks.md](benchmarks.md)).
- **No connection held.** A session keeps only its compiled filters and settings; each read opens and closes its own connection.
- **Bounded fetching.** The PostgreSQL driver asks libpq for chunks of 4096 rows and keeps at most four chunks waiting ([postgres.md](postgres.md)), so a read of any size holds only a few chunks of text.
