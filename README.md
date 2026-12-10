# NorthstarLauncher UWP

[![Build Status](https://github.com/R2Northstar/NorthstarLauncher/actions/workflows/ci.yml/badge.svg)](https://github.com/R2Northstar/NorthstarLauncher/actions/workflows/ci.yml)
[![License](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![C++ Standard](https://img.shields.io/badge/C%2B%2B-20-blue.svg)](https://isocpp.org/std/the-standard)
[![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20UWP-lightgrey.svg)](https://docs.microsoft.com/en-us/windows/uwp/)
[![Graphics Backend](https://img.shields.io/badge/Graphics-D3D11%20%7C%20D3D12-green.svg)](https://docs.microsoft.com/en-us/windows/win32/direct3d11/d3d11-graphics-reference-d3d11)

> **A modern, cross-platform launcher for Titanfall 2** that enables Northstar mods and custom content loading on both Desktop and UWP (AppContainer) platforms.

---

## 🎯 Project Overview

NorthstarLauncher is the **official launcher** for the [Northstar](https://github.com/R2Northstar/Northstar) client, enabling Titanfall 2 players to load custom mods, maps, and content. This repository contains the **UWP-enhanced version** with:

- **Dual-platform support**: Native Desktop (Win32) + UWP AppContainer
- **Switchable graphics backend**: D3D11 (native) ↔ D3D12 (via D3D11On12)
- **Centralized memory guard**: ~5 GiB UWP budget enforcement with pressure-level hysteresis
- **Steam depot acquisition**: Resumable, chunked Titanfall 2 depot downloads
- **Secure authentication**: Token exchange with credential redaction
- **Comprehensive test suite**: 94+ unit tests across 4 test slices

---

## ✨ Features

### 🎮 Core Functionality
| Feature | Desktop | UWP | Status |
|---------|---------|-----|--------|
| Mod loading (RPAK/R2) | ✅ | ✅ | Stable |
| Custom maps & content | ✅ | ✅ | Stable |
| Squirrel scripting API | ✅ | ✅ | Stable |
| Material system hooks | ✅ | ✅ | Stable |
| Server browser integration | ✅ | ✅ | Stable |

### 🔧 Platform-Specific
| Feature | Desktop | UWP | Status |
|---------|---------|-----|--------|
| D3D11 device provider | ✅ | ✅ | Stable |
| D3D12 (D3D11On12) backend | ✅ | ✅ | **New** |
| AppContainer memory guard | ❌ | ✅ | Stable |
| Steam depot downloader | ❌ | ✅ | **New** |
| UWP authentication flow | ❌ | ✅ | Stable |
| LocalState persistence | ❌ | ✅ | Stable |

### 🛡️ Security & Reliability
- **Credential redaction** - All secrets redacted in logs/memory
- **Fail-closed design** - Default-deny on memory/query failures
- **Hysteresis-based pressure levels** - Normal → Pressure → Critical → Emergency
- **Overflow-safe arithmetic** - CheckedMultiply throughout
- **Input validation** - JSON size limits, URL validation, field sanitization

---

## 🏗️ Architecture

```
┌─────────────────────────────────────────────────────────────────┐
│                        NorthstarLauncher                        │
├─────────────────────────────────────────────────────────────────┤
│  ┌─────────────┐  ┌─────────────┐  ┌─────────────┐              │
│  │  Desktop    │  │    UWP      │  │   Shared    │              │
│  │  (Win32)    │  │ (AppContainer)              │              │
│  ├─────────────┤  ├─────────────┤  ├─────────────┤              │
│  │ • D3D11 Hook│  │ • Host ABI  │  │ • Mod Mgmt  │              │
│  │ • D3D12/O12 │  │ • Mem Guard │  │ • Scripting │              │
│  │ • File I/O  │  │ • Depot DL  │  │ • Networking│              │
│  └─────────────┘  │ • Auth      │  │ • Utils     │              │
│                   └─────────────┘  └─────────────┘              │
├─────────────────────────────────────────────────────────────────┤
│                    Graphics Backend Abstraction                 │
│  ┌─────────────────────────────────────────────────────────┐   │
│  │  NS::Graphics::BackendType  { D3D11, D3D12 }            │   │
│  │  • DeviceHandle / ContextHandle / DeviceContextPair     │   │
│  │  • CreateBackendDevice() / ShutdownBackend()            │   │
│  │  • Buffer/Resource binding helpers                      │   │
│  └─────────────────────────────────────────────────────────┘   │
├─────────────────────────────────────────────────────────────────┤
│  Core Subsystems                                                │
│  ┌──────────┐ ┌──────────┐ ┌──────────┐ ┌──────────┐          │
│  │ Memory   │ │ Depot    │ │ Auth     │ │ Telemetry│          │
│  │ Guard    │ │ Acq.     │ │ Token    │ │ Logger   │          │
│  └──────────┘ └──────────┘ └──────────┘ └──────────┘          │
└─────────────────────────────────────────────────────────────────┘
```

---

## 🎨 Graphics Backend (D3D11 ↔ D3D12)

### Overview
NorthstarLauncher now supports a **compile-time switchable graphics backend**:

| Backend | Macro | Description |
|---------|-------|-------------|
| **D3D11 (Native)** | Default | Direct ID3D11Device/Context usage |
| **D3D12 (D3D11On12)** | `NORTHSTAR_GRAPHICS_BACKEND_D3D12=1` | Wraps D3D12 device via D3D11On12 |

### Configuration
```cmake
# In primedev/Northstar.cmake
option(NORTHSTAR_GRAPHICS_BACKEND_D3D12 "Use D3D12 backend via D3D11On12" OFF)

# When enabled:
# - find_package(D3D12 REQUIRED)
# - find_package(D3D11On12 REQUIRED)
# - target_compile_definitions(NorthstarDLL PRIVATE NORTHSTAR_GRAPHICS_BACKEND_D3D12=1)
```

### Runtime Detection
```cpp
// Query active backend at runtime
NS::Graphics::BackendType backend = NS::D3D11::GetActiveBackend();
const char* name = NS::D3D11::GetBackendName();
// Returns "D3D11" or "D3D12 (D3D11On12)"
```

### Backend Abstraction Layer
```cpp
namespace NS::Graphics {
    // Backend-agnostic handles
    struct DeviceHandle { /* wraps ID3D11Device* or ID3D12Device* + D3D11On12 */ };
    struct ContextHandle { /* wraps ID3D11DeviceContext* */ };
    struct DeviceContextPair { DeviceHandle device; ContextHandle context; };

    // Core API
    bool InitializeBackend();
    void ShutdownBackend();
    bool CreateBackendDevice(void* nativeDevice, void* nativeContext);
    DeviceContextPair GetDeviceContextPair();
    bool IsBackendConfigured();

    // Buffer/Resource helpers (D3D11 API compatible)
    ID3D11Buffer* CreateConstantBuffer(ID3D11Device*, const D3D11_BUFFER_DESC*);
    void BindConstantBuffer(ID3D11DeviceContext*, ID3D11Buffer*, uint32_t slot);
    void BindShaderResource(ID3D11DeviceContext*, ID3D11ShaderResourceView*, uint32_t slot);
}
```

### D3D12 Backend Details
- **D3D11On12** creates an `ID3D11Device`/`ID3D11DeviceContext` pair from a D3D12 device + command queue
- Material system continues using **standard D3D11 API calls** - no shader rewrites needed
- Host provides: `ID3D12Device*` + `ID3D12CommandQueue*`
- Northstar creates: `ID3D11On12Device` → `ID3D11Device` + `ID3D11DeviceContext`

### UWP Host ABI Extensions
```cpp
// D3D12 host entry points (when NORTHSTAR_D3D12_HOST_ABI defined)
extern "C" __declspec(dllexport) bool NorthstarUwpHostSetD3D12Device(
    ID3D12Device* device, ID3D12CommandQueue* commandQueue);

extern "C" __declspec(dllexport) void NorthstarUwpHostClearD3D12Device();
```

---

## 🧠 Memory Guard (UWP ~5 GiB Budget)

### Policy Constants
```cpp
namespace NS::MemoryGuard {
    inline constexpr uint64_t kMaxEffectiveCeiling = 5 * kGiB;  // Hard cap
    inline constexpr uint64_t kReserveBytes = 64 * kMiB;        // System reserve
    inline constexpr uint64_t kLowAppLimitBytes = 2 * kGiB;     // Warning threshold

    // Pressure level thresholds (percentage of effective ceiling)
    inline constexpr uint8_t kEnterPressurePercent = 85;   // Normal → Pressure
    inline constexpr uint8_t kExitPressurePercent  = 80;   // Pressure → Normal (hysteresis)
    inline constexpr uint8_t kEnterCriticalPercent = 92;   // Pressure → Critical
    inline constexpr uint8_t kExitCriticalPercent  = 88;   // Critical → Pressure
    inline constexpr uint8_t kEnterEmergencyPercent = 96;  // Critical → Emergency
    inline constexpr uint8_t kExitEmergencyPercent  = 94;  // Emergency → Critical
}
```

### Pressure Level State Machine
```
Normal (0-85%) ──► Pressure (85-92%) ──► Critical (92-96%) ──► Emergency (96-100%)
     ▲                │                    │                    │
     │                ▼                    ▼                    ▼
     └─────── Exit (80%) ◄──── Exit (88%) ◄──── Exit (94%) ◄──┘
```

### Guard Decision API
```cpp
GuardDecision EvaluateGuard(
    bool querySucceeded,      // False = fail-closed
    uint64_t currentUsage,
    uint64_t effectiveCeiling,
    uint64_t requestedBytes,
    PressureLevel currentLevel,
    uint64_t outstandingReservations,
    const PolicyThresholds& thresholds
);

// Decision fields:
struct GuardDecision {
    bool bAllow;           // Reservation granted?
    bool bWarn;            // Soft warning (85% projected)
    bool bHardStop;        // Hard stop (92% exceeded)
    bool bFailClosed;      // Query failed?
    PressureLevel Level;   // Current pressure level
    uint64_t AvailableBytes; // Bytes available after reserve
    uint64_t FreeHeadroom;   // Ceiling - usage - reservations
};
```

### Key Properties
- **Overflow-safe**: `CheckedMultiply` prevents integer overflow
- **Reservation tracking**: Outstanding allocations counted against ceiling
- **Hysteresis**: Different enter/exit thresholds prevent oscillation
- **Fail-closed**: Query failures → Emergency level, deny all allocations
- **Telemetry integration**: All decisions logged (when enabled)

---

## 📦 Depot Acquisition (Steam Depot Downloader)

### Constants
```cpp
namespace NS::Depot {
    inline constexpr uint32_t kTitanfall2AppId = 1237970u;
    inline constexpr uint32_t kTitanfall2CoreDepotId = 1237971u;
    inline constexpr uint64_t kMinDepotSizeBytes = 45 * kGiB;
    inline constexpr uint64_t kDepotHeadroomBytes = 5 * kGiB;
    inline constexpr uint64_t kRequiredDiskSpaceBytes = 50 * kGiB;

    // In-flight buffer caps (aligned with memory guard)
    inline constexpr uint64_t kMaxInFlightBytes = 64 * kMiB;
    inline constexpr uint32_t kMaxConcurrentWorkers = 4;
    inline constexpr uint64_t kPerWorkerBufferCap = 16 * kMiB;

    // Chunk configuration
    inline constexpr uint64_t kDefaultChunkSize = 16 * kMiB;
    inline constexpr uint64_t kMinChunkSize = 1 * kMiB;
    inline constexpr uint64_t kMaxChunkSize = 64 * kMiB;
}
```

### Acquisition States
```
Idle → ValidatingDiskSpace → FetchingManifest → Downloading
                                        │              │
                                        ▼              ▼
                                   Paused ◄────── VerifyingIntegrity
                                        │              │
                                        ▼              ▼
                                   Cancelled ◄─── Complete
                                        │
                                        ▼
                                       Idle
```

### Buffer Reservation Guard
```cpp
GuardDecision EvaluateBufferReservation(
    uint64_t requestedBytes,
    uint64_t currentInFlightBytes,
    uint32_t currentWorkers,
    AcquisitionState currentState
);
// Enforces: max 4 workers, 16 MiB/worker, 64 MiB total in-flight
```

### Resume Manifest (JSON)
```json
{
  "version": 1,
  "depotId": 1237971,
  "totalDepotSize": 48318382080,
  "chunkSize": 16777216,
  "chunksCompleted": 1250,
  "depotRootHash": "sha256_merkle_root",
  "lastUpdatedIso8601": "2024-01-15T14:30:00.000Z",
  "steamAuthTicketRedacted": "[redacted]",
  "depotKeyRedacted": "[redacted]",
  "chunks": [
    {"index": 0, "offset": 0, "size": 16777216, "sha256Hash": "...", "verified": true}
  ]
}
```

### Credential Redaction
All credentials automatically redacted in logs/storage:
- Steam Auth Ticket → `[redacted]`
- Depot Decryption Key → `[redacted]`
- Manifest entries → `[redacted]`

---

## 🔐 Authentication (UWP Token Exchange)

### Auth Flow
```
┌─────────────┐     ┌─────────────┐     ┌─────────────┐
│  LocalState │────►│  Credential │────►│   Exchange  │
│  (JSON)     │     │  Classification    │  (HTTPS)    │
└─────────────┘     └─────────────┘     └─────────────┘
                           │                     │
                           ▼                     ▼
                    ┌─────────────┐       ┌─────────────┐
                    │ Valid/      │       │ New Token   │
                    │ Expired/    │       │ + Expiry    │
                    │ Invalid     │       └─────────────┘
                    └─────────────┘              │
                           │                     ▼
                           ▼              ┌─────────────┐
                    ┌─────────────┐       │  Fallback   │
                    │ Fallback    │◄──────│  (Offline/  │
                    │ Policy      │       │   LAN Only) │
                    └─────────────┘       └─────────────┘
```

### Credential Classification
| State | Condition |
|-------|-----------|
| `Valid` | All fields present, not expired, not before not-before |
| `Expired` | `expires_at` < current time |
| `NotYetValid` | `not_before` > current time |
| `Invalid` | Malformed fields (spaces in bearer, etc.) |
| `Missing` | Required fields absent |

### Fallback Policies
```cpp
enum class FallbackPolicy { Offline, LanOnly };
// Offline: No network, play locally
// LanOnly: LAN multiplayer only, no master server
```

### Security Features
- **Full credential redaction** in logs/results
- **Time-policy enforcement** (not-before / expires-at)
- **Transport abstraction** - test doubles for unit testing
- **Exception-safe** - transport exceptions caught → fallback
- **Endpoint validation** - HTTPS required, malformed URLs rejected

---

## 📊 Telemetry Logger

### Configuration
```cpp
namespace NS::Telemetry {
    inline constexpr bool kEnabledDefault = false;
    inline constexpr uint16_t kDefaultPort = 8787;
    inline constexpr const char* kDefaultHost = "127.0.0.1";
    inline constexpr size_t kQueueCapacity = 256;
    inline constexpr size_t kBatchSize = 32;
    inline constexpr size_t kMaxBodyBytes = 16384;
    inline constexpr uint32_t kConnectTimeoutMs = 500;
    inline constexpr uint32_t kRequestTimeoutMs = 2000;
    inline constexpr uint32_t kMaxRetries = 2;
    inline constexpr uint32_t kRetryBackoffMs = 100;
}
```

### Event Types
| Event | Description |
|-------|-------------|
| `memory.guard.decision` | Guard allow/deny/warn decisions |
| `memory.allocator.fallback` | Allocator path selection (UWP/Desktop) |
| `memory.guard.pressure_transition` | Pressure level changes |

### API
```cpp
// Initialize (disabled by default)
Initialise(true, "127.0.0.1", 8787);

// Logging (no-ops when disabled)
LogGuardDecision(level, usage, ceiling, requested, allowed);
LogAllocatorFallback(path, reason);
LogPressureTransition(from, to);
LogFailClosed(reason);
LogLowAppLimitWarning(limit);
LogStartupBudgetSample(usage, ceiling);

// Batch drain for HTTP POST
std::string body;
size_t count = DrainBatch(body, maxEvents);
```

---

## 🧪 Testing

### Test Structure
```
primedev/tests/uwp/
├── run_slice4_tests.sh           # Memory guard & telemetry (20 tests)
├── slice4_tests.cpp
├── run_slice5_auth_tests.sh      # Authentication (17 tests)
├── slice5_auth_tests.cpp
├── run_slice5b_depot_tests.sh    # Depot acquisition (57 tests)
└── slice5b_depot_tests.cpp
```

### Running Tests
```bash
# All tests
./primedev/tests/uwp/run_slice4_tests.sh
./primedev/tests/uwp/run_slice5_auth_tests.sh
./primedev/tests/uwp/run_slice5b_depot_tests.sh

# Or compile & run manually
g++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic \
  -I primedev \
  primedev/tests/uwp/slice5b_depot_tests.cpp \
  primedev/core/uwp_depot_downloader.cpp \
  -o /tmp/northstar_slice5b_tests && /tmp/northstar_slice5b_tests
```

### Test Coverage Summary
| Slice | Component | Tests | Status |
|-------|-----------|-------|--------|
| 4 | Memory Guard + Telemetry | 20 | ✅ Passing |
| 5A | Authentication | 17 | ✅ Passing |
| 5B | Depot Acquisition | 57 | ✅ Passing |
| **Total** | | **94** | ✅ **All Passing** |

### Key Test Categories
- **Constants verification** - All policy values match spec
- **State machine transitions** - Valid/invalid transitions
- **Overflow detection** - CheckedMultiply, size calculations
- **Boundary conditions** - Empty, max, off-by-one
- **Credential redaction** - No secrets in logs/JSON
- **Integration flows** - Full lifecycle scenarios

---

## 🛠️ Building

### Prerequisites
| Component | Version | Notes |
|-----------|---------|-------|
| Visual Studio | 2022 (v143) | Community edition works |
| Windows SDK | 10.0.19041+ | For UWP/D3D12 |
| CMake | 3.15+ | Via VS or standalone |
| Git | Latest | With submodules |
| Ninja | Optional | Faster builds |

### Windows (Visual Studio IDE)
```bash
# 1. Clone with submodules
git clone --recurse-submodules https://github.com/R2Northstar/NorthstarLauncher.git
cd NorthstarLauncher

# 2. Open in Visual Studio 2022
# File → Open → CMake → Select CMakeLists.txt

# 3. Configure (CMake generates cache automatically)
# 4. Build → Build All (Ctrl+Shift+B)

# 5. Output: build/game/NorthstarLauncher.exe + Northstar.dll
```

### Windows (Command Line / Build Tools)
```bash
# Using Ninja generator
cmake . -G "Ninja" -B build
cmake --build build/

# Enable D3D12 backend
cmake . -G "Ninja" -B build -DNORTHSTAR_GRAPHICS_BACKEND_D3D12=ON
cmake --build build/
```

### Linux (Cross-compilation via Docker)
```bash
# Build container
docker build --rm -t northstar-build-fedora .

# Configure (targeting Windows)
docker run --rm -it \
  -e CC=cl -e CXX=cl \
  --mount type=bind,source="$(pwd)",destination=/build \
  northstar-build-fedora \
  cmake . -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Windows -G "Ninja" -B build

# Build
docker run --rm -it \
  -e CC=cl -e CXX=cl \
  --mount type=bind,source="$(pwd)",destination=/build \
  northstar-build-fedora \
  cmake --build build/
```

### Nix / NixOS
```bash
# Build directly
nix build git+https://github.com/R2Northstar/NorthstarLauncher.git?submodules=1

# Development shell
nix develop
generate-build-ns  # Generates build files with custom toolchain
cmake --build build/
```

### CMake Options
| Option | Default | Description |
|--------|---------|-------------|
| `NORTHSTAR_GRAPHICS_BACKEND_D3D12` | `OFF` | Enable D3D12 via D3D11On12 |
| `NORTHSTAR_UWP` | `OFF` | Build for UWP AppContainer |
| `CMAKE_BUILD_TYPE` | `Release` | Debug/Release/RelWithDebInfo |

---

## 📁 Project Structure

```
NorthstarLauncher/
├── .github/                    # GitHub Actions CI/CD
├── docs/                       # Documentation
├── primedev/                   # Main source code
│   ├── CMakeLists.txt          # Root CMake (delegates to Northstar.cmake)
│   ├── Northstar.cmake         # Main build configuration
│   ├── Northstar.def           # DLL exports
│   ├── pch.h                   # Precompiled header
│   ├── dllmain.cpp             # DLL entry point
│   │
│   ├── client/                 # Client-side hooks & features
│   ├── server/                 # Server-side hooks
│   ├── engine/                 # Engine integration
│   ├── materialsystem/         # Material system & graphics
│   │   ├── d3d11_device_provider.h/.cpp    # D3D11 device provider
│   │   ├── graphics_backend.h/.cpp         # D3D11/D3D12 abstraction
│   │   ├── nscustomdxbuffer.cpp            # Custom constant buffers
│   │
│   ├── core/                   # Core subsystems
│   │   ├── memory_guard_policy.h           # Memory guard policy
│   │   ├── memoryguard.cpp/.h              # Memory guard implementation
│   │   ├── telemetry_logger.cpp/.h         # Telemetry
│   │   ├── depot_acquisition_policy.h      # Depot policy
│   │   ├── uwp_depot_downloader.h/.cpp     # Depot downloader
│   │   ├── uwp_auth_loader.h/.cpp          # Auth token handling
│   │   ├── allocator_fallback_policy.h     # UWP/Desktop allocator
│   │   ├── auth_token_policy.h             # Token policy
│   │
│   ├── host/uwp/               # UWP host ABI
│   │   └── UwpHost.cpp         # Host entry points
│   │
│   ├── mods/                   # Mod management
│   ├── plugins/                # Plugin system
│   ├── scripts/                # Squirrel scripting
│   ├── logging/                # Logging & crash handling
│   ├── tier1/                  # Tier1 library (cvars, commands)
│   ├── vscript/                # VScript (Squirrel) integration
│   ├── thirdparty/             # Third-party dependencies
│   │
│   └── tests/uwp/              # Unit tests
│       ├── slice4_tests.cpp
│       ├── slice5_auth_tests.cpp
│       ├── slice5b_depot_tests.cpp
│       └── run_*.sh
│
├── CMakeLists.txt              # Top-level CMake
├── BUILD.md                    # Build instructions
├── STANDARDS.md                # Coding standards
├── LICENSE                     # MIT License
└── README.md                   # This file
```

---

## 🔧 Development

### Coding Standards
See [STANDARDS.md](STANDARDS.md) for full details. Key points:

```cpp
// Naming
PascalCase for types/functions
m_ prefix for member variables
g_ prefix for globals
o_<name> for original function pointers (hooks)
h_<name> for hook implementations

// Documentation (Valve style)
///-----------------------------------------------------------------------------
/// Purpose: Brief description
/// Input  : param - description
/// Output : return value description
///-----------------------------------------------------------------------------

// Comments
// FIXME: Known issue needing fix
// NOTE: Important context
```

### Formatting
```bash
# Format all source files
clang-format -i --style=file --exclude=primedev/include \
  primedev/*.cpp primedev/*.h \
  primedev/**/*.cpp primedev/**/*.h
```

### Adding Tests
1. Create test in `primedev/tests/uwp/`
2. Follow existing patterns (TEST/ASSERT macros)
3. Add runner script `run_<name>_tests.sh`
4. Ensure `git diff --check` passes
5. All tests must pass with `-Wall -Wextra -Werror -pedantic`

---

## 📦 Dependencies

| Dependency | Purpose | Source |
|------------|---------|--------|
| MinHook | API hooking | `find_package(minhook)` |
| libcurl | HTTP transport | `find_package(libcurl)` |
| minizip | ZIP/RPAK handling | `find_package(minizip)` |
| silver-bun | JSON parsing | `find_package(silver-bun)` |
| D3D12 | Graphics (optional) | `find_package(D3D12)` |
| D3D11On12 | D3D12→D3D11 bridge (optional) | `find_package(D3D11On12)` |
| Windows SDK | UWP/D3D APIs | System |
| MSVC v143 | Compiler | Visual Studio 2022 |

---

## 🔗 Related Projects

| Project | Description | Link |
|---------|-------------|------|
| **Northstar** | Main client mod framework | https://github.com/R2Northstar/Northstar |
| **Northstar Wiki** | Documentation & guides | https://r2northstar.gitbook.io/ |
| **Discord** | Community & support | https://discord.gg/northstar |

---

## 📄 License

This project is licensed under the **MIT License** - see [LICENSE](LICENSE) for details.

```
MIT License

Copyright (c) 2024 R2Northstar Contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

---

## 🙏 Acknowledgments

- **Respawn Entertainment** - For creating Titanfall 2
- **Valve Corporation** - For Source engine architecture patterns
- **R2Northstar Community** - Testing, feedback, and contributions
- **Microsoft** - For D3D11On12 and UWP platform

---

## 📈 Roadmap (Beta → Stable)

- [x] **Slice 1-4**: Core memory guard, telemetry, allocator fallback
- [x] **Slice 5A**: UWP authentication with token exchange
- [x] **Slice 5B**: Steam depot acquisition with resume
- [x] **Graphics Backend**: D3D11/D3D12 switchable abstraction
- [ ] **Slice 6**: Mod synchronization & validation
- [ ] **Slice 7**: Enhanced server browser & matchmaking
- [ ] **Slice 8**: Cross-platform play (Desktop ↔ UWP)
- [ ] **Performance**: Profile-guided optimization
- [ ] **Stability**: Fuzz testing, stress tests

---

> **Built with ❤️ by the R2Northstar community**
> *For Titanfall 2 pilots who want more*
