# System Architecture (`fbmcp-suite` Integration)

`fbmq` is one of the five Layer 1 native C++ engines in `fbmcp-suite` (alongside `fbme`, `fbmp`, `fbma`, and `fbmdr`). It provides the database-reading stage for the `fbmcp-w` ingestion and workflow execution agent.

## Position in `fbmcp-suite`

```text
External Databases (SQLite, PostgreSQL, SQL Server, MySQL/MariaDB, DuckDB)
   │
   ▼  (read-only SQL query, streaming rows)
libfbmq  (Layer 1 native engine, licensed via fbmq.lic)
   │
   ▼  (C ABI -> bindings/csharp/Fbmq -> Fbmcp.Native P/Invoke, zero-copy FbmqBatchColumns)
fbmcp-w  (Layer 2 .NET 10 NativeAOT agent: Fbmcp.Pipeline + fbmdr rule engine)
   │
   ▼  (HTTP(S) ingest segments, loopback in Docker Compose)
fbmcp-c  (Layer 3 control plane API -> PostgreSQL `fbmcpc`)
   │
   ▼
daph / fbmcp-query / fbmcp-assist  (Layer 4–5 portal, MCP servers, AI assistant)
```

## Dynamic Loading by `fbmcp-w`

`fbmcp-w` references `fbmq`'s C# binding directly as a project reference in `Fbmcp.Native.csproj`:

- Project reference: `$(FbmcpSrc)/fbmq/bindings/csharp/Fbmq/Fbmq.csproj`
- Native library resolution: `FbmqLibrary` loads `libfbmq.so` / `libfbmq.dylib` / `fbmq.dll` from `FBMQ_LIBRARY` (or the path configured in `native.fbmq` in `fbmcp-w`), falling back to `runtimes/<rid>/native/` next to the `fbmcp` executable.
- On-demand loading: `Fbmcp.Native.NativeLibraries.LoadSource` loads `fbmq` only when a workflow configures a `db` source (or when checking versions/licenses). Workflows that read only archives/files (`fbme`/`fbmp`) or HTTP APIs (`fbma`) do not require `fbmq` or its database client libraries to be loaded at runtime.

## Workflow Source Mapping and Pipeline Integration

Inside `fbmcp-w`:

- `Fbmcp.Config.Model.WorkflowConfig` defines `source.kind = "db"` for database sources, mapping driver name, connection string (with `${env:NAME}` secret substitution in remote mode), `table`/`columns` or `query`, `time_column`/`time_unit`/`time_offset_minutes`, and `cursor_column`.
- `Fbmcp.Config.Validation.DbConnInfo` parses `mysql` and `sqlserver` connection strings using the same syntax as `fbmq` so `fbmcp-w` host allow-list policies validate the exact target host before calling into `fbmq`.
- `Fbmcp.Config.Native.NativeMapping.Sources` translates workflow `parse.filter` predicates and rule steps into `FbmqFilter` trees and match tags.
- `Fbmcp.Pipeline.SourceRunner` executes `FbmqSession.ReadEach(...)` and adapts `FbmqBatchView.Columns` (`FbmqBatchColumns`) into `fbmcp-w`'s unified `RecordBatchView`, which shares the same columnar memory layout as batches produced by `fbmp` and `fbma`.
- `fbmcp-w` persists the opaque `FbmqResults.Cursor` token between runs for incremental ingestion, evaluates `fbmdr` rules over the batches, emits signed audit records, and pushes ingest segments to `fbmcp-c`.

## Container Build and Runtime Dependencies (`fbmcp-docker`)

In `fbmcp-docker/fbmcp-w/Dockerfile`:

1. **Build stage (`dotnet/sdk:10.0-noble`):**
   - Copies `fbme`, `fbmp`, `fbma`, `fbmq`, `fbmdr`, and `fbmcp-w` into `/src/`.
   - Runs `scripts/install-source-deps.sh` to install `libpq` 17 from `apt.postgresql.org`, DuckDB's C library, and the SQLite, MariaDB Connector/C, and unixODBC/FreeTDS development packages.
   - Runs `fbmcp-w/scripts/build-native.sh` to compile `libfbmq` alongside the other native libraries and places them under `runtimes/<rid>/native/`.
   - Publishes `fbmcp-w` as a NativeAOT binary (`/out/fbmcp`).
2. **Runtime stage (`dotnet/runtime-deps:10.0-noble`):**
   - Installs runtime client libraries required by `libfbmq`: `libpq5` (from `pgdg` for libpq 17 compatibility on Ubuntu 24.04), `libsqlite3-0`, `libmariadb3`, `libodbc2`, and `tdsodbc` (plus `libduckdb` bundled in `runtimes/`).
   - Verifies at image build time that `/opt/fbmcp/fbmcp version --config /opt/fbmcp/smoke.json` reports no `unavailable` native libraries.

## Licensing and Integrity (`fbmcp-l`)

- `fbmcp-l` (`Fbmcp.LicenseTool`) generates signed `fbmq.lic` tokens (product `"fbmq"`, Ed25519 `FBM1` format) and maintains the public keys embedded in `src/license/pubkeys.generated.h`.
- `fbmcp-w` resolves `fbmq.lic` via `license.fbmqPath`, `license.dir`, or `fbmq`'s standard search order (`FBMQ_LICENSE`, `FBMQ_LICENSE_FILE`, working directory, library directory, `/etc/fbm/fbmq.lic` on Unix or `%ProgramData%\fbm\fbmq.lic` on Windows).
- `Fbmcp.Native.csproj` includes `fbmq/src/license/pubkeys.generated.h` as an `AdditionalFiles` input to `Fbmcp.Config.Integrity.Generators` (`WorkerIntegritySourceGenerator`), allowing `fbmcp-w` to verify `libfbmq` at runtime using `fbmq_attest(nonce, out_mac)`.
- In `fbmcp-w` CLI commands, `fbmcp license status` and `fbmcp license verify --product fbmq` call into `FbmqContext` to inspect `fbmq.lic`.
