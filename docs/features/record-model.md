# Record Model and Columnar Batches

Defined in `include/fbmq/record.h` and built by `BatchWriter` in `src/engine/session.cc`.

## Structure-of-Arrays Layout (`RecordBatch`)

`fbmq` represents each database row as a record with one fixed timestamp slot and a variable list of key/value attributes (one per non-NULL column). Records are packed into `RecordBatch` instances of up to `RecordBatch::kCapacity = 4096` rows (or flushed earlier if `heap_.size() >= 1 GiB`).

Each batch stores parallel columns:

| Column / Accessor | Element Type | Meaning |
| --- | --- | --- |
| `timestamp_ns(i)` | `int64_t` | Nanoseconds since 1970-01-01T00:00:00Z (0 when `kTimePresent` is unset) |
| `time_flags(i)` | `uint16_t` | Bitmask of `TimeFlags`: `kTimePresent` (`1 << 0`), `kTimeHasZone` (`1 << 1`), `kTimeEpoch` (`1 << 3`) |
| `flags(i)` | `uint8_t` | `RecordFlags` (always `kRecordNone = 0` for database rows) |
| `byte_offset(i)` | `uint64_t` | Always `0` for database rows |
| `line_number(i)` | `uint64_t` | 1-based row number within the read (counts all rows seen before filtering) |
| `raw(i)` | `Span` -> `string_view` | JSON object of the row's columns (`RawText::kJson`), or empty (`RawText::kNone`) |
| `attr_begin(i)`, `attr_count(i)` | `uint32_t` | Slice `[begin, begin + count)` into `attrs_` for row `i` |
| `attrs_[a]` | `AttrSpan { key, value }` | Key and value `Span`s for each non-NULL column |
| `tag_masks()` | `span<const uint64_t>` | Present when tags or probes are configured; bit 0 = session filter, bit `k` = tag `k - 1` |
| `probes()`, `probe_words()` | `span<const uint64_t>` | Present for explain sessions; `ceil(probes.size() / 64)` words per row |
| `input_index()` | `uint32_t` | Copied from `ReadRequest::input_index` |

## Span Encoding and `heap_` Buffer

Every text value is addressed by a `Span { uint32_t offset; uint32_t length; }`. Bit 31 (`kOwnedBit = 0x80000000u`) indicates that `offset & ~kOwnedBit` indexes into `heap_`. Database batches own all their text, so every non-empty span has `kOwnedBit` set (and `fbmq_batch_view.base` is always `NULL`).

`BatchWriter` layout optimizations:
- On `Reset()`, `heap_` reserves 1 MiB and writes all column names once at the front; every row's attribute keys reuse those `Span`s.
- NULL columns are written as `null` in the JSON raw text (when `RawText::kJson` is active) and omitted from `attrs_`.
- Numbers (`kInteger`, `kReal`): emitted unquoted in JSON when `IsJsonNumber(text)` holds; special values like `NaN` or `Infinity` are emitted as JSON strings.
- Booleans (`kBool`): normalized to `"true"` or `"false"`.
- Binary (`kBlob`): lowercase hex-encoded (quoted in JSON).
- Strings (`kText`): when `RawText::kJson` is enabled and no JSON escaping is required (`!NeedsJsonEscape`), the attribute value `Span` points directly inside the JSON string in `heap_`. When escaping is required (`"`, `\`, or control characters `< 0x20`), the escaped string is written into the JSON object and the raw unescaped value is appended after `}` for the attribute span.

## Collection vs. Streaming Callback

- `Session::Read(request)` collects all `RecordBatch` instances into `Results::batches()`.
- `Session::Read(request, on_batch)` invokes `on_batch(const RecordBatch&)` for each full batch (and final partial batch), then calls `BatchWriter::Reset()`, reusing the same vector and `heap_` capacity. Returning `Action::kStopAll` stops the read and sets `Results::status()` to `StatusCode::kCancelled`.
