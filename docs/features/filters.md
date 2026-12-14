# Filters

A `Filter` (`include/fbmq/filter.h`) decides which rows stay. It is the same filter tree as in the other fbm readers, so a caller can build it the same way for any of them.

| Filter | Passes when |
|---|---|
| `All()`, `None()` | Always, never. |
| `TimeRange(from, to)` | The record has a time and `from <= time < to`. |
| `Text(field, op, value, case)` | The field `contains`, `equals`, starts with (`prefix`) the value, or `exists` (is not empty). |
| `Contains`, `ContainsAny`, `AttrEquals`, `AttrContains` | Shorthands for `Text`. |
| `Exists(field)` | The field is not empty. |
| `Regex(pattern, field, case)` | PCRE2 finds the pattern in the field. Needs PCRE2 at build time; else `Unsupported`. |
| `a && b`, `a \|\| b`, `!a` | And, or, not. |

A field is the raw text (`FieldRef::Raw()`) or an attribute (`FieldRef::Attr("status")`).
A missing attribute, which includes a NULL column, is the empty text.
`Case::kInsensitive` folds ASCII letters only.
The raw text is the row as JSON ([record.md](record.md)), so `Contains("\"host\":null")` finds rows where `host` is NULL.

A session with `RawText::kNone` has no raw text; a filter, tag or probe on the raw text then makes `Session::Create` return `Unsupported`.

## How a filter runs

`Session::Create` compiles each filter once (`src/engine/filter_compile.cc`): it pushes every `not` down to the leaves, and orders the children of each `and` and `or` so cheap tests (time, equals) run before costly ones (contains, regex).
Each row is tested right after it is written into the batch. A row that fails is rolled back, and its bytes are reused by the next row.

## Match tags

`SessionSpec::tags` holds up to 63 more filters. Each row is tested against the filter and every tag.
A row stays when the filter or any tag passes. Its tag mask has bit 0 set when the filter passed and bit k when tag k - 1 passed.
`rows_matched` counts rows that passed the filter, and `rows_tagged` rows kept only by a tag.

## Explain probes

`SessionSpec::probes` (up to 4096 filters) makes an explain session: every row is kept, its tag mask says what it passed (0: nothing), and each probe sets one bit of the row's probe words.
This is for showing why rows pass or not, on a small read; it keeps every row.
