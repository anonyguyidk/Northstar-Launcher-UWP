#pragma once

// Bounded telemetry scaffolding — DISABLED BY DEFAULT.
//
// Design goals:
//   - Non-blocking: no allocation, no locks on the hot path.
//   - Bounded: fixed queue capacity, fixed batch size, fixed body size.
//   - No secrets: only numeric counters (usage/limit/headroom, reservations, failures,
//     pressure level transitions, allocator fallback hits) and event names are logged.
//   - Configurable endpoint: port 8787 default, override via Tailscale IP or config.
//   - HTTPS on private addresses; localhost allowed. No hardcoded tokens/secrets.
//   - [Needs Verification] receiver endpoint/schema — no active receiver exists yet.
//   - MANUAL DRAIN ONLY: no background thread, no sockets, no WinHTTP, no automatic POST.
//     Call NS::Telemetry::DrainBatch() to serialize queued events to a JSON array string.
//     The caller decides if/when/how to transport the batch (POST, file, pipe, etc.).

#include <cstdint>
#include <atomic>
#include <array>
#include <string_view>
#include <string>
#include <vector>

namespace NS::Telemetry
{
    // Compile-time configuration (all constexpr so they can be optimized out
    // when the feature is disabled via NORTHSTAR_TELEMETRY_ENABLED=OFF).
    constexpr bool kEnabledDefault = false;
    constexpr uint16_t kDefaultPort = 8787;
    constexpr const char* kDefaultHost = "127.0.0.1";
    constexpr size_t kQueueCapacity = 256;       // max queued events
    constexpr size_t kBatchSize = 32;            // max events per batch
    constexpr size_t kMaxBodyBytes = 16384;      // hard cap on serialized body
    constexpr uint32_t kConnectTimeoutMs = 500;  // documented only; no network in this module
    constexpr uint32_t kRequestTimeoutMs = 2000; // documented only; no network in this module
    constexpr uint8_t kMaxRetries = 2;           // documented only; no network in this module
    constexpr uint32_t kRetryBackoffMs = 100;    // documented only; no network in this module

    // Event type identifiers — stable strings for the receiver.
    enum class EventType : uint8_t
    {
        GuardDecision = 0,
        AllocatorFallback = 1,
        PressureTransition = 2,
        FailClosed = 3,
        LowAppLimitWarning = 4,
        StartupBudgetSample = 5,
    };

    // Initialise the logger from configuration. Safe to call multiple times
    // (idempotent). When disabled, all public functions are no-ops.
    // Returns true on success.
    bool Initialise(
        bool enabled = kEnabledDefault,
        std::string_view host = kDefaultHost,
        uint16_t port = kDefaultPort);

    // Shutdown the logger. Safe to call multiple times.
    void Shutdown();

    // Query whether telemetry is currently enabled.
    bool IsEnabled();

    // Push a GuardDecision event. Non-blocking: drops if queue full (increments
    // internal drop counter).
    void LogGuardDecision(
        const char* levelStr,
        uint64_t usageBytes,
        uint64_t limitBytes,
        uint64_t requestedBytes,
        bool allowed);

    // Push an AllocatorFallback event.
    void LogAllocatorFallback(const char* path, const char* reason);

    // Push a PressureTransition event.
    void LogPressureTransition(const char* fromLevel, const char* toLevel);

    // Push a FailClosed event.
    void LogFailClosed(const char* reason);

    // Push a LowAppLimitWarning event.
    void LogLowAppLimitWarning(uint64_t reportedLimitBytes);

    // Push a StartupBudgetSample event.
    void LogStartupBudgetSample(uint64_t usageBytes, uint64_t limitBytes);

    // Drains up to batchSize events from the queue and appends a JSON array to outBody.
    // Returns number of events drained. Non-blocking; returns 0 if queue empty or disabled.
    // The caller owns transport (HTTP POST, file write, etc.) — this module does NO I/O.
    size_t DrainBatch(std::string& outBody, size_t batchSize = kBatchSize);

    // Runtime stats (for diagnostics / unit tests).
    struct Stats
    {
        uint64_t pushed = 0;
        uint64_t dropped = 0;
        uint64_t drained = 0;
        uint64_t droppedOnDrain = 0;
    };
    Stats GetStats();

    // Configuration snapshot (for diagnostics / unit tests).
    struct Config
    {
        bool enabled = false;
        std::string host;
        uint16_t port = 0;
        size_t queueCapacity = 0;
        size_t batchSize = 0;
        size_t maxBodyBytes = 0;
        uint32_t connectTimeoutMs = 0;
        uint32_t requestTimeoutMs = 0;
        uint8_t maxRetries = 0;
        uint32_t retryBackoffMs = 0;
    };
    Config GetConfig();

} // namespace NS::Telemetry
