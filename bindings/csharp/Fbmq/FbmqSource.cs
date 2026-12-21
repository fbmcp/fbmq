// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmq;

/// <summary>Where the rows come from. Every field of <c>fbmq_source</c>; see fbmq.h for each.</summary>
public sealed record FbmqSource
{
    /// <summary>The driver: see <see cref="FbmqSession.HasDriver"/>.</summary>
    public required string Driver { get; init; }

    /// <summary>How to reach the database (a file path or a connection string). May hold a password: a secret.</summary>
    public required string Connection { get; init; }

    /// <summary>A table name; exactly one of Table and Query.</summary>
    public string? Table { get; init; }

    /// <summary>With Table: the columns to read. Empty: every column.</summary>
    public IReadOnlyList<string> Columns { get; init; } = [];

    /// <summary>One read-only SELECT statement.</summary>
    public string? Query { get; init; }

    public string? TimeColumn { get; init; }
    public FbmqTimeUnit TimeUnit { get; init; }
    public int TimeOffsetMinutes { get; init; }

    /// <summary>A column that only grows. With it, the results have a cursor for the next read.</summary>
    public string? CursorColumn { get; init; }
}
