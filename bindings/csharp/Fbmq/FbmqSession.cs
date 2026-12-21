// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;

namespace Fbmq;

/// <summary>A database source and a compiled filter. Build it once and read it any number of times.</summary>
public sealed unsafe class FbmqSession : IDisposable
{
    internal FbmqSessionHandle Handle { get; }

    // Kept so the context outlives the session.
    private readonly FbmqContext _context;

    /// <param name="filter">Rows that pass are kept. Null keeps every row.</param>
    /// <param name="tags">Match tags: more filters tested next to the filter (at most 63).</param>
    /// <param name="probes">Explain sessions: every row is kept and says which probes it passed.</param>
    public FbmqSession(
        FbmqContext context, FbmqSource source, FbmqFilter? filter = null, IReadOnlyList<FbmqFilter>? tags = null,
        IReadOnlyList<FbmqFilter>? probes = null, FbmqRawText raw = FbmqRawText.Json)
    {
        ArgumentNullException.ThrowIfNull(context);
        ArgumentNullException.ThrowIfNull(source);
        _context = context;
        using var arena = new Utf8Arena();
        FbmqSourceNative s;
        FbmqNative.fbmq_source_init(&s);
        s.Driver = arena.Str(source.Driver);
        s.Connection = arena.Str(source.Connection);
        s.Table = arena.Str(source.Table);
        s.Columns = arena.StrArray(source.Columns, out s.ColumnCount);
        s.Query = arena.Str(source.Query);
        s.TimeColumn = arena.Str(source.TimeColumn);
        s.TimeUnit = (int)source.TimeUnit;
        s.TimeOffsetMinutes = source.TimeOffsetMinutes;
        s.CursorColumn = arena.Str(source.CursorColumn);
        nint* tagPtrs = Filters(arena, tags, out nuint tagCount);
        nint* probePtrs = Filters(arena, probes, out nuint probeCount);
        int status = FbmqNative.fbmq_session_create(
            context.Handle.DangerousGetHandle(), &s, filter is null ? 0 : FbmqFilter.Raw(filter),
            tagPtrs, tagCount, probePtrs, probeCount, (int)raw, out nint session);
        if (status != 0)
        {
            throw new FbmqException((FbmqStatus)status, "fbmq_session_create failed");
        }
        Handle = HandleExtensions.Wrap<FbmqSessionHandle>(session);
        GC.KeepAlive(context);
        GC.KeepAlive(filter);
        GC.KeepAlive(tags);
        GC.KeepAlive(probes);
    }

    /// <summary>True when the loaded fbmq has the driver ("duckdb", "mysql", "postgres", "sqlite", "sqlserver").</summary>
    public static bool HasDriver(string name)
    {
        using var arena = new Utf8Arena();
        return FbmqNative.fbmq_has_driver(arena.Str(name)) != 0;
    }

    /// <summary>The SQL a read would send.</summary>
    public string Sql(string? after = null, ulong maxRows = 0)
    {
        using var arena = new Utf8Arena();
        FbmqReadRequestNative r = Request(arena, after, maxRows, 0);
        nuint size = FbmqNative.fbmq_session_sql(Raw, &r, null, 0);
        byte* buf = (byte*)arena.Alloc(size + 1);
        FbmqNative.fbmq_session_sql(Raw, &r, buf, size + 1);
        return Utf8Arena.Read(buf, size);
    }

    /// <summary>Reads and keeps the batches in the results.</summary>
    /// <param name="after">A cursor token from an earlier read: only rows after it.</param>
    public FbmqResults Read(string? after = null, ulong maxRows = 0, uint inputIndex = 0)
    {
        using var arena = new Utf8Arena();
        FbmqReadRequestNative r = Request(arena, after, maxRows, inputIndex);
        return new FbmqResults(Wrap(FbmqNative.fbmq_session_read(Raw, &r)), this);
    }

    /// <summary>
    /// Reads and hands each batch to <paramref name="onBatch"/>, which returns false to stop. The view is valid during
    /// the call only. The results hold the counters and the cursor only. An exception thrown by
    /// <paramref name="onBatch"/> stops the read and is thrown again here.
    /// </summary>
    public FbmqResults ReadEach(Func<FbmqBatchView, bool> onBatch, string? after = null, ulong maxRows = 0, uint inputIndex = 0)
    {
        ArgumentNullException.ThrowIfNull(onBatch);
        using var arena = new Utf8Arena();
        FbmqReadRequestNative r = Request(arena, after, maxRows, inputIndex);
        var state = new FbmqBatchCallback.State(onBatch);
        GCHandle handle = GCHandle.Alloc(state);
        nint results;
        try
        {
            results = FbmqNative.fbmq_session_read_each(Raw, &r, FbmqBatchCallback.Pointer, GCHandle.ToIntPtr(handle));
        }
        finally
        {
            handle.Free();
        }
        var wrapped = new FbmqResults(Wrap(results), this);
        if (state.Failure is { } failure)
        {
            wrapped.Dispose();
            throw new FbmqException("A batch callback failed", failure);
        }
        return wrapped;
    }

    private static FbmqReadRequestNative Request(Utf8Arena arena, string? after, ulong maxRows, uint inputIndex)
    {
        FbmqReadRequestNative r;
        FbmqNative.fbmq_read_request_init(&r);
        if (after is not null)
        {
            r.After = arena.Str(after);
            r.AfterSize = (nuint)System.Text.Encoding.UTF8.GetByteCount(after);
            r.HasAfter = 1;
        }
        r.MaxRows = maxRows;
        r.InputIndex = inputIndex;
        return r;
    }

    private static FbmqResultsHandle Wrap(nint raw) =>
        raw == 0 ? throw new FbmqException(FbmqStatus.OutOfMemory, "fbmq read failed") : HandleExtensions.Wrap<FbmqResultsHandle>(raw);

    private static nint* Filters(Utf8Arena arena, IReadOnlyList<FbmqFilter>? filters, out nuint count)
    {
        count = (nuint)(filters?.Count ?? 0);
        if (filters is null || filters.Count == 0)
        {
            return null;
        }
        var array = (nint*)arena.Alloc((nuint)(filters.Count * sizeof(nint)));
        for (int i = 0; i < filters.Count; i++)
        {
            array[i] = FbmqFilter.Raw(filters[i]);
        }
        return array;
    }

    internal nint Raw
    {
        get
        {
            ObjectDisposedException.ThrowIf(Handle.IsClosed, this);
            return Handle.DangerousGetHandle();
        }
    }

    public void Dispose()
    {
        Handle.Dispose();
        GC.KeepAlive(_context);
    }
}
