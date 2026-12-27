# Internal Architecture

`fbmq` is a C++20 library that executes a single read-only SQL statement against a database, streams rows into structure-of-arrays (`RecordBatch`) batches, evaluates compiled filters, match tags, and explain probes on each row, and returns either collected batches or zero-copy batch callbacks.

## Build Targets and Compilation Model

`CMakeLists.txt` defines three core library targets:

- `fbmq_objects` (`OBJECT`): Compiles all core, engine, C API, license, and enabled driver sources once with `-fno-exceptions`, `-fno-rtti`, hidden symbol visibility (`CXX_VISIBILITY_PRESET hidden`), and position-independent code.
- `fbmq` (`STATIC`, alias `fbmq::fbmq`): Static archive built from `fbmq_objects`.
- `fbmq_shared` (`SHARED`, alias `fbmq::fbmq_shared`, controlled by `FBMQ_BUILD_SHARED=ON`): Shared library (`libfbmq.so` or `libfbmq.dylib`, version `4.0.0`, SOVERSION `4`). On macOS with `FBMQ_PCRE2_STATIC=ON`, PCRE2 symbols are hidden with `-unexported_symbol,_pcre2_*`.

Compiler hardening (`cmake/FbmqHardening.cmake`, controlled by `FBMQ_HARDEN=ON`, disabled in sanitizer/fuzzer builds):
- Unix: `-fstack-protector-strong`, `-fstack-clash-protection` (when supported).
- Linux non-Debug: `-U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2`, `-Wl,-z,relro`, `-Wl,-z,now`, `-Wl,-z,noexecstack`.

Release builds enable LTO (`FBMQ_LTO=ON` when supported and not under sanitizers) and strip dead code and symbols (`-Wl,-s -Wl,--gc-sections` on Linux, `-Wl,-x -Wl,-S -Wl,-dead_strip` on macOS). `src/license/license.cc` and `src/license/ed25519_verify.cc` receive additional section and optimization flags (`FBMQ_OBFUSCATE_FLAGS`).

## Core Data Flow

```text
Context (verifies FBM1 license once)
   │
   ▼
Session::Create(ctx, SessionSpec)
   ├── Validates driver, table/query exclusivity, tag/probe limits, time_offset_minutes
   ├── Validates SQL generation via BuildReadSql()
   └── Compiles filter, tags (<= 63), and probes (<= 4096) into CompiledFilter
   │
   ▼
Session::Read(ReadRequest, [BatchCallback])
   ├── Re-checks cached license expiry (CheckCachedLicense)
   ├── Parses optional `after` cursor token into Param
   ├── Opens a fresh read-only Connection via driver Open*()
   ├── Executes single parameterized SQL query -> Rows
   ├── Locates optional time_column and cursor_column indices
   └── Row loop:
         1. rows.Next()
         2. Update cursor token (rejecting BLOB cursors)
         3. Extract/parse timestamp -> (timestamp_ns, time_flags)
         4. BatchWriter::AddRow() -> writes JSON raw text + attribute spans into heap_
         5. Evaluate CompiledFilter / tags / probes
         6. DropRow() on reject, or flush batch at 4096 rows / 1 GiB heap
```

`Context` and `Session` are immutable and thread-safe after construction. Each `Session::Read()` opens its own database connection and closes it when the read finishes, allowing concurrent reads on the same `Session`.

## Driver Abstraction

`src/drivers/driver.h` defines the internal contract shared by all five drivers:

- `Connection`: Represents one read-only database connection. Exposes `Query(sql, params, error) -> Result<std::unique_ptr<Rows>>`.
- `Rows`: Forward-only row cursor with column metadata (`column_count`, `column_name`), per-column value type (`ValueType`: `kNull`, `kInteger`, `kReal`, `kText`, `kBlob`, `kBool`), and accessors (`text`, `integer`, `real`, `exact_text`, `time`). Values remain valid only until the next `Next()` call.
- `Dialect`: Captures per-driver SQL syntax differences (`placeholder`, `quote_open`, `quote_close`, `top`). `DialectFor(driver)` in `src/engine/sql.cc` returns the dialect for any known driver name regardless of compile-time flags:

| Driver | Placeholder | Identifier Quotes | Row Limit Syntax |
| --- | --- | --- | --- |
| `sqlite` | `?1` | `"..."` | `LIMIT n` |
| `postgres` | `$1` | `"..."` | `LIMIT n` |
| `duckdb` | `$1` | `"..."` | `LIMIT n` |
| `mysql` | `?` | `` `...` `` | `LIMIT n` |
| `sqlserver` | `?` | `[...]` | `SELECT TOP (n)` |

## SQL Generation

`src/engine/sql.cc` builds every statement sent to a driver:

- **Table sources:** Quotes each dot-separated segment of `table` (`QuoteQualified`) and each entry in `columns` (`QuoteIdentifier`), doubling embedded closing quote characters and rejecting empty names or NUL bytes. Empty `columns` emits `*`.
- **Query sources:** `TrimQuery` skips leading whitespace and `--`/`/* ... */` comments, verifies the statement begins with the word `SELECT` or `WITH`, strips trailing whitespace and semicolons, and wraps the body in a derived table: `SELECT * FROM (<body\n>) AS fbmq_q`. For `sqlserver` (`dialect.top == true`), `WITH` queries are rejected because SQL Server disallows CTEs inside derived tables.
- **Cursors:** When `cursor_column` is set, appends `WHERE <quoted_cursor> > <placeholder 1>` (when `after` is set) or `WHERE <quoted_cursor> IS NOT NULL` (initial read), followed by `ORDER BY <quoted_cursor>`.
- **Row limits:** Appends `LIMIT n` or inserts `TOP (n)` for SQL Server when `max_rows > 0`.

## Record Batching and `BatchWriter`

`RecordBatch` (`include/fbmq/record.h`) stores up to `kCapacity = 4096` records in parallel vectors (`timestamps_`, `time_flags_`, `flags_`, `raw_`, `byte_offsets_`, `line_numbers_`, `attr_begin_`, `attr_count_`, `attrs_`, `tags_`, `probes_`) backed by a single contiguous string buffer `heap_` (pre-reserved to 1 MiB, flushed when `size() == 4096` or `heap_.size() >= 1 GiB`).

`BatchWriter` (`src/engine/session.cc`) minimizes copying:

- On `Reset()`, column names are written once at the start of `heap_`, and their `Span`s are reused across all rows in the batch.
- When `RawText::kJson` is enabled, each row is serialized as a JSON object into `heap_`. For non-NULL text values that need no JSON escaping (`!NeedsJsonEscape`), the attribute value `Span` points directly into the JSON string inside `heap_`. Values requiring escaping are escaped into the JSON object and appended unescaped after the closing `}` for the attribute span.
- NULL columns appear as `null` in the JSON raw text and are omitted from the row's attributes.
- When a row fails the filter (and no tag keeps it), `DropRow()` pops the last element from each vector and truncates `heap_` and `attrs_` back to the saved marks.
- In callback mode (`on_batch`), the same `RecordBatch` storage is cleared and reused across batches without reallocating its vectors.

## Filter Compilation and Evaluation

`src/engine/filter.cc` builds immutable `Filter::Node` trees. `CompiledFilter::Compile` (`src/engine/filter_compile.cc`) compiles each tree once during `Session::Create`:

1. **Negation Normal Form (NNF):** Pushes `kNot` nodes down to leaves using De Morgan's laws and flattens nested `kAnd` / `kOr` nodes.
2. **Cost-based reordering:** Assigns static costs (`kTime`/`kNone` = 1, `kExists` = 2, `kEquals`/`kPrefix` = 3, `kContains` = 4..8 plus +2 on raw text, `kRegex` = 100) and stably sorts children of `kAnd`/`kOr` so cheaper checks short-circuit before regexes.
3. **Flattening:** Packs compiled nodes into flat `nodes_` and `children_` arrays. Case-insensitive text literals are ASCII-lowercased at compile time.
4. **Regex compilation:** `src/engine/regex.cc` compiles patterns with `PCRE2_UTF | PCRE2_MATCH_INVALID_UTF` (plus `PCRE2_CASELESS` when case-insensitive), attempts `pcre2_jit_compile(..., PCRE2_JIT_COMPLETE)`, and reuses a `thread_local` `pcre2_match_data` block per thread during matching. If built without PCRE2, `Regex::Compile` returns `StatusCode::kUnsupported`.

## Safety and Connection Validation

`src/core/conn_string.cc` parses `mysql` (`ParseKeyValues`) and `sqlserver` (`ParseOdbc`) connection strings and enforces an explicit key allow-list (`OnlyKeys`) with duplicate-key rejection. PostgreSQL parses via `PQconninfoParse`, requires `host` or `hostaddr`, rejects `service`/`servicefile`/`passfile`, and forces `passfile` (and `servicefile` on libpq >= 18) to `/dev/null`. SQLite opens with `SQLITE_OPEN_READONLY` (no URI mode), `SQLITE_DBCONFIG_DEFENSIVE`, disabled extension loading, disabled double-quoted string literals, `PRAGMA query_only = 1`, and checks `sqlite3_stmt_readonly`. DuckDB opens with `access_mode=READ_ONLY`, `enable_external_access=false`, disabled extension auto-install/autoload, and `lock_configuration=true`.

## C ABI and C# Binding

`src/capi/fbmq_c.cc` wraps the C++ API in opaque handles (`fbmq_context`, `fbmq_filter`, `fbmq_session`, `fbmq_results`) and exposes zero-copy `fbmq_batch_view` structs verified at compile time with `static_assert`s against `fbmq::Span`, `fbmq::AttrSpan`, and all enum values.

`bindings/csharp/Fbmq/` targets `net8.0` with `<IsAotCompatible>true</IsAotCompatible>`. It registers a `DllImportResolver` (`FbmqLibrary`) that resolves `FBMQ_LIBRARY`, then `runtimes/<rid>/native/<lib>`, then standard .NET native search paths, and exposes `FbmqBatchView` and `FbmqBatchColumns` directly over native pointers without copying row data.

## Licensing and Attestation

`src/license/license.cc` and `src/license/ed25519_verify.cc` implement offline `FBM1.<base64url-json>.<base64url-ed25519-sig>` verification against masked Ed25519 public keys from `src/license/pubkeys.generated.h`. `Context` resolves and verifies the license once; `Session::Create` and `Session::Read` run an O(1) expiry check (`CheckCachedLicense`). `fbmq_attest` runs a positive and negative Ed25519 self-test and returns a SHA-512 digest binding the product name, version, caller 32-byte nonce, and primary public key.

## Releases

Pushing a tag `vX.Y.Z` starts `.github/workflows/release.yml`; branch pushes and pull requests start nothing.

1. `version` fails unless the tag equals the version in `CMakeLists.txt`.
2. `ci` (`.github/workflows/ci.yml`) installs the client libraries with `scripts/install-deps.sh` and runs the test suite with the `release`, `asan`, and `tsan` presets on Linux x64 and with `release` on Linux arm64. The PostgreSQL tests start their own server. It then builds the package `fbmq-X.Y.Z-<platform>.tar.gz` for `linux-x64` and `linux-arm64`, each on its own runner, with PCRE2 linked in statically and LTO off so the static library holds plain object code. The package carries `libduckdb.so` next to `libfbmq.so`, which finds it through an `$ORIGIN` run path, because no apt repository has DuckDB. The other client libraries (`libpq`, SQLite, MariaDB Connector/C, unixODBC) come from the machine that runs it. The job loads `libfbmq.so` from the package to prove no library or symbol is missing.
3. `publish` checks the package names, writes `fbmq-X.Y.Z-SHA256SUMS.txt`, and creates the GitHub release with every package.

`scripts/sign-manifest.mjs` writes `integrity.json` into each package: an Ed25519-signed `FBMINT1` token with the size and SHA-512 digest of every file. `scripts/verify-manifest.mjs` checks it before the package is archived.

The workflow reads three repository secrets: `FBMQ_LICENSE` (a license for the tests), `INTEGRITY_SIGNING_KEY`, and `INTEGRITY_KEY_ID`.
