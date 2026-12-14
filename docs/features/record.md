# The record

Every row becomes one record, the same shape for every database.

| Part | From the row |
|---|---|
| `timestamp_ns`, `time_flags` | The time column, see [sources.md](sources.md#times). |
| `raw` | The row as one compact JSON object, every selected column in order. Empty with `RawText::kNone`. |
| attributes | One per non-NULL column: the column name and the value as text. |
| `line_number` | The row's number in this read, from 1. |
| `byte_offset` | Always 0. |
| `input_index` | `ReadRequest::input_index`, for the caller's own bookkeeping. |

## Values

| Column value | Attribute | In `raw` |
|---|---|---|
| NULL | none | `null` |
| Integer | `42` | `42` |
| Real | the database's text, `10.5`, `3.0` | the same; `NaN` or `Inf` are quoted |
| Boolean (PostgreSQL) | `true`, `false` | `true`, `false` |
| Text | the text itself | a JSON string, escaped |
| Blob | lowercase hex, `00ff1a` | the hex as a JSON string |

Each driver decides which of these a column is; [postgres.md](postgres.md) lists the PostgreSQL types.

Example: the row `(3, 'ok', NULL, 'a"b')` of `(id, status, amount, note)` is

```
raw        = {"id":3,"status":"ok","amount":null,"note":"a\"b"}
attributes = id=3, status=ok, note=a"b
```

## Batches

Records come in `RecordBatch`es (`include/fbmq/record.h`) of up to 4096 records, held as columns: one array per field.
Text is a `Span` (offset, length) into the batch's heap. Every batch owns its heap, so a batch can outlive the session and the connection.
The column names are written into the heap once per batch, and every attribute key points at them.
A text value that needs no JSON escaping points into the raw JSON, so it is stored once.

With match tags or probes, the batch also holds a tag mask and probe bits per record ([filters.md](filters.md)).

## Results

`Session::Read` returns a `Results`:

| Member | Meaning |
|---|---|
| `status()`, `error()` | `Ok`, or what went wrong with the database's own message. |
| `rows_seen()` | Rows read from the database. |
| `rows_matched()` | Rows that passed the filter. |
| `rows_tagged()` | Rows kept only because a tag passed. |
| `bad_times()` | Rows whose time value was not a time. |
| `cursor()` | See [sources.md](sources.md#the-cursor). |
| `batches()`, `record_count()` | The kept records, when the read had no callback. |

With a callback, `Read(request, on_batch)` passes each full batch to the callback and keeps nothing; `Action::kStopAll` ends the read with status `Cancelled`.
