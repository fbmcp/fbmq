// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmq;

/// <summary>An fbmq call failed. <see cref="Status"/> is the fbmq status code.</summary>
public sealed class FbmqException : Exception
{
    public FbmqException(FbmqStatus status, string message)
        : base($"{message}: {FbmqNative.StatusName((int)status)}")
    {
        Status = status;
    }

    public FbmqException()
    {
    }

    public FbmqException(string message) : base(message)
    {
    }

    public FbmqException(string message, Exception innerException) : base(message, innerException)
    {
    }

    public FbmqStatus Status { get; }
}
