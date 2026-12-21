// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fbmq;

/// <summary>Hands each batch of a streaming read to a managed callback.</summary>
internal static unsafe class FbmqBatchCallback
{
    internal sealed class State(Func<FbmqBatchView, bool> onBatch)
    {
        public Func<FbmqBatchView, bool> OnBatch { get; } = onBatch;
        public Exception? Failure { get; set; }
    }

    internal static delegate* unmanaged[Cdecl]<nint, FbmqBatchViewNative*, ulong*, ulong*, nuint, int> Pointer =>
        &OnBatch;

    // An exception may not cross into native code: it is kept and the read stopped, then thrown by the caller.
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnBatch(nint user, FbmqBatchViewNative* view, ulong* tags, ulong* probes, nuint probeWords)
    {
        var state = (State)GCHandle.FromIntPtr(user).Target!;
        try
        {
            return state.OnBatch(new FbmqBatchView(*view, tags, probes, (int)probeWords)) ? 0 : 3;
        }
        catch (Exception ex)
        {
            state.Failure = ex;
            return 3;
        }
    }
}
