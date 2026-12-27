# fbmq Documentation Index

## Core Documents

- [README.md](./README.md) — Starter overview of `fbmq`, supported drivers, prerequisites, and build/test commands.
- [AGENTS.md](./AGENTS.md) — Mandatory rules for documenting and modifying `fbmq`, repository layout, and exact build/test commands.
- [docs/architecture.md](./docs/architecture.md) — Internal architecture of `fbmq`, covering build targets, driver abstraction, SQL generation, columnar batches, filter compilation, safety controls, C/C# bindings, licensing, and releases.
- [docs/system-architecture.md](./docs/system-architecture.md) — How `fbmq` integrates into `fbmcp-suite`, including dynamic loading by `fbmcp-w`, container runtime dependencies, `fbmcp-l` licensing, and the end-to-end ingestion flow.

## Feature Documentation

- [docs/features/sqlite.md](./docs/features/sqlite.md) — SQLite driver behavior, read-only database flags, type mapping, and cursor binding.
- [docs/features/postgres.md](./docs/features/postgres.md) — PostgreSQL driver over `libpq` >= 17, chunked async prefetching, session settings, and connection string restrictions.
- [docs/features/sqlserver.md](./docs/features/sqlserver.md) — SQL Server driver over ODBC, UTF-16 conversion, ODBC key allow-list, and read-only login requirements.
- [docs/features/mysql.md](./docs/features/mysql.md) — MySQL and MariaDB driver over MariaDB Connector/C, server-side prepared statements, TLS modes, and type handling.
- [docs/features/duckdb.md](./docs/features/duckdb.md) — DuckDB driver over the DuckDB C API, locked read-only configuration, streaming data chunks, and supported column types.
- [docs/features/record-model.md](./docs/features/record-model.md) — Structure-of-arrays `RecordBatch` layout, span encoding, JSON raw text serialization, and tag/probe bitmasks.
- [docs/features/filtering.md](./docs/features/filtering.md) — Filter tree construction, negation normal form compilation, cost-based ordering, ASCII case folding, PCRE2 JIT regex matching, match tags, and explain probes.
- [docs/features/cursors-and-time.md](./docs/features/cursors-and-time.md) — Incremental cursor tokens (`i:`, `r:`, `t:`), SQL ordering and parameterization, and timestamp parsing across numeric and ISO 8601 inputs.
- [docs/features/safety.md](./docs/features/safety.md) — Identifier quoting, SQL wrapping, single-statement and read-only enforcement, connection-string allow-lists, and compiler hardening flags.
- [docs/features/c-api-and-bindings.md](./docs/features/c-api-and-bindings.md) — C11 ABI (`fbmq_c.h`), zero-copy batch views, callback streaming, and the NativeAOT-compatible C# binding (`Fbmq`).
- [docs/features/licensing.md](./docs/features/licensing.md) — Offline Ed25519 `FBM1` license verification, discovery order, grace/expiry states, and `fbmq_attest` runtime attestation.
- [docs/features/benchmarks.md](./docs/features/benchmarks.md) — The `fbmq_bench` harness comparing `fbmq` throughput against plain native database client reads.
