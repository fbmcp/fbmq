// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

namespace Fbmq;

/// <summary>An fbmq context: its license. Sessions are made from it.</summary>
public sealed unsafe class FbmqContext : IDisposable
{
    internal FbmqContextHandle Handle { get; }

    public FbmqContext(string? licensePath = null, string? licenseText = null)
    {
        using var arena = new Utf8Arena();
        FbmqContextOptionsNative native;
        FbmqNative.fbmq_context_options_init(&native);
        native.LicensePath = arena.Str(licensePath);
        native.LicenseText = arena.Str(licenseText);
        nint ctx = FbmqNative.fbmq_context_create_with(&native);
        if (ctx == 0)
        {
            throw new FbmqException(FbmqStatus.OutOfMemory, "fbmq_context_create_with failed");
        }
        Handle = HandleExtensions.Wrap<FbmqContextHandle>(ctx);
    }

    /// <summary>The version of the loaded fbmq library.</summary>
    public static string Version => FbmqNative.Version();

    /// <summary>License status details for this context.</summary>
    public FbmqLicenseInfo GetLicenseInfo()
    {
        bool added = false;
        try
        {
            Handle.DangerousAddRef(ref added);
            FbmqLicenseInfoNative native = default;
            native.Size = (uint)sizeof(FbmqLicenseInfoNative);
            int status = FbmqNative.fbmq_context_license_info(Handle.DangerousGetHandle(), &native);
            if (status != 0)
            {
                throw new FbmqException((FbmqStatus)status, "fbmq_context_license_info failed");
            }
            return ToManaged(&native);
        }
        finally
        {
            if (added) Handle.DangerousRelease();
        }
    }

    /// <summary>Verifies an fbmq FBM1 license token offline using fbmq's built-in keys.</summary>
    public static FbmqLicenseInfo VerifyLicense(string? token)
    {
        using var arena = new Utf8Arena();
        FbmqLicenseInfoNative native = default;
        native.Size = (uint)sizeof(FbmqLicenseInfoNative);
        int status = FbmqNative.fbmq_verify_license(arena.Str(token), &native);
        if (status != 0)
        {
            throw new FbmqException((FbmqStatus)status, "fbmq_verify_license failed");
        }
        return ToManaged(&native);
    }

    private static FbmqLicenseInfo ToManaged(FbmqLicenseInfoNative* n) => new(
        (FbmqLicenseState)n->State,
        n->Usable != 0,
        n->InGrace != 0,
        n->ExpiringSoon != 0,
        n->Status,
        n->MaxMajor,
        n->ExpiresAt,
        n->GraceEndsAt,
        Utf8Arena.Read(n->Customer),
        Utf8Arena.Read(n->LicenseId));

    public void Dispose() => Handle.Dispose();
}
