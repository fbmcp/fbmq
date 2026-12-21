// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Same values as the C enums in include/fbmq/types_c.h and fbmq_c.h.
namespace Fbmq;

public enum FbmqStatus
{
    Ok = 0,
    InvalidArgument,
    NotFound,
    OutOfMemory,
    Io,
    Truncated,
    Corrupt,
    ChecksumMismatch,
    Unsupported,
    LimitExceeded,
    Cancelled,
    Aborted,
    DecoderFailed,
    LicenseMissing,
    LicenseInvalid,
    LicenseExpired,
    /// <summary>The source failed; <c>Error</c> of the results says how.</summary>
    SourceError,
}

/// <summary>How a text filter compares. Same values as <c>text_op</c>.</summary>
public enum FbmqTextOp
{
    Contains = 0,
    Equals = 1,
    Prefix = 2,
    Exists = 3,
}

/// <summary>The raw text of each record. Same values as <c>fbmq_raw</c>.</summary>
public enum FbmqRawText
{
    /// <summary>The record as one JSON object.</summary>
    Json = 0,
    /// <summary>No raw text: values only, which is faster.</summary>
    None = 1,
}

/// <summary>The unit of a time stored as a number. Same values as <c>fbmq_time_unit</c>.</summary>
public enum FbmqTimeUnit
{
    Seconds = 0,
    Milliseconds,
    Microseconds,
    Nanoseconds,
}
