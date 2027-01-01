# AGENTS.md

Mandatory rules for agents working on `fbmq`.

## Documentation Rules

1. **Code is the sole source of truth.** Verify every claim against source files, headers, build scripts, or test files before writing. Never rely on comments alone when code disagrees, and never guess behavior.
2. **Document only implemented behavior.** Never write unimplemented ideas, roadmaps, or placeholders. Do not use `TODO`, `TBD`, `FIXME`, "planned", "future", "coming soon", or "left for later".
3. **Required documentation structure:**
   - `README.md`: Flat, starter-friendly overview of what `fbmq` does, prerequisites, build/test commands, and a direct link to `[index.md](./index.md)`. Keep detailed technical material in `docs/`.
   - `index.md`: Complete map of every document in the repository (`README.md`, `AGENTS.md`, `docs/architecture.md`, `docs/system-architecture.md`, and every `docs/features/*.md`) with relative links and a one-sentence description for each. Update `index.md` whenever a document is added, renamed, or removed.
   - `docs/architecture.md`: Internal architecture of `fbmq`.
   - `docs/system-architecture.md`: Role and integration of `fbmq` within `fbmcp-suite`.
   - `docs/features/<feature>.md`: One focused document per implemented feature.
4. **Writing style:** Technical, simple, understandable, and grounded. Avoid rhetorical padding (such as "not only ... but also ..."), vague superlatives, and marketing language (such as "seamlessly", "leverages", "empowers").
5. **No documents in code comments.** Never name, link to, or cite a documentation file (`*.md`) in a code comment, docstring, or configuration-file comment. Write the reason in the comment itself. When you edit a comment that names one, remove the reference. Files the program reads or packages at run time are not documentation files.

## Repository Layout

```text
CMakeLists.txt               # Top-level CMake (v4.1.0, C++20, C11, static + shared targets)
CMakePresets.json            # Configure, build, and test presets (release, relwithdebinfo, debug, asan, tsan)
cmake/
  FbmqFlags.cmake            # Compiler warnings, -fno-exceptions, -fno-rtti, sanitizers, LTO, strip flags
  FbmqHardening.cmake        # Stack protector, stack clash protection, FORTIFY_SOURCE=2, RELRO
  Pcre2.cmake                # Optional PCRE2 discovery and static symbol hiding
include/fbmq/
  export.h                   # FBMQ_API symbol visibility macro
  fbmq.h                     # Public C++ API (Context, Session, SourceSpec, ReadRequest, Results, LicenseInfo)
  filter.h                   # Public C++ Filter and FieldRef builders
  record.h                   # Columnar RecordBatch, Span, AttrSpan, TimeFlags, RecordFlags
  status.h                   # StatusCode, Status, Result<T>
  fbmq_c.h                   # Public C11 ABI
  types_c.h                  # C ABI enums and fbmq_str
src/
  capi/fbmq_c.cc             # C API implementation and ABI static_asserts
  core/
    conn_string.h/.cc        # Key-value and ODBC connection string parsers and key allow-listing
    names.cc                 # StatusCodeName()
    number.h                 # Locale-independent ParseReal() and fast ParseDecimal()
    time.h/.cc               # ISO 8601 and numeric epoch timestamp parsing
  drivers/
    driver.h                 # Internal Driver, Connection, Rows, Dialect, Param contracts
    sqlite.cc                # SQLite 3 driver
    postgres.cc              # PostgreSQL driver (libpq >= 17)
    sqlserver.cc             # SQL Server driver (ODBC / FreeTDS)
    mysql.cc                 # MySQL/MariaDB driver (MariaDB Connector/C)
    duckdb.cc                # DuckDB driver (DuckDB C API)
  engine/
    filter.cc                # Filter tree constructors and operators
    filter_compile.h/.cc     # NNF lowering, cost sorting, CompiledFilter evaluator
    regex.h/.cc              # PCRE2 JIT wrapper (or kUnsupported stub)
    session.cc               # Context, Session, BatchWriter, read loop, cursor token codec
    sql.h/.cc                # Dialect quoting, TrimQuery, BuildReadSql
  license/
    ed25519_verify.h/.cc     # Ed25519 and SHA-512 verification
    license.h/.cc            # FBM1 token parser, discovery, caching, Attest()
    pubkeys.generated.h      # Compiled-in production Ed25519 public keys
bindings/csharp/Fbmq/        # NativeAOT-compatible .NET 8 C# P/Invoke wrapper (Fbmq.csproj)
bench/
  CMakeLists.txt             # fbmq_bench target
  bench_main.cc              # Throughput benchmark against native client libraries
tests/
  CMakeLists.txt             # GoogleTest v1.17.0 via FetchContent; fbmq_tests, fbmq_driver_tests, fbmq_pg_tests
  postgres_server.cmake      # CTest fixture managing a local PostgreSQL instance
  *.cc / capi_smoke.c        # Unit, safety, driver, C API, and license tests
testdata/license/            # License test vectors and expired sample license
scripts/
  install-deps.sh            # Installs the client libraries on Ubuntu 24.04
  sign-manifest.mjs          # Signs a release package's file list
  verify-manifest.mjs        # Checks a signed release package
.github/workflows/           # Release pipeline (release.yml) and its builds, tests, and packages (ci.yml)
```

## Engineering Constraints

- **No exceptions and no RTTI in library code:** `fbmq_objects` compiles with `-fno-exceptions -fno-rtti`. All recoverable failures return `Status` or `Result<T>`.
- **Symbol visibility:** Default visibility is hidden (`CXX_VISIBILITY_PRESET hidden`). Public entry points must be marked `FBMQ_API`.
- **C ABI compatibility:** `src/capi/fbmq_c.cc` enforces layout and enum parity with `static_assert`s. Any change to `Span`, `AttrSpan`, `StatusCode`, `LicenseState`, `RawText`, `TimeUnit`, or `Action` must stay aligned across `include/fbmq/*.h`, `src/capi/fbmq_c.cc`, and `bindings/csharp/Fbmq/`.
- **Safety invariants:** Every driver must quote identifiers via `Dialect`, parameterize cursor values, validate connection-string keys against an explicit allow-list (or strip forbidden keys in `libpq`), and enforce read-only execution wherever the database engine supports it.

## Format and Lint

- Run `scripts/lint.sh --fix` after every change; `scripts/lint.sh` must pass. The release pipeline runs it as the `lint` job, and `.githooks/pre-commit` runs it before a commit in clones where `git config core.hooksPath .githooks` is set.
- `scripts/lint.sh` uses fixed tool versions. It skips vendored and generated files.
- Run `scripts/scan.sh` before a release and after changing packages; it needs Docker and `uv`. It looks for secrets, packages with known weaknesses, and dangerous code. `.github/workflows/security.yml` runs it on pull requests, on `main`, every week and in the release pipeline. An exception (`.gitleaks.toml`, or a `nosemgrep` comment on the line) says why.

## Build and Test Commands

```bash
# Configure and build (presets: release, relwithdebinfo, debug, asan, tsan)
cmake --preset release
cmake --build --preset release

# Run unit and driver tests (requires FBMQ_LICENSE set at configure time for licensed tests)
export FBMQ_LICENSE="FBM1...."
cmake --preset debug
cmake --build --preset debug
ctest --preset debug

# Run sanitizers
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
cmake --preset tsan && cmake --build --preset tsan && ctest --preset tsan

# Optional external server environment variables for driver tests:
#   FBMQ_TEST_POSTGRES   (libpq connection string; otherwise local initdb/pg_ctl is used)
#   FBMQ_TEST_MYSQL      (fbmq mysql connection string)
#   FBMQ_TEST_MARIADB    (fbmq mysql connection string)
#   FBMQ_TEST_SQLSERVER  (fbmq sqlserver connection string)

# Build C# binding
dotnet build bindings/csharp/Fbmq/Fbmq.csproj -c Release
```
