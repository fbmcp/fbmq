// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Text;

namespace Fbmq;

/// <summary>
/// A record filter. Combinators copy their arguments, so each filter can be disposed
/// on its own. A session copies its filter too.
/// </summary>
public sealed unsafe class FbmqFilter : IDisposable
{
    internal FbmqFilterHandle Handle { get; }

    private FbmqFilter(nint raw, string what)
    {
        if (raw == 0)
        {
            throw new FbmqException(FbmqStatus.InvalidArgument, $"Cannot build the {what} filter");
        }
        Handle = HandleExtensions.Wrap<FbmqFilterHandle>(raw);
    }

    /// <summary>Keeps every record.</summary>
    public static FbmqFilter All() => new(FbmqNative.fbmq_filter_all(), "all");

    /// <summary>Keeps no record.</summary>
    public static FbmqFilter None() => new(FbmqNative.fbmq_filter_none(), "none");

    /// <summary>Records with a timestamp in [fromNs, toNs).</summary>
    public static FbmqFilter TimeRange(long fromNs, long toNs) =>
        new(FbmqNative.fbmq_filter_time_range(fromNs, toNs), "time range");

    /// <summary>A text test on the raw record.</summary>
    public static FbmqFilter Text(FbmqTextOp op, string value, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(value);
        byte[] v = Encoding.UTF8.GetBytes(value);
        fixed (byte* p = v)
        {
            return new(FbmqNative.fbmq_filter_text((int)op, p, (nuint)v.Length, caseInsensitive ? 1 : 0), "text");
        }
    }

    /// <summary>A text test on the value of attribute <paramref name="key"/> ("" if it is missing).</summary>
    public static FbmqFilter Attribute(string key, FbmqTextOp op, string value, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(key);
        ArgumentNullException.ThrowIfNull(value);
        using var arena = new Utf8Arena();
        byte[] v = Encoding.UTF8.GetBytes(value);
        fixed (byte* p = v)
        {
            return new(
                FbmqNative.fbmq_filter_attribute(arena.Str(key), (int)op, p, (nuint)v.Length, caseInsensitive ? 1 : 0),
                "attribute");
        }
    }

    /// <summary>A regular expression on attribute <paramref name="key"/>, or on the raw record when key is null.</summary>
    public static FbmqFilter Regex(string? key, string pattern, bool caseInsensitive = false)
    {
        ArgumentNullException.ThrowIfNull(pattern);
        using var arena = new Utf8Arena();
        return new(FbmqNative.fbmq_filter_regex(arena.Str(key), arena.Str(pattern), caseInsensitive ? 1 : 0), "regex");
    }

    public static FbmqFilter And(FbmqFilter a, FbmqFilter b) =>
        new(FbmqNative.fbmq_filter_and(Raw(a), Raw(b)), "and");

    public static FbmqFilter Or(FbmqFilter a, FbmqFilter b) =>
        new(FbmqNative.fbmq_filter_or(Raw(a), Raw(b)), "or");

    public static FbmqFilter Not(FbmqFilter a) => new(FbmqNative.fbmq_filter_not(Raw(a)), "not");

    internal static nint Raw(FbmqFilter f)
    {
        ArgumentNullException.ThrowIfNull(f);
        ObjectDisposedException.ThrowIf(f.Handle.IsClosed, f);
        return f.Handle.DangerousGetHandle();
    }

    public void Dispose() => Handle.Dispose();
}
