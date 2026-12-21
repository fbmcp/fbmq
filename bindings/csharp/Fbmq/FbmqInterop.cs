// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Mirror of fbmq's C API (include/fbmq/fbmq_c.h, include/fbmq/types_c.h).
// Field order and types match the C structs exactly. C enums are int.
using System.Runtime.InteropServices;

namespace Fbmq;

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqStrNative
{
    public byte* Data;
    public nuint Size;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqContextOptionsNative
{
    public byte* LicensePath;
    public byte* LicenseText;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqLicenseInfoNative
{
    public uint Size;
    public int State;
    public int Usable;
    public int InGrace;
    public int ExpiringSoon;
    public int Status;
    public int MaxMajor;
    public long ExpiresAt;
    public long GraceEndsAt;
    public fixed byte Customer[128];
    public fixed byte LicenseId[64];
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmqSpanNative
{
    public uint Offset;
    public uint Length;
}

[StructLayout(LayoutKind.Sequential)]
internal struct FbmqAttrSpanNative
{
    public FbmqSpanNative Key;
    public FbmqSpanNative Value;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqBatchViewNative
{
    public nuint Count;
    public uint InputIndex;
    public long* TimestampsNs;
    public ushort* TimeFlags;
    public byte* RecordFlags;
    public FbmqSpanNative* Raw;
    public ulong* ByteOffsets;
    public ulong* LineNumbers;
    public uint* AttrBegin;
    public uint* AttrCount;
    public FbmqAttrSpanNative* Attributes;
    public nuint AttributeTotal;
    public byte* Base;
    public byte* Heap;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqSourceNative
{
    public byte* Driver;
    public byte* Connection;
    public byte* Table;
    public byte** Columns;
    public nuint ColumnCount;
    public byte* Query;
    public byte* TimeColumn;
    public int TimeUnit;
    public int TimeOffsetMinutes;
    public byte* CursorColumn;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct FbmqReadRequestNative
{
    public byte* After;
    public nuint AfterSize;
    public int HasAfter;
    public ulong MaxRows;
    public uint InputIndex;
}

internal static unsafe partial class FbmqNative
{
    private const string Lib = FbmqLibrary.Name;

    static FbmqNative() => FbmqLibrary.Register();

    [LibraryImport(Lib)] internal static partial byte* fbmq_version();
    [LibraryImport(Lib)] internal static partial byte* fbmq_status_name(int status);

    [LibraryImport(Lib)] internal static partial void fbmq_context_options_init(FbmqContextOptionsNative* options);
    [LibraryImport(Lib)] internal static partial nint fbmq_context_create_with(FbmqContextOptionsNative* options);
    [LibraryImport(Lib)] internal static partial int fbmq_context_license_info(nint ctx, FbmqLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial int fbmq_verify_license(byte* token, FbmqLicenseInfoNative* info);
    [LibraryImport(Lib)] internal static partial void fbmq_context_destroy(nint ctx);

    [LibraryImport(Lib)] internal static partial nint fbmq_filter_all();
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_none();
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_time_range(long fromNs, long toNs);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_text(int textOp, byte* value, nuint valueSize, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_attribute(byte* key, int textOp, byte* value, nuint valueSize, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_regex(byte* key, byte* pattern, int caseInsensitive);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_and(nint a, nint b);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_or(nint a, nint b);
    [LibraryImport(Lib)] internal static partial nint fbmq_filter_not(nint a);
    [LibraryImport(Lib)] internal static partial void fbmq_filter_destroy(nint f);

    [LibraryImport(Lib)] internal static partial void fbmq_session_destroy(nint s);

    [LibraryImport(Lib)] internal static partial int fbmq_results_status(nint r);
    [LibraryImport(Lib)] internal static partial FbmqStrNative fbmq_results_error(nint r);
    [LibraryImport(Lib)] internal static partial int fbmq_results_cursor(nint r, FbmqStrNative* token);
    [LibraryImport(Lib)] internal static partial nuint fbmq_results_batch_count(nint r);
    [LibraryImport(Lib)] internal static partial int fbmq_results_batch(nint r, nuint batchIndex, FbmqBatchViewNative* outView);
    [LibraryImport(Lib)] internal static partial ulong* fbmq_results_batch_tags(nint r, nuint batchIndex);
    [LibraryImport(Lib)] internal static partial ulong* fbmq_results_batch_probes(nint r, nuint batchIndex, out nuint words);
    [LibraryImport(Lib)] internal static partial void fbmq_results_destroy(nint r);

    internal static string Version() => Utf8Arena.Read(fbmq_version());

    internal static string StatusName(int status) => Utf8Arena.Read(fbmq_status_name(status));

    [LibraryImport(Lib)] internal static partial int fbmq_has_driver(byte* name);
    [LibraryImport(Lib)] internal static partial void fbmq_source_init(FbmqSourceNative* source);
    [LibraryImport(Lib)] internal static partial void fbmq_read_request_init(FbmqReadRequestNative* request);
    [LibraryImport(Lib)]
    internal static partial int fbmq_session_create(
        nint ctx, FbmqSourceNative* source, nint filter, nint* tags, nuint tagCount,
        nint* probes, nuint probeCount, int raw, out nint session);
    [LibraryImport(Lib)] internal static partial nuint fbmq_session_sql(nint s, FbmqReadRequestNative* request, byte* buf, nuint cap);
    [LibraryImport(Lib)] internal static partial nint fbmq_session_read(nint s, FbmqReadRequestNative* request);
    [LibraryImport(Lib)]
    internal static partial nint fbmq_session_read_each(
        nint s, FbmqReadRequestNative* request,
        delegate* unmanaged[Cdecl]<nint, FbmqBatchViewNative*, ulong*, ulong*, nuint, int> fn, nint user);

    [LibraryImport(Lib)] internal static partial ulong fbmq_results_rows_seen(nint r);
    [LibraryImport(Lib)] internal static partial ulong fbmq_results_rows_matched(nint r);
    [LibraryImport(Lib)] internal static partial ulong fbmq_results_rows_tagged(nint r);
    [LibraryImport(Lib)] internal static partial ulong fbmq_results_bad_times(nint r);
}
