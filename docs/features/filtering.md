# Filtering, Match Tags, and Explain Probes

Defined in `include/fbmq/filter.h` and implemented in `src/engine/filter.cc`, `src/engine/filter_compile.cc`, `src/engine/regex.cc`, and `src/engine/session.cc`.

## Filter Predicates and Combinators

`Filter` builds an immutable tree of `Filter::Node` predicates:

- `Filter::All()` (default constructor): Matches every record (`node_ == nullptr`).
- `Filter::None()`: Matches no record.
- `Filter::TimeRange(from_ns, to_ns)`: Matches records where `has_time(i)` is true and `from_ns <= timestamp_ns(i) < to_ns`. Records without a timestamp do not match.
- `Filter::Text(where, op, value, case)`: Evaluates `TextOp::kContains`, `TextOp::kEquals`, `TextOp::kPrefix`, or `TextOp::kExists` against `FieldRef::Raw()` (the row's JSON text) or `FieldRef::Attr(key)` (first matching attribute value, or `""` if missing/NULL).
  - Convenience builders: `Filter::Contains`, `Filter::ContainsAny` (returns `None()` on empty list), `Filter::AttrContains`, `Filter::AttrEquals`, `Filter::Exists`.
  - `Case::kInsensitive` folds ASCII letters (`A`–`Z` to `a`–`z`).
- `Filter::Regex(pattern, where = FieldRef::Raw(), case = Case::kSensitive)`: Perl-compatible regular expression searched anywhere in the target text.
- Boolean combinators: `operator&&`, `operator||`, and `operator!` (with algebraic simplifications for `Filter::All()`).

When `SessionSpec::raw == RawText::kNone`, `Session::Create` rejects any filter, tag, or probe that references `FieldRef::Raw()` with `StatusCode::kUnsupported`.

## Compilation and Evaluation

`CompiledFilter::Compile` runs once per `Session::Create`:

1. **Negation Normal Form (`ToNnf`):** Eliminates `kNot` nodes by pushing negation down via De Morgan's laws onto leaf predicates (`negate` flag) and flattening nested `kAnd` / `kOr` trees.
2. **Cost-based child ordering:** Assigns leaf costs (`kTime`/`kNone` = 1, `kExists` = 2, `kEquals`/`kPrefix` = 3, `kContains` = `4 + min(len, 64)/16 + (is_raw ? 2 : 0)`, `kRegex` = 100), sums child costs (capped at 1000), and stably sorts children of `kAnd` / `kOr` in ascending cost order so cheap predicates short-circuit before expensive ones.
3. **Flattened representation:** Stores nodes in contiguous `nodes_` and `children_` vectors. Case-insensitive text literals are pre-lowercased at compile time; `FindFolded` and `EqualsFolded` perform ASCII case-insensitive comparisons without allocating.
4. **PCRE2 JIT regex (`src/engine/regex.cc`):**
   - When built with `FBMQ_WITH_PCRE2`, compiles with `PCRE2_UTF | PCRE2_MATCH_INVALID_UTF` (plus `PCRE2_CASELESS` when case-insensitive) and calls `pcre2_jit_compile(code, PCRE2_JIT_COMPLETE)` as best-effort. Invalid patterns return `StatusCode::kInvalidArgument` with the PCRE2 error code in `Status::detail()`.
   - Uses a `thread_local` `pcre2_match_data` block per thread so concurrent `Session::Read()` calls share compiled `Regex` objects without locking.
   - When built without PCRE2 (`FBMQ_WITH_PCRE2=OFF` or not found under `AUTO`), `Regex::Compile` returns `StatusCode::kUnsupported`.

## Match Tags and Explain Probes

- **Match tags (`SessionSpec::tags`, up to `kMaxTags = 63`):** Evaluated alongside `SessionSpec::filter`. Each record receives a 64-bit tag mask in `RecordBatch::tag_masks()`: bit 0 is the primary filter, bit `k` (`1..63`) is tag `k - 1`. A row is kept if the primary filter or any tag passes (`mask != 0`). Rows kept solely by a tag (bit 0 clear) are counted in `Results::rows_tagged()` rather than `Results::rows_matched()`.
- **Explain probes (`SessionSpec::probes`, up to `kMaxProbes = 4096`):** When `probes` is non-empty, the session runs in explain mode: every row is kept regardless of filter/tag results, `tag_masks()` is populated, and `RecordBatch::probes()` stores `ceil(probes.size() / 64)` `uint64_t` words per row where bit `k % 64` of word `k / 64` records whether probe `k` matched.
- Exceeding `kMaxTags` or `kMaxProbes` fails `Session::Create` with `StatusCode::kLimitExceeded`.
