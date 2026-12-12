# Northstar UWP Setup (Xbox Dev Mode)

## Device Portal App Type

After sideloading the Northstar UWP package, **you must set the App Type to "Game" in the Xbox Device Portal** before launching.

1. Open the Xbox Device Portal (typically `http://<xbox-ip>:11443`).
2. Navigate to **Apps** → **Installed Apps**.
3. Find the Northstar package (package family name: `Northstar_...`).
4. Click the package → **App Type** → change from "App" to **"Game"**.
5. Restart the app.

### Why this matters

- **"App" type**: The process is limited to ~1–2 GB of the shared system memory pool. Northstar's memory guard will detect this at startup and log a **LowAppLimitWarning** (since the reported `AppMemoryUsageLimit` will be well below the expected ~5 GB ceiling).
- **"Game" type**: The process receives the full ~5 GB budget (GPU + CPU shared). The memory guard's policy thresholds (85% soft warning at ~4.25 GB, 92% fail-closed at ~4.6 GB) are calibrated for this ceiling.

If you skip this step, Northstar will still run but **large optional allocations (VPK mounts, texture caches, mod assets) will be refused immediately** because the guard enters fail-closed mode on the low reported limit.


## Launcher Tabs and Diagnostics Destination

The launcher keeps a persistent status strip and bottom launch/diagnostics bar. Its three tabs are:

- **Overview**: game-folder, auth, diagnostics, runtime/memory, and LAN readiness cards.
- **Storage & Depot**: drive scan, brokered folder picker, depot status, and diagnostics destination controls. Focus movement, mouse wheel, and keyboard paging scroll the body; the fixed bars do not move.
- **Auth & LAN Portal**: masked EA/Steam entry and the local token portal on **TCP 8471**. Open `http://<xbox-lan-ip>:8471` from another device on the same LAN and enter the one-time PIN. Plain LAN HTTP is not encrypted; stop the portal after saving.

Diagnostics default to `LocalState`. **Storage & Depot** can select `D:\DevelopmentFiles` or another folder granted through `FutureAccessList`. A create/write/flush/close probe runs before the destination is accepted. Missing, inaccessible, or read-only targets fall back to `LocalState`; a later external write failure also retries the breadcrumb in `LocalState`. The external *preference* remains saved so a drive that is not attached yet can work on a later launch.

`broadFileSystemAccess` is not supported on Xbox. DevelopmentFiles/direct dev-storage access and picker grants are therefore best-effort and must be validated on the target Dev Mode sandbox; they are not treated as guaranteed writable.

## Runtime Safe-Abort Behavior

Before `LoadPackagedLibrary(NorthstarDLL.dll)`, the host checks the selected game/depot folders, packaged DLL presence, and current memory budget. It flushes milestones immediately before DLL entry, export resolution, MinHook setup, game hooks, CoreWindow activation, and swapchain creation. Export RVAs and code-page permissions are recorded without token material.

A failed DLL load/init or memory-guard decision leaves the launcher in diagnostic mode instead of exiting. While running, memory is sampled once per second; a hard-stop or emergency decision stops portal activity, clears published Northstar D3D pointers, and returns to the launcher UI. Northstar is not force-unloaded because live hooks make `FreeLibrary` unsafe. A swapchain creation/present failure is still a logged hard exit because no renderer remains available for a diagnostic UI.

## Memory Guard (~5 GB AppMemoryUsageLimit)

Northstar includes a **memory pressure guard** that samples `Windows::System::MemoryManager::AppMemoryUsage()` and `AppMemoryUsageLimit()` on every guarded allocation site (mod saves, compilations, VPK mounts). The guard enforces:

- **Effective ceiling**: Capped at **5 GiB** even if the platform reports a higher limit.
- **Reserve**: A fixed **64 MiB** is subtracted from free headroom before any decision.
- **Hysteresis**: Enter/exit thresholds prevent flapping:
  - Normal → Pressure when free < 768 MiB
  - Pressure → Normal when free ≥ 1024 MiB
  - Pressure → Critical when free < 384 MiB
  - Critical → Pressure when free ≥ 640 MiB
  - Critical → Emergency when free < 192 MiB
  - Emergency → Critical when free ≥ 320 MiB
- **Soft warning (85%)**: At ~4.25 GiB used, optional work is allowed but a warning is logged.
- **Fail-closed (92%)**: At ~4.6 GiB used, **all optional large work is refused** regardless of headroom.
- **Fail-closed on query failure**: If the WinRT query fails (returns 0), optional work is refused.
- **Outstanding reservations**: Tracked but not yet used; subtract from headroom.

**Limitations**: The guard does not track engine/Squirrel allocations (external, unmeasured). It reasons only about the platform-reported app budget.

## Allocator Fallback

On UWP, the desktop `tier0.dll!CreateGlobalMemAlloc` path is unavailable. Northstar falls back to a **private process-heap allocator** (`NS::MemAlloc::AllocatorPath::UwpProcessHeap`) that:

- Uses `std::malloc`/`std::free`/`std::realloc` with a tiny aligned header so `recalloc`/`_msize` work without calling the CRT `_msize` that Northstar replaces.
- Performs overflow-checked multiplication for `calloc`/`recalloc` via `NS::MemoryGuard::CheckedMultiply`.
- Preserves desktop `tier0.dll` behavior exactly when `NORTHSTAR_UWP_STORAGE_APPCONTAINER` is not defined.

## Memory Guard Telemetry (Optional, Manual)

The memory guard includes a **disabled-by-default** telemetry logger (`NS::Telemetry`). It can be enabled at runtime via config:

```
[Telemetry]
Enabled=true
Host=127.0.0.1      # or Tailscale IP of a collector
Port=8787
```

- **No secrets are ever logged** — only numeric counters (usage/limit/headroom in MB, reservation counts, decision outcomes) and static event names.
- **Non-blocking, bounded**: fixed queue (256), fixed batch (32), fixed body cap (16 KB), short documented timeouts (500 ms connect / 2 s request), max 2 retries with backoff — **constants only, no network code in this module**.
- **Manual drain only**: Call `NS::Telemetry::DrainBatch()` to serialize queued events to a JSON array string. The caller decides if/when/how to transport the batch (HTTP POST, file write, pipe, etc.). This module does **no I/O**.
- **Receiver schema**: JSON array POST to `/telemetry`. Example events:
  - `memory.guard.decision`
  - `memory.allocator.fallback`
  - `memory.guard.pressure_transition`
  - `memory.guard.fail_closed`
  - `memory.guard.low_app_limit_warning`
  - `memory.guard.startup_budget_sample`
- **[Needs Verification]** No active receiver/collector exists in the repo yet — this is scaffolding only.

## Summary of [Needs Verification] Items

| Item | Status |
|------|--------|
| Xbox `Windows::System::MemoryManager` values | [Needs Verification] — real AppMemoryUsage/AppMemoryUsageLimit behavior on retail Dev Mode |
| Closed-source engine/Squirrel memory footprints | [Needs Verification] — unmeasured external allocations |
| Packaged plugin support (DLL loading) | [Needs Verification] — AppContainer restrictions on `LoadLibraryEx` |
| D3D11On12 device creation / swap chain / shader compat | [Needs Verification] |
| Telemetry receiver endpoint / schema | [Needs Verification] — no active receiver |
| MinHook / silver-bun RWX patching in AppContainer | [Needs Verification] — largest CFG/CI gate |

