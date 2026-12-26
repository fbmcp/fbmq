# Offline Licensing and Runtime Attestation

Implemented in `src/license/license.h`, `src/license/license.cc`, `src/license/ed25519_verify.cc`, and `src/license/pubkeys.generated.h`.

## Token Format (`FBM1`)

`fbmq` verifies offline Ed25519-signed license tokens formatted as three dot-separated parts:

```text
FBM1.<base64url(payload_json)>.<base64url(ed25519_signature_64_bytes)>
```

The Ed25519 signature covers `FBM1.<base64url(payload_json)>` and is verified against the compiled-in production public keys in `src/license/pubkeys.generated.h` (stored XOR-masked at compile time via `BuildMaskedKeys`).

Required and supported JSON payload fields (`ParsedPayload`):
- `v`: Must be `1`.
- `kid`: Non-blank key identifier matching an embedded public key.
- `jti`: Non-blank license ID (checked against `kRevokedJtis`).
- `product`: Must equal `"fbmq"`.
- `customer`: Non-blank customer string.
- `iat`: Issued-at UTC epoch seconds (`> 0`).
- `nbf`: Not-before UTC epoch seconds (`>= 0`).
- `exp`: Expiration UTC epoch seconds (`0` for perpetual).
- `warn_days`: Warning window before `exp` (defaults to `30`, `>= 0`).
- `grace_days`: Grace window after `exp` (defaults to `14`, `>= 0`).
- `max_major`: Maximum supported major version (`>= 0`; must be `>= kVersionMajor`, currently `4`).

## License Discovery Order

When constructing `fbmq::Context(ContextOptions)`, `ResolveAndVerify` checks sources in strict order (reading at most `kMaxLicenseFileBytes = 16384` bytes from any file):

1. `ContextOptions::license_text` (raw token string)
2. `ContextOptions::license_path` (explicit file path; returns `kMissing` if unreadable)
3. `FBMQ_LICENSE` environment variable (raw token string)
4. `FBMQ_LICENSE_FILE` environment variable (file path; returns `kMissing` if unreadable)
5. Standard candidate paths (`DefaultCandidatePaths`):
   - `./fbmq.lic` (current working directory)
   - `<directory of libfbmq>/fbmq.lic` (via `dladdr` on Unix or `GetModuleFileNameW` on Windows)
   - `<directory of executable>/fbmq.lic` (macOS via `_NSGetExecutablePath`)
   - `/etc/fbm/fbmq.lic` (Unix) or `%ProgramData%\fbm\fbmq.lic` (Windows)

## License States and Runtime Enforcement

`VerifyToken` evaluates checks in order and maps to `LicenseState` and `StatusCode`:

| `LicenseState` | `usable` | `StatusCode` | Condition |
| --- | --- | --- | --- |
| `kValid` | `true` | `kOk` | Valid perpetual or before warning window |
| `kExpiringSoon` | `true` | `kOk` | `now >= exp - warn_days * 86400` and `now < exp` |
| `kGracePeriod` | `true` | `kOk` | `now >= exp` and `now < exp + grace_days * 86400` |
| `kMissing` | `false` | `kLicenseMissing` | No license found or blank token |
| `kExpired` | `false` | `kLicenseExpired` | `now >= grace_end` |
| `kInvalidFormat`, `kUnknownKey`, `kInvalidSignature`, `kRevoked`, `kWrongProduct`, `kUnsupportedVersion`, `kClockSkew`, `kNotYetValid` | `false` | `kLicenseInvalid` | Format, key, signature, revocation, product, version, clock-skew, or `nbf` failure |

Clock-skew detection rejects tokens if `now < build_epoch_unix - 86400` (where `FBMQ_BUILD_EPOCH` is set at CMake configure time) or `now < iat - 86400`.

`Context` caches the verification result; `Session::Create` and `Session::Read` call `CheckCachedLicense`, which performs an O(1) check against `initially_usable` and `CurrentUnixSeconds() >= grace_end`.

## Runtime Attestation (`fbmq_attest`)

`fbmq_attest(const uint8_t nonce[32], uint8_t out_mac[64])` (backed by `fbmq::license::Attest`):
1. Decodes an embedded Ed25519 self-test public key and signature, verifies the valid empty-message signature passes, flips bit 0 of the signature, and verifies the tampered signature fails.
2. Unmasks the primary embedded public key (`DefaultPublicKeys()[0]`).
3. Computes `SHA-512("FBMATTEST1|fbmq|" + version + "|" + nonce[32] + pubkey[32])` into `out_mac[64]`.
