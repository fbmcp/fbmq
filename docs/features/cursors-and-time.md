# Cursors and Timestamp Parsing

Implemented in `src/engine/session.cc`, `src/engine/sql.cc`, and `src/core/time.cc`.

## Incremental Cursors

When `SourceSpec::cursor_column` is set:

- **SQL generation (`BuildReadSql`):**
  - Initial read (`ReadRequest::after` unset): appends `WHERE <quoted_cursor> IS NOT NULL ORDER BY <quoted_cursor>`.
  - Subsequent read (`ReadRequest::after` set): appends `WHERE <quoted_cursor> > <placeholder 1> ORDER BY <quoted_cursor>`.
  - Passing `ReadRequest::after` when `cursor_column` is empty fails with `StatusCode::kInvalidArgument`.
- **Opaque cursor token format (`CursorToken`):**
  - Constructed from the last row seen by the read loop (whether kept or filtered out): `<kind>:<value>`.
  - `i:<int64>` for `ValueType::kInteger`.
  - `r:<exact_numeric_text>` for `ValueType::kReal` (preserves exact decimal digits and `NaN` / `Infinity` / `-Infinity` via `Rows::exact_text`).
  - `t:<text>` for `ValueType::kText` and `ValueType::kBool`.
  - `ValueType::kBlob` in the cursor column fails the read with `StatusCode::kInvalidArgument`.
- **Parsing (`ParseCursor`):** Validates the `<kind>:` prefix and integer/numeric syntax before binding as `Param`. Unrecognized tokens fail with `StatusCode::kInvalidArgument`.
- **Error safety:** `Results::cursor()` is populated only when the read finishes with `Status::Ok()` (or `Action::kStopAll` after flushing). On any database or validation error, `Results::cursor()` is empty so the caller cannot accidentally skip rows that were not delivered.

## Timestamp Extraction and Parsing

When `SourceSpec::time_column` is set, the read loop locates the column by exact name (failing with `StatusCode::kInvalidArgument` if missing) and converts each row's value into `(timestamp_ns, time_flags)`:

| Column `ValueType` | Conversion Behavior | `TimeFlags` on Success |
| --- | --- | --- |
| `kNull` | No timestamp; not counted in `bad_times` | `kTimeNone` |
| `kInteger` | `EpochToNs(int64, time_unit)` with overflow check | `kTimePresent \| kTimeEpoch` |
| `kReal` | `EpochToNs(double, time_unit)` splitting whole and fractional parts | `kTimePresent \| kTimeEpoch` |
| `kText` (native driver time, e.g., DuckDB `DATE`/`TIMESTAMP*`) | `Rows::time()` -> `WallTimeToNs(secs, frac_ns, has_zone, time_offset_minutes)` | `kTimePresent` (`\| kTimeHasZone` if zoned) |
| `kText` (text parsing via `ParseTimeText`) | Trims ASCII spaces; accepts signed integer epoch text, or ISO 8601 date / datetime (`YYYY-MM-DD`, optional `T`/`t`/` ` + `HH:MM[:SS[(.|,)frac]]`, optional `Z`/`z` or `+/-HH[:MM]`) | `kTimePresent \| kTimeEpoch` (numeric) or `kTimePresent` (`\| kTimeHasZone` if zone present) |
| `kBlob`, `kBool`, or invalid/out-of-range values | Kept without a timestamp; increments `Results::bad_times()` | `kTimeNone` |

Details of `src/core/time.cc`:
- `TimeUnit` supports `kSeconds`, `kMilliseconds`, `kMicroseconds`, and `kNanoseconds`.
- `time_offset_minutes` (validated to `[-1440, 1440]` in `Session::Create`) is applied to timestamps without an explicit zone (minutes east of UTC, subtracted from wall time to obtain UTC).
- Calendar dates use proleptic Gregorian arithmetic (`DaysFromCivil`), validate month/day bounds including leap years, allow leap second `sec == 60`, and truncate fractional seconds beyond 9 digits (nanosecond precision).
- `WallTimeToNs` rejects values outside the `int64_t` nanosecond range (roughly 292 years before/after 1970) before multiplying.
