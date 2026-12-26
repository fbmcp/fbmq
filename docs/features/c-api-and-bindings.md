# C API and C# Bindings

`fbmq` exposes a C11 ABI in `include/fbmq/fbmq_c.h` / `include/fbmq/types_c.h` (implemented in `src/capi/fbmq_c.cc`) and a .NET 8 NativeAOT-compatible C# wrapper in `bindings/csharp/Fbmq/`.

## C11 API (`fbmq_c.h`)

Opaque handle types:
- `fbmq_context`: Created via `fbmq_context_create_with(const fbmq_context_options*)` (initialized with `fbmq_context_options_init`), inspected via `fbmq_context_license_info`, destroyed via `fbmq_context_destroy`.
- `fbmq_filter`: Constructed via `fbmq_filter_all`, `fbmq_filter_none`, `fbmq_filter_time_range`, `fbmq_filter_text`, `fbmq_filter_attribute`, `fbmq_filter_regex`, and combined with `fbmq_filter_and`, `fbmq_filter_or`, `fbmq_filter_not`; destroyed via `fbmq_filter_destroy`.
- `fbmq_session`: Created via `fbmq_session_create(ctx, &source, filter, tags, tag_count, probes, probe_count, raw, &out)`, SQL inspected via `fbmq_session_sql`, executed via `fbmq_session_read` or `fbmq_session_read_each`, destroyed via `fbmq_session_destroy`.
- `fbmq_results`: Returned by `fbmq_session_read` and `fbmq_session_read_each`. Exposes `fbmq_results_status`, `fbmq_results_error`, `fbmq_results_rows_seen`, `fbmq_results_rows_matched`, `fbmq_results_rows_tagged`, `fbmq_results_bad_times`, `fbmq_results_cursor`, `fbmq_results_batch_count`, `fbmq_results_batch`, `fbmq_results_batch_tags`, `fbmq_results_batch_probes`, and `fbmq_results_destroy`.

Utility functions:
- `fbmq_version()` -> `"4.0.0"`
- `fbmq_status_name(fbmq_status)` -> stable status name string
- `fbmq_has_driver(const char* name)` -> `1` if compiled in, `0` otherwise
- `fbmq_verify_license(const char* token, fbmq_license_info* out)` -> standalone offline license check
- `fbmq_attest(const uint8_t nonce[32], uint8_t out_mac[64])` -> runtime integrity attestation

Zero-copy batch view (`fbmq_batch_view`):
- Mirrors `RecordBatch` columns directly (`timestamps_ns`, `time_flags`, `record_flags`, `raw`, `byte_offsets`, `line_numbers`, `attr_begin`, `attr_count`, `attributes`, `base`, `heap`).
- `src/capi/fbmq_c.cc` verifies binary layout and enum equality with `static_assert`s against C++ types (`fbmq::Span`, `fbmq::AttrSpan`, `StatusCode`, `LicenseState`, `RawText`, `TimeUnit`, `Action`).
- In callback mode (`fbmq_session_read_each`), the `fbmq_batch_fn` callback receives `const fbmq_batch_view*`, `const uint64_t* tags`, `const uint64_t* probes`, and `size_t probe_words`, valid for the duration of the callback, and returns `FBMQ_CONTINUE` (`0`) or `FBMQ_STOP_ALL` (`3`).
- `fbmq_license_info` uses a `size` field populated by the caller for forward-compatible struct copying.

## C# Binding (`bindings/csharp/Fbmq/Fbmq.csproj`)

- Targets `net8.0`, `<AllowUnsafeBlocks>true</AllowUnsafeBlocks>`, `<IsAotCompatible>true</IsAotCompatible>`, version `4.0.0`.
- Grants `InternalsVisibleTo("Fbmcp.Native.Tests")` for ABI layout verification tests.
- **Native library resolution (`FbmqLibrary`):** Registers a `DllImportResolver` that checks:
  1. `FBMQ_LIBRARY` environment variable (fails immediately if set and unloadable).
  2. `<AppContext.BaseDirectory>/runtimes/<rid>/native/<FileName>` (`fbmq.dll`, `libfbmq.dylib`, or `libfbmq.so`).
  3. Default .NET native library search paths.
- **Managed types:**
  - `FbmqContext`: Wraps `fbmq_context`, exposes `Version`, `GetLicenseInfo()`, and static `VerifyLicense(token)`.
  - `FbmqSource`, `FbmqFilter`, `FbmqSession`: Safe `IDisposable` wrappers (`SafeHandle`-backed) using `Utf8Arena` for temporary native string marshaling. `FbmqSession` keeps a reference to `FbmqContext` so the context outlives the session.
  - `FbmqSession.Read(...)` and `FbmqSession.ReadEach(Func<FbmqBatchView, bool>, ...)`: In `ReadEach`, an unmanaged callback (`FbmqBatchCallback`) bridges native calls to the managed delegate, catching managed exceptions, stopping the read, and rethrowing wrapped in `FbmqException`.
  - `FbmqBatchView` and `FbmqBatchColumns`: Zero-copy `readonly unsafe struct` views returning `ReadOnlySpan<byte>` slices directly into native `heap_` memory.
  - `FbmqResults`: Exposes status, error message, row counters, `Cursor`, and indexed `FbmqBatchView` access.
