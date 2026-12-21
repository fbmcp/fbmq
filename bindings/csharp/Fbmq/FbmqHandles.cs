// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;

namespace Fbmq;

internal sealed class FbmqContextHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmqNative.fbmq_context_destroy(handle);
        return true;
    }
}

internal sealed class FbmqFilterHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmqNative.fbmq_filter_destroy(handle);
        return true;
    }
}

internal sealed class FbmqSessionHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmqNative.fbmq_session_destroy(handle);
        return true;
    }
}

internal sealed class FbmqResultsHandle() : SafeHandle(0, ownsHandle: true)
{
    public override bool IsInvalid => handle == 0;

    protected override bool ReleaseHandle()
    {
        FbmqNative.fbmq_results_destroy(handle);
        return true;
    }
}

internal static class HandleExtensions
{
    /// <summary>Wraps a raw pointer in a new SafeHandle of type T.</summary>
    public static T Wrap<T>(nint raw) where T : SafeHandle, new()
    {
        var h = new T();
        Marshal.InitHandle(h, raw);
        return h;
    }
}
