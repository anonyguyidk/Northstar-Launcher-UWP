# Northstar UWP on Xbox Series X|S Developer Mode

This is the release and first-launch guide for the Northstar Xbox UWP development packages. It covers installation, credentials, storage, diagnostics, and recovery. For implementation details, see [UWP setup](uwp-setup.md), [remote logging](uwp-remote-logging.md), and the [UWP changelog](uwp-changelog.md).

## 1. Requirements

- An Xbox Series X or Series S in **Developer Mode** with Device Portal enabled.
- A PC on the same LAN for Device Portal and the Northstar LAN Token Portal.
- A legitimate Titanfall 2 installation and the account credentials/entitlement needed for depot access.
- Approximately **50 GiB free storage** for the core depot and working headroom; use a supported DevelopmentFiles location or a folder granted through the picker.
- The files from one Northstar UWP release or CI artifact set. Do not mix the CER from one build with the MSIX from another.

## 2. Release files

| File | Required | Purpose |
| --- | --- | --- |
| `NorthstarLauncher_<version>_x64.msix` | Yes | Signed x64 Xbox UWP package |
| `NorthstarLauncher_<version>_x64_DevCert.cer` | Yes for development installs | Public development certificate matching the MSIX signature |
| `Microsoft.VCLibs.x64.14.00.appx` | Yes, unless already installed | Store CRT framework dependency required by the package |
| Binaries/PDB symbol archive | No | Diagnostic symbols for resolving exception RVAs and crash reports |
| Build logs | No | Compiler/package diagnostics for a failed or suspect build |

Packages are development-signed, not Microsoft Store-signed. Releases should contain the public CER but **never the private PFX**. Treat the private signing material as disposable CI state.

## 3. Install through Device Portal

1. Open `https://<xbox-ip>:11443` on the PC and accept the Device Portal development-certificate prompt if your setup requires it.
2. In **Apps → App installer / Install app**, select the Northstar MSIX.
3. Install or trust the release's `*_DevCert.cer` using the Device Portal certificate-management flow available on the console. The MSIX publisher and certificate subject must match.
4. Add `Microsoft.VCLibs.x64.14.00.appx` as a dependency if Device Portal requests it or if the framework is not already present.
5. Deploy the MSIX. If installation reports a signature or dependency error, stop and correct that specific issue rather than retrying an unrelated package.
6. Open the installed package's settings and change **App Type** from App to **Game**.
7. Restart the package after changing its type.

**Why Game matters:** App type can expose only a much smaller memory budget. Northstar's guard is designed around the approximately 5 GiB Game-mode budget; a low reported limit can intentionally block optional large allocations.

## 4. First launch and LAN Token Portal

1. Launch Northstar and keep the Overview/Auth diagnostics visible.
2. Note the LAN address and one-time PIN for **TCP 8471**.
3. From a phone or PC on the same LAN, open `http://<xbox-lan-ip>:8471`.
4. Enter the PIN and required EA/Steam fields. Values are masked/status-based; the form does not echo saved secrets.
5. Optionally configure diagnostics:
   - **Webhook URL:** public HTTPS endpoint such as `https://<YOUR-PUBLIC-HOST>/hooks/agent`. Leave blank to preserve the current value. HTTP and placeholders are rejected.
   - **Logs Bearer Token:** token for `Authorization: Bearer <LOGS_BEARER_TOKEN>`. Leave blank to preserve it, or select **Clear stored token** to remove it.
6. Submit and stop/close the portal when finished.

The portal is plain LAN HTTP, not TLS. Do not expose port 8471 to the internet, reuse an important password as its PIN, or leave it running unnecessarily.

## 5. Storage and depot acquisition

Use **Storage & Depot** to scan supported DevelopmentFiles locations or grant a folder with the brokered picker. The launcher performs a create/write/flush/close probe before accepting a destination. If that probe fails, diagnostics remain in LocalState.

Depot acquisition uses Steam CM for product/key requests and Steam CDN for content. Downloads are chunked and resumable, with bounded worker/in-flight buffers and integrity checks. The current transport includes:

- Persistent WinRT stream ownership (`DataReader`/`DataWriter` detach before destruction).
- The standard 20-byte channel `MsgHdr` and fixed channel-encryption fields.
- SteamKit's public-universe RSA key for the channel handshake.
- Plaintext `ChannelEncryptResult` processing before encrypted session traffic begins.
- SEH containment around transport execution so an access violation is reported as a diagnostic error rather than an unexplained process exit.

A green build does not prove CDN reachability, account entitlement, or a complete download on hardware. Test those separately with the target account and network.

## 6. Diagnostics and offline behavior

### Local files

- `LocalState/startup_trace.log` — detailed local startup trace.
- `LocalState/northstar-log-webhook.settings` — non-secret `url=` and `agentId=` settings; auto-created blank only when absent.
- `LocalState/pending_log_uploads/*.json` — durable queued summaries awaiting upload.
- PasswordVault `NorthstarLauncher.Diagnostics.Logs` / `bearer` — Logs Bearer Token; never written to the settings file.

### Remote summaries

After the first launcher frame, a bounded summary can be uploaded asynchronously. It contains launch stage timings, cold/warm and previous-launch deltas, and critical breadcrumbs. Full logs are not streamed. Upload has a short request cap and runs off the launch-critical path.

Missing configuration, no network, DNS/TLS errors, timeouts, 401/403/404/5xx responses, and other upload failures are non-fatal. The JSON remains queued and is retried later (bounded per run). See [Remote diagnostics](uwp-remote-logging.md) for the schema and curl verification.

## 7. Post-install verification checklist

- [ ] Package installs with the matching CER and VCLibs dependency.
- [ ] App Type is **Game**, not App.
- [ ] Launcher frames render and remain responsive.
- [ ] Storage destination passes the write probe or falls back to LocalState.
- [ ] LAN portal accepts the one-time PIN and does not display saved secrets.
- [ ] Webhook URL accepts valid HTTPS and rejects HTTP/placeholders.
- [ ] Blank webhook/token fields preserve existing configuration.
- [ ] `northstar-log-webhook.settings` is created only when missing.
- [ ] Offline launch leaves queue files and does not freeze/crash the launcher.
- [ ] Steam handshake/download progress is checked on the actual Xbox/network.
- [ ] Any SEH failure report includes the exception code and matching build symbols.

## 8. Troubleshooting

| Symptom | What to check |
| --- | --- |
| MSIX is not trusted | Install the CER from the **same** artifact set; verify publisher/certificate subject and package architecture |
| Missing framework error | Install `Microsoft.VCLibs.x64.14.00.appx` before/with the MSIX |
| Immediate low-memory refusals | Confirm App Type is Game, restart the app, and inspect the startup budget sample |
| External folder cannot be written | Re-grant through the picker or use DevelopmentFiles; expect LocalState fallback rather than assuming broad filesystem access |
| Portal is unreachable | Confirm the Xbox LAN IPv4, port 8471, same-LAN client, and that the portal is still running |
| Steam CM closes during read/handshake | Capture `startup_trace.log` from this build; verify it contains the persistent-stream and fixed-channel changes |
| Access violation `0xC0000005` | Preserve the exact exception output, MSIX version, and matching PDBs; do not treat SEH containment as proof the underlying fault is fixed |
| No remote log arrives | Validate HTTPS URL/token with curl, then inspect `pending_log_uploads/` and local traces |
| Queue grows offline | Expected non-fatal behavior; reconnect/relaunch or retrieve the JSON locally. Queue processing is bounded per run |

## 9. Security and support boundaries

Never attach PasswordVault exports, account refresh tokens, depot keys, private PFX files, or unredacted payloads to a public issue. Include the package version/commit, build-run URL, relevant redacted LocalState trace, and reproduction steps instead.

Xbox Dev Mode APIs, external storage, native hooks, graphics behavior, and engine allocations remain hardware-verification items. This guide distinguishes CI/package verification from on-console runtime validation; the latter must be performed for each release candidate.
