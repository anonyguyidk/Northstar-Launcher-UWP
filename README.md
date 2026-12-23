# Northstar Launcher — Xbox UWP Port

[![Build UWP](https://github.com/anonyguyidk/Northstar-Launcher-UWP/actions/workflows/build-uwp.yml/badge.svg)](https://github.com/anonyguyidk/Northstar-Launcher-UWP/actions/workflows/build-uwp.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C.svg)](https://isocpp.org/std/the-standard)

An experimental **Xbox Series X|S Developer Mode port** of the Northstar launcher for Titanfall 2, based on [R2Northstar/NorthstarLauncher](https://github.com/R2Northstar/NorthstarLauncher). It combines a packaged UWP host, native Northstar DLL, depot acquisition, credential management, and local/remote diagnostics.

> **Development software:** use Dev Mode and the development certificate supplied with each release. A legitimate Titanfall 2 installation/Steam entitlement is required. A successful CI build is not a substitute for testing on Xbox hardware.

## Start here

| Guide | Purpose |
| --- | --- |
| **[Xbox Dev Mode guide](docs/xbox-dev-mode-guide.md)** | Download, certificate/dependency installation, Device Portal setup, first launch, portal configuration, and troubleshooting |
| [UWP setup and runtime behavior](docs/uwp-setup.md) | Game-vs-App memory limits, storage, launch safeguards, and platform verification notes |
| [Remote diagnostics](docs/uwp-remote-logging.md) | HTTPS OpenClaw webhook setup, Bearer-token storage, payload schema, curl checks, and offline retry |
| [UWP changelog](docs/uwp-changelog.md) | User-visible changes in the current development line |
| [Build instructions](BUILD.md) | Desktop build background and compiler requirements |
| [Coding standards](STANDARDS.md) | Contribution and formatting rules |

## What is included

- **Packaged Xbox UWP host** with D3D11 rendering, keyboard/mouse and launcher navigation, suspend/resume handling, and diagnostic UI.
- **Storage and depot tools** for brokered folder grants, DevelopmentFiles access, Steam CM/CDN transport, chunked downloads, resume manifests, and disk-space checks.
- **Steam transport fixes** for persistent WinRT socket streams, the 20-byte channel header, fixed-layout channel encryption messages, and the correct transition from plaintext handshake to encrypted traffic.
- **Memory safeguards** for the approximate 5 GiB Game-mode budget, including pressure hysteresis, reservation caps, fail-closed query handling, and pre-launch checks.
- **LAN Token Portal on TCP 8471** for EA/Steam credentials, an editable HTTPS diagnostics webhook URL, and a masked Logs Bearer Token. The one-time PIN is never rendered into the form.
- **Durable diagnostics** written to LocalState first, with compact launch summaries, cold/warm timing, critical breadcrumbs, and asynchronous Bearer-authenticated HTTPS upload.
- **Offline retry** through `LocalState/pending_log_uploads/`; missing configuration, timeouts, TLS/DNS errors, and non-2xx responses remain non-fatal.
- **Portable tests** covering memory, authentication, depot policy, input, UI, configuration, portal validation, runtime safeguards, Steam wire behavior, and remote logging.

## Recent highlights

- Fixed per-call `DataReader`/`DataWriter` ownership closing the Steam socket after its first operation.
- Corrected Steam channel request/response framing and enabled session encryption only after the plaintext `ChannelEncryptResult` is accepted.
- Replaced the malformed built-in Steam RSA key with the public-universe key used by SteamKit.
- Added SEH containment around depot transport entry points so access violations become diagnostic failures instead of opaque process crashes.
- Added automatic creation of `northstar-log-webhook.settings` with blank `url=` and `agentId=` defaults; existing files are never overwritten.
- Made the portal webhook URL editable, with HTTPS-only validation and blank-to-preserve behavior.
- Replaced the legacy Tailscale/X-Log-Token diagnostics path with configurable OpenClaw-compatible HTTPS webhooks.

See the [full UWP changelog](docs/uwp-changelog.md) for scope and verification notes.

## Install a release

1. Download the **MSIX**, matching **development CER**, and **Microsoft.VCLibs x64 APPX** from [Releases](https://github.com/anonyguyidk/Northstar-Launcher-UWP/releases).
2. Install the development certificate as a trusted root/people certificate on the Xbox, then install the VCLibs dependency and MSIX through Device Portal.
3. In Device Portal, set the package **App Type to Game**, restart it, and complete the LAN portal form shown on screen.

The exact order, artifact descriptions, and recovery steps are in the **[Xbox Dev Mode guide](docs/xbox-dev-mode-guide.md)**. Do not install a certificate from an unrelated build: each CI package is signed with its generated development certificate.

## Diagnostics configuration

At first launch the app creates `LocalState/northstar-log-webhook.settings` if it does not exist:

```ini
url=
agentId=
```

Set the public HTTPS endpoint and optional agent ID through the portal or by editing this file. The Bearer token is **not** written here; it is stored in PasswordVault under `NorthstarLauncher.Diagnostics.Logs` / `bearer`.

```text
url=https://<YOUR-PUBLIC-HOST>/hooks/agent
agentId=<AGENT_ID>
```

Full logs stay local. Only bounded summaries are queued for upload. See [Remote diagnostics](docs/uwp-remote-logging.md) for payload examples and verification commands.

## Build the UWP package

### Requirements

- Windows 11 or Windows Server with Visual Studio 2022/MSVC v143
- Windows 10/11 SDK with UWP and Store CRT components
- CMake 3.30 or a compatible newer release
- Git with submodule support

```powershell
git clone --recurse-submodules https://github.com/anonyguyidk/Northstar-Launcher-UWP.git
cd Northstar-Launcher-UWP
cmake . -G "NMake Makefiles" -B primedev/build-uwp `
  -DCMAKE_SYSTEM_NAME=WindowsStore `
  -DCMAKE_SYSTEM_VERSION=10.0 `
  -DCMAKE_BUILD_TYPE=Release `
  -DNORTHSTAR_UWP=ON `
  -DNORTHSTAR_GRAPHICS_BACKEND_D3D12=OFF
cmake --build primedev/build-uwp --config Release
```

The [Build UWP workflow](.github/workflows/build-uwp.yml) runs the portable suites on Ubuntu, compiles with MSVC on Windows, verifies PDBs, packages/signs the MSIX, and uploads the MSIX, CER, VCLibs dependency, binaries, symbols, and logs. CI artifact retention is defined in that workflow; release assets are retained with the release.

## Run portable tests

Run from the repository root on a Linux host with a C++20 compiler and the dependencies installed by CI:

```bash
./primedev/tests/uwp/run_slice4_tests.sh
./primedev/tests/uwp/run_slice5_auth_tests.sh
./primedev/tests/uwp/run_slice5b_depot_tests.sh
./primedev/tests/uwp/run_slice6_input_tests.sh
./primedev/tests/uwp/run_slice7_launcher_ui_tests.sh
./primedev/tests/uwp/run_slice8_config_tests.sh
./primedev/tests/uwp/run_slice9_portal_tests.sh
./primedev/tests/uwp/run_slice10_runtime_tests.sh
./primedev/tests/uwp/run_steam_transport_tests.sh
./primedev/tests/uwp/run_log_uploader_tests.sh
```

Before submitting a change, also run `git diff --check`, format touched C++ files with the repository's clang-format style, and keep manifest/capability changes separate from behavior changes.

## Repository map

```text
primedev/
├── core/                 Steam transport, depot policy, memory/auth/runtime logic
├── host/uwp/             UWP application, portal, credentials, and log uploader
├── tests/uwp/            Portable production-source tests and runners
├── uwp/                  Package manifest and UWP packaging inputs
├── client/ server/       Northstar client/server integration
└── materialsystem/       Graphics/device integration
docs/                     Xbox setup, diagnostics, and changelog
.github/workflows/        Desktop CI and UWP build/package workflows
```

## Security and known boundaries

- The LAN portal is plain HTTP on the local network. Use the one-time PIN and stop the portal after saving.
- Remote log upload requires a publicly reachable **HTTPS** endpoint. Tokens are never serialized into the settings file or diagnostic breadcrumbs.
- `broadFileSystemAccess`, DevelopmentFiles access, native hooks, D3D11On12, and some engine allocation behavior still require Xbox Dev Mode validation.
- Development MSIX packages are signed with a generated development certificate, not a Microsoft Store production signature.
- Do not publish tokens, private PFX files, credential dumps, or unredacted logs in issues.

## License

Northstar Launcher is distributed under the [MIT License](LICENSE). Titanfall 2 and Steam are properties of their respective owners; this project is not affiliated with or endorsed by Respawn Entertainment, Electronic Arts, Valve, or Microsoft.

## References & Sources (for future sessions)

All references below were used to research and build this project. Re-read them
before making changes so you come back prepared.

| Reference | What it provided | Where used |
|---|---|---|
| **R2Northstar/NorthstarLauncher** (upstream) | Titanfall 2 mod framework; closed-source D3D11 Win32 binary | Base code being ported to UWP |
| **Cemu-UWP** (PrismFox67/Cemu-UWP, branch `d3d12-backend`) | Xbox UWP frontend at `src/gui/host/uwp/`, D3D12 renderer, Dev Mode packaging | UWP host pattern reference |
| **jadyx** (JulianDr14/jadyx, Eden emulator) | Proven LAN HTTP portal via Win32 `GetAdaptersAddresses`, `docs/xbox/*` UWP guidance | LAN portal, UWP docs research |
| **JavaUWP** (veroxsity/JavaUWP) | WinSock/PIN patterns, package identity `Microsoft.MicrosoftEdge.*` | Package identity convention |
| **Microsoft Learn** (learn.microsoft.com) | Xbox Dev Mode environment rules: capabilities, app container / loopback, `FutureAccessList`, ~5 GB Game Mode budget, suspend/resume, API restrictions | Every UWP constraint section |
| **Northstar-UWP-INVENTORY.md** (`/home/heaven/.openclaw/workspace/admin/projects/`) | 168 Win32 API call sites audited for AppContainer: 44 BLOCKED, 58 REWORK, 49 OK, 17 VERIFY | BLOCKED/REWORK/OK/VERIFY framework |
| **RecompRevengeance** (`/home/heaven/.openclaw/workspace/admin/projects/RecompRevengeance`) | Operator's active UWP Xbox Dev Mode port (MGR static recompile): `CoreWindow` + D3D12 FL 11_0, `/APPCONTAINER` + `wWinMainCRTStartup`, flip model + vsync | D3D12-on-UWP patterns |
| **P3R-UE4-XboxTranslationLayer** (`/home/heaven/.openclaw/workspace/admin/projects/P3R-UE4-XboxTranslationLayer`) | UE4.27 D3D12/D3D11 translation layer core | Reusable graphics+IO translation patterns |

### Reference locations

- Local spec docs: `/home/heaven/.openclaw/workspace/admin/projects/NORTHSTAR_UWP_*_SPEC.md`, `Northstar-UWP-INVENTORY.md`
- Local projects: `/home/heaven/.openclaw/workspace/admin/projects/{RecompRevengeance,Cemu-UWP,JavaUWP,Eden-UWP,jadyx,P3R-UE4-XboxTranslationLayer}`
- NorthStar UWP repo: `/home/heaven/workspaces/NorthstarLauncher` (branch `uwp-devmode-experiment`)
- Web: Microsoft Learn Xbox Dev Mode docs
