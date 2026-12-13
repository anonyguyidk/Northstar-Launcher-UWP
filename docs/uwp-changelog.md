# Northstar UWP Changelog

## Current development release

### Steam CM and depot reliability

- Kept WinRT socket input/output streams alive by detaching per-operation `DataReader` and `DataWriter` instances before destruction.
- Corrected channel encryption messages to use the 20-byte `MsgHdr` (`emsg`, target job ID, source job ID).
- Parsed `ChannelEncryptRequest` as fixed protocol/universe/challenge fields and wrote the 164-byte response with the expected job IDs, key size, CRC32, and padding.
- Parsed `ChannelEncryptResult` as a fixed little-endian result code and enabled session encryption only after accepting that plaintext result.
- Replaced the malformed built-in RSA key with SteamKit's 160-byte public-universe key and exercised it in the real handshake unit test.
- Preserved SEH transport containment so `0xC0000005` failures remain diagnostic and non-silent. Hardware reproduction is still required to prove runtime recovery.

### Remote diagnostics

- Replaced the previous Tailscale-only address and `X-Log-Token` model with configurable HTTPS POSTs using `Authorization: Bearer <LOGS_BEARER_TOKEN>`.
- Added bounded OpenClaw-compatible JSON summaries with `deliver: false`, cold/warm timing, previous-launch deltas, and critical breadcrumbs.
- Kept full diagnostics in LocalState and added durable `pending_log_uploads` fallback/retry with short asynchronous requests.
- Added automatic first-launch creation of `northstar-log-webhook.settings` containing exactly blank `url=` and `agentId=` lines. Existing or malformed files are not overwritten.
- Stored the Bearer token only in PasswordVault (`NorthstarLauncher.Diagnostics.Logs` / `bearer`), never in the settings file.

### LAN Token Portal

- Added Logs Bearer Token entry, masked status, clear-token behavior, and immediate retry after configuration changes.
- Replaced the misleading read-only portal address with an editable `webhook_url` field.
- Added HTTPS-only webhook validation, placeholder/oversize rejection, and blank-to-preserve behavior.
- Kept the one-time PIN and saved credentials out of rendered form values and failure messages.

### Build, tests, and documentation

- Added portable regression coverage for fixed Steam channel decoding, the complete plaintext-to-encrypted handshake order, blank settings serialization, editable portal rendering, and webhook validation.
- Added the Steam transport and log-uploader suites to the UWP CI workflow alongside the existing slices.
- Refreshed the README and added a release-oriented Xbox Dev Mode installation/troubleshooting guide.

### Verification boundary

Portable tests exercise the production policy/transport sources with mocked network peers. CI verifies Ubuntu tests and Windows MSVC/UWP compilation, symbols, MSIX packaging, and development signing. These checks do **not** by themselves prove Xbox hardware graphics, storage permissions, account entitlement, Steam CDN reachability, or crash recovery.
