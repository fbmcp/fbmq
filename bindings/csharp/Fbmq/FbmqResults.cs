// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmq;

/// <summary>What a read did, its cursor, and (for <see cref="FbmqSession.Read"/>) its batches.</summary>
public sealed unsafe class FbmqResults : IDisposable
{
    private readonly FbmqResultsHandle _handle;
    private readonly FbmqSession _session;

    internal FbmqResults(FbmqResultsHandle handle, FbmqSession session)
    {
        _handle = handle;
        _session = session;
    }

    /// <summary>The overall status. Results are returned on errors too.</summary>
    public FbmqStatus Status => (FbmqStatus)FbmqNative.fbmq_results_status(Raw);

    /// <summary>The database's message for <see cref="FbmqStatus.SourceError"/>, else "".</summary>
    public string Error
    {
        get
        {
            FbmqStrNative e = FbmqNative.fbmq_results_error(Raw);
            return Utf8Arena.Read(e.Data, e.Size);
        }
    }

    public ulong RowsSeen => FbmqNative.fbmq_results_rows_seen(Raw);
    public ulong RowsMatched => FbmqNative.fbmq_results_rows_matched(Raw);
    public ulong RowsTagged => FbmqNative.fbmq_results_rows_tagged(Raw);
    public ulong BadTimes => FbmqNative.fbmq_results_bad_times(Raw);

    /// <summary>The token to read after next time, or null (no cursor column, no rows, or an error).</summary>
    public string? Cursor
    {
        get
        {
            FbmqStrNative token;
            return FbmqNative.fbmq_results_cursor(Raw, &token) != 0 ? Utf8Arena.Read(token.Data, token.Size) : null;
        }
    }

    public int BatchCount => checked((int)FbmqNative.fbmq_results_batch_count(Raw));

    /// <summary>Zero-copy view of batch <paramref name="batchIndex"/>. Valid until these results are disposed.</summary>
    public FbmqBatchView GetBatch(int batchIndex)
    {
        if ((uint)batchIndex >= (uint)BatchCount)
        {
            throw new ArgumentOutOfRangeException(nameof(batchIndex));
        }
        FbmqBatchViewNative native;
        int status = FbmqNative.fbmq_results_batch(Raw, (nuint)batchIndex, &native);
        if (status != 0)
        {
            throw new FbmqException((FbmqStatus)status, "fbmq_results_batch failed");
        }
        ulong* probes = FbmqNative.fbmq_results_batch_probes(Raw, (nuint)batchIndex, out nuint words);
        return new FbmqBatchView(native, FbmqNative.fbmq_results_batch_tags(Raw, (nuint)batchIndex), probes, (int)words);
    }

    internal nint Raw
    {
        get
        {
            ObjectDisposedException.ThrowIf(_handle.IsClosed, this);
            return _handle.DangerousGetHandle();
        }
    }

    public void Dispose()
    {
        _handle.Dispose();
        GC.KeepAlive(_session);
    }
}
