# NorthstarLauncher UWP — Remote Log Shipping (OpenClaw Webhook)

This document describes the remote diagnostics log shipping feature for NorthstarLauncher on Xbox Series X|S Developer Mode. It replaces the legacy Tailscale-only `http://100.76.23.51:8472/` + `X-Log-Token` shipper with a configurable, Bearer-authenticated HTTPS webhook.

---

## Overview

- **What changed:** The launcher now ships compact JSON summaries (launch timings, cold vs. warm deltas, critical breadcrumbs) to a **publicly reachable OpenClaw inbound webhook** secured with a Bearer token.
- **No Tailscale required:** The Xbox Dev Mode console reaches the webhook over normal internet routing — no tailnet, no phone bridge, no `100.76.23.51:8472`.
- **Non-blocking:** All uploads run asynchronously off the critical game-launch path with a 4-second request cap. Missing config, DNS/TLS errors, timeouts, and non-2xx responses are **non-fatal** — local logs in `LocalState` are preserved.
- **Durable queue:** Every diagnostic payload is first written atomically to `LocalState/pending_log_uploads/*.json`. Failed uploads remain queued and are retried on the next launch (max 4 uploads/run).

---

## Configuration Placeholders

Replace these placeholders with your actual values:

| Placeholder | Description | Where to set |
|-------------|-------------|--------------|
| `<YOUR-PUBLIC-HOST>` | Public hostname of your OpenClaw gateway (e.g., `hooks.example.com`) | LAN Token Portal → **Webhook URL**, or `LocalState/northstar-log-webhook.settings` → `url=` |
| `<LOGS_BEARER_TOKEN>` | Secret Bearer token for the `/hooks/agent` endpoint | LAN Token Portal (port 8471) **or** `PasswordVault` resource `NorthstarLauncher.Diagnostics.Logs` |
| `<AGENT_ID>` | Optional agent identifier for routing (omit to disable) | `LocalState/northstar-log-webhook.settings` → `agentId=` |

### LocalState settings file (`northstar-log-webhook.settings`)

At first launch, the app automatically creates `northstar-log-webhook.settings` in the package's `LocalState` folder (next to `northstar.cfg`) with a blank, non-secret default:

```ini
url=
agentId=
```

Startup never overwrites an existing settings file, including a malformed one. Edit the file directly, or use the LAN Token Portal's editable **Webhook URL** field, to configure it:

```ini
url=https://<YOUR-PUBLIC-HOST>/hooks/agent
agentId=<AGENT_ID>
```

- `url` **must** be an HTTPS URL. HTTP and the old Tailscale `100.76.23.51:8472` are rejected.
- `agentId` is optional. When omitted or set to the placeholder `<AGENT_ID>`, the field is not sent.

### Logs Bearer Token (PasswordVault)

The Bearer token is stored securely in the UWP `PasswordVault` under:

- **Resource:** `NorthstarLauncher.Diagnostics.Logs`
- **UserName:** `bearer`

You can set it in two ways:

1. **LAN Token Portal (port 8471):** Open the portal URL shown on the launcher, enter the PIN, and fill in **Logs Bearer Token (optional)**. Check **Clear stored token** to remove it.
2. **Programmatically:** Use the `UwpCredentialStore::SaveLogsBearerToken(token)` API.

---

## Quick Verification

### 1. Curl check against the public webhook

```bash
# Successful POST (returns 200 with {"ok":true} or similar)
curl -X POST "https://<YOUR-PUBLIC-HOST>/hooks/agent" \
  -H "Authorization: Bearer <LOGS_BEARER_TOKEN>" \
  -H "Content-Type: application/json" \
  -H "Idempotency-Key: test-$(date +%s)" \
  -d '{"message":"test launch=warm totalMs=1250\n[42ms] preflight: folder ready","name":"northstar-diagnostics","deliver":false,"sessionMode":"isolated"}'
```

**Expected:** `200 OK` (or `202 Accepted`). The response body depends on your OpenClaw hook configuration.

**Failed auth (401):**
```bash
curl -X POST "https://<YOUR-PUBLIC-HOST>/hooks/agent" \
  -H "Authorization: Bearer wrong-token" \
  -H "Content-Type: application/json" \
  -d '{"message":"test","name":"northstar-diagnostics","deliver":false,"sessionMode":"isolated"}'
# Returns 401 Unauthorized
```

**Missing token (401):**
```bash
curl -X POST "https://<YOUR-PUBLIC-HOST>/hooks/agent" \
  -H "Content-Type: application/json" \
  -d '{"message":"test","name":"northstar-diagnostics","deliver":false,"sessionMode":"isolated"}'
# Returns 401 Unauthorized
```

### 2. Xbox Dev Mode portal + launch verification

1. Deploy the UWP package to your Xbox Series X|S in Dev Mode.
2. Launch the app. The launcher will:
   - Start the LAN Token Portal on port 8471 (URL + PIN shown on screen).
   - Begin a diagnostic session (cold launch on first run, warm thereafter).
3. On a phone/PC on the same LAN, open the portal URL (e.g., `http://192.168.1.42:8471`).
4. Enter the 6-digit PIN shown on the launcher.
5. (Optional) Fill in **Webhook URL** with your public HTTPS endpoint. Leave blank to keep the current URL; HTTP and placeholder URLs are rejected.
6. (Optional) Fill in **Logs Bearer Token** with your `<LOGS_BEARER_TOKEN>`. Leave blank to keep any existing token. Check **Clear stored token** to remove it.
7. Click **Submit & Save**.
8. The portal stops, and the launcher immediately retries any queued uploads with the new token and webhook URL.
9. Launch a game. After the first launcher frame, the diagnostic session completes and the background upload starts.
10. Check your OpenClaw hook receiver — you should see a compact JSON payload with:
   - `message`: Key=value lines including `launch=cold|warm`, `totalMs`, `previousMs`, `deltaMs`, and breadcrumb lines like `[42ms] preflight: folder ready`.
   - `name`: `"northstar-diagnostics"`
   - `deliver`: `false`
   - `sessionMode`: `"isolated"`
   - `agentId`: (only if configured and not a placeholder)

### 3. Offline / fallback verification

1. Disconnect the Xbox from the internet (or block the webhook host).
2. Launch the app and a game.
3. Verify the launcher UI remains responsive — no stalls, no crashes.
4. After launch, inspect `LocalState/pending_log_uploads/` — you should see one or more `*.json` files containing the payloads that would have been sent.
5. Reconnect internet and relaunch — queued payloads are uploaded (max 4 per run).

---

## Payload Schema (OpenClaw `/hooks/agent`)

```json
{
  "message": "launch=warm totalMs=900 previousMs=1250 deltaMs=-350\n[42ms] preflight: folder ready\n[118ms] dll-load: LoadPackagedLibrary succeeded\n[205ms] runtime: pre-flight and memory gates passed\n[312ms] runtime-init: before NorthstarUwpHostInitialise\n[315ms] runtime-init: host initialisation succeeded\n[1250ms] first-frame: launcher frame presented",
  "name": "northstar-diagnostics",
  "deliver": false,
  "sessionMode": "isolated",
  "agentId": "diagnostics"
}
```

### Message format (compact, line-oriented)

| Field | Example | Description |
|-------|---------|-------------|
| `launch` | `cold` or `warm` | First process in this boot vs. subsequent |
| `totalMs` | `900` | Wall time from `CoreApplication::Run` to first frame |
| `previousMs` | `1250` | Previous launch total (warm only) |
| `deltaMs` | `-350` | `totalMs - previousMs` (warm only) |
| `[Nms] stage: detail` | `[42ms] preflight: folder ready` | Critical breadcrumbs with elapsed ms |

**Limits:** Max 24 breadcrumbs, 240 chars/detail, 6 KB total message. Excess is truncated with `[truncated]`.

---

## Security Notes

- **No raw logs:** Only compact summaries are shipped. Full startup traces stay in `LocalState/startup_trace.log`.
- **Bearer token never logged:** The token is read from `PasswordVault` at send time and never written to disk or trace logs.
- **HTTPS only:** The uploader validates the webhook URL scheme; HTTP and loopback addresses are rejected.
- **Idempotency:** Each upload carries an `Idempotency-Key` (the queue filename stem) so retries are safe.
- **AppContainer compliant:** Uses `Windows.Web.Http.HttpClient` with `internetClient` / `internetClientServer` capabilities — no extra manifest changes required.

---

## Troubleshooting

| Symptom | Check |
|---------|-------|
| No payloads received | Verify `northstar-log-webhook.settings` exists in `LocalState` with correct `url`. Check `PasswordVault` for resource `NorthstarLauncher.Diagnostics.Logs` / user `bearer`. |
| 401 Unauthorized | Bearer token mismatch. Update via portal or `SaveLogsBearerToken`. |
| Payloads stuck in queue | Check network connectivity from the Xbox to `<YOUR-PUBLIC-HOST>`. Verify TLS cert is valid (no self-signed unless trusted). |
| Launch stalls | Should not happen — upload is `fire_and_forget` with 4 s cap. File a bug if observed. |
| Portal won't start | Check LAN IPv4 connectivity. The portal binds to `GetAdaptersAddresses` result (Ethernet/Wi-Fi, RFC1918 only). |

---

## Files Changed

- `primedev/host/uwp/LogUploadPolicy.h` — Portable policy, JSON payload builder, settings serialization.
- `primedev/host/uwp/LogUploader.h/.cpp` — Background uploader with LocalState queue, 4 s timeout, Bearer auth.
- `primedev/host/uwp/UwpCredentialStore.h/.cpp` — `LoadLogUploadSettings` (creates a blank file only when absent, reads settings + PasswordVault), `SaveLogUploadSettings`, `SaveLogsBearerToken`.
- `primedev/host/uwp/UwpApp.cpp` — Diagnostic session wiring at launch milestones; portal callback saves the webhook URL/token and triggers retry.
- `primedev/host/uwp/UwpLanTokenPortal.h/.cpp` — Added an editable **Webhook URL**, **Logs Bearer Token** field, and **Clear stored token** checkbox to the portal form.
- `primedev/tests/uwp/log_uploader_tests.cpp` — 10 portable tests (blank defaults, placeholders, HTTPS validation, payload isolation, cold/warm/delta, breadcrumb bounds).
- `primedev/tests/uwp/slice9_portal_tests.cpp` — Portal policy tests for credentials, the logs bearer token field, editable webhook URL validation/rendering, and HTTP parsing.
- `docs/uwp-remote-logging.md` — This file.
