#include "core/telemetry_logger.h"

#include <atomic>
#include <mutex>
#include <string>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <array>
#include <vector>

namespace NS::Telemetry
{

// ---- Internal event representation ----
struct Event
{
    EventType type;
    char level[16] = {};
    char fromLevel[16] = {};
    char toLevel[16] = {};
    char path[32] = {};
    char reason[64] = {};
    uint64_t usageBytes = 0;
    uint64_t limitBytes = 0;
    uint64_t requestedBytes = 0;
    bool allowed = false;
    uint64_t timestamp = 0;
};

// ---- Configuration state ----
struct ConfigState
{
    std::atomic<bool> enabled{false};
    std::string host;
    uint16_t port = kDefaultPort;
} g_config;

// ---- Queue ----
using Queue = std::array<Event, kQueueCapacity>;
static Queue g_queueStorage;
static std::atomic<size_t> g_queueHead{0};
static std::atomic<size_t> g_queueTail{0};
static std::mutex g_queueMutex;

// ---- Stats ----
struct StatsCounters
{
    std::atomic<uint64_t> pushed{0};
    std::atomic<uint64_t> dropped{0};
    std::atomic<uint64_t> drained{0};
    std::atomic<uint64_t> droppedOnDrain{0};
} g_stats;

// ---- Helpers ----
inline uint64_t NowSec()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

inline bool TryEnqueue(const Event& ev)
{
    // A failed try-lock drops the event rather than blocking an allocation path.
    std::unique_lock<std::mutex> lock(g_queueMutex, std::try_to_lock);
    if (!lock.owns_lock())
    {
        g_stats.dropped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    const size_t head = g_queueHead.load(std::memory_order_relaxed);
    const size_t tail = g_queueTail.load(std::memory_order_relaxed);
    if (head - tail >= kQueueCapacity)
    {
        g_stats.dropped.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    g_queueStorage[head % kQueueCapacity] = ev;
    g_queueHead.store(head + 1, std::memory_order_release);
    g_stats.pushed.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// ---- Event -> JSON ----
static std::string EventToJson(const Event& ev)
{
    char buf[512];
    int n = 0;
    switch (ev.type)
    {
        case EventType::GuardDecision:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.guard.decision\",\"level\":\"%s\",\"usage_mb\":%llu,\"limit_mb\":%llu,\"requested_bytes\":%llu,\"allowed\":%s}",
                static_cast<unsigned long long>(ev.timestamp),
                ev.level,
                static_cast<unsigned long long>(ev.usageBytes / 1024 / 1024),
                static_cast<unsigned long long>(ev.limitBytes / 1024 / 1024),
                static_cast<unsigned long long>(ev.requestedBytes),
                ev.allowed ? "true" : "false");
            break;
        case EventType::AllocatorFallback:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.allocator.fallback\",\"path\":\"%s\",\"reason\":\"%s\"}",
                static_cast<unsigned long long>(ev.timestamp),
                ev.path,
                ev.reason);
            break;
        case EventType::PressureTransition:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.guard.pressure_transition\",\"from\":\"%s\",\"to\":\"%s\"}",
                static_cast<unsigned long long>(ev.timestamp),
                ev.fromLevel,
                ev.toLevel);
            break;
        case EventType::FailClosed:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.guard.fail_closed\",\"reason\":\"%s\"}",
                static_cast<unsigned long long>(ev.timestamp),
                ev.reason);
            break;
        case EventType::LowAppLimitWarning:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.guard.low_app_limit_warning\",\"limit_mb\":%llu}",
                static_cast<unsigned long long>(ev.timestamp),
                static_cast<unsigned long long>(ev.limitBytes / 1024 / 1024));
            break;
        case EventType::StartupBudgetSample:
            n = snprintf(buf, sizeof(buf),
                "{\"ts\":%llu,\"event\":\"memory.guard.startup_budget_sample\",\"usage_mb\":%llu,\"limit_mb\":%llu}",
                static_cast<unsigned long long>(ev.timestamp),
                static_cast<unsigned long long>(ev.usageBytes / 1024 / 1024),
                static_cast<unsigned long long>(ev.limitBytes / 1024 / 1024));
            break;
    }
    return (n > 0 && static_cast<size_t>(n) < sizeof(buf)) ? std::string(buf, n) : std::string{};
}

// ---- Public API ----
bool Initialise(bool enabled, std::string_view host, uint16_t port)
{
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        g_queueHead.store(0, std::memory_order_relaxed);
        g_queueTail.store(0, std::memory_order_relaxed);
    }
    g_stats.pushed.store(0, std::memory_order_relaxed);
    g_stats.dropped.store(0, std::memory_order_relaxed);
    g_stats.drained.store(0, std::memory_order_relaxed);
    g_stats.droppedOnDrain.store(0, std::memory_order_relaxed);
    g_config.host = host.empty() ? std::string(kDefaultHost) : std::string(host);
    g_config.port = (port == 0) ? kDefaultPort : port;
    g_config.enabled.store(enabled, std::memory_order_release);
    return true;
}

void Shutdown()
{
    g_config.enabled.store(false, std::memory_order_release);
}

bool IsEnabled()
{
    return g_config.enabled.load();
}

void LogGuardDecision(const char* levelStr, uint64_t usageBytes, uint64_t limitBytes, uint64_t requestedBytes, bool allowed)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::GuardDecision;
    ev.timestamp = NowSec();
    if (levelStr) strncpy(ev.level, levelStr, sizeof(ev.level) - 1);
    ev.usageBytes = usageBytes;
    ev.limitBytes = limitBytes;
    ev.requestedBytes = requestedBytes;
    ev.allowed = allowed;
    TryEnqueue(ev);
}

void LogAllocatorFallback(const char* path, const char* reason)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::AllocatorFallback;
    ev.timestamp = NowSec();
    if (path) strncpy(ev.path, path, sizeof(ev.path) - 1);
    if (reason) strncpy(ev.reason, reason, sizeof(ev.reason) - 1);
    TryEnqueue(ev);
}

void LogPressureTransition(const char* fromLevel, const char* toLevel)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::PressureTransition;
    ev.timestamp = NowSec();
    if (fromLevel) strncpy(ev.fromLevel, fromLevel, sizeof(ev.fromLevel) - 1);
    if (toLevel) strncpy(ev.toLevel, toLevel, sizeof(ev.toLevel) - 1);
    TryEnqueue(ev);
}

void LogFailClosed(const char* reason)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::FailClosed;
    ev.timestamp = NowSec();
    if (reason) strncpy(ev.reason, reason, sizeof(ev.reason) - 1);
    TryEnqueue(ev);
}

void LogLowAppLimitWarning(uint64_t reportedLimitBytes)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::LowAppLimitWarning;
    ev.timestamp = NowSec();
    ev.limitBytes = reportedLimitBytes;
    TryEnqueue(ev);
}

void LogStartupBudgetSample(uint64_t usageBytes, uint64_t limitBytes)
{
    if (!IsEnabled()) return;
    Event ev{};
    ev.type = EventType::StartupBudgetSample;
    ev.timestamp = NowSec();
    ev.usageBytes = usageBytes;
    ev.limitBytes = limitBytes;
    TryEnqueue(ev);
}

size_t DrainBatch(std::string& outBody, size_t batchSize)
{
    outBody.clear();
    if (!IsEnabled() || batchSize == 0) return 0;

    size_t limit = std::min(batchSize, kBatchSize);
    std::vector<Event> batch;
    batch.reserve(limit);

    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        size_t tail = g_queueTail.load(std::memory_order_relaxed);
        size_t head = g_queueHead.load(std::memory_order_acquire);
        while (tail != head && batch.size() < limit)
        {
            batch.push_back(g_queueStorage[tail % kQueueCapacity]);
            ++tail;
        }
        g_queueTail.store(tail, std::memory_order_release);
    }

    if (batch.empty()) return 0;

    outBody = "[";
    for (size_t i = 0; i < batch.size(); ++i)
    {
        if (i > 0) outBody += ",";
        outBody += EventToJson(batch[i]);
        if (outBody.size() >= kMaxBodyBytes)
        {
            outBody.resize(kMaxBodyBytes - 1);
            outBody += "]";
            g_stats.droppedOnDrain.fetch_add(batch.size() - i - 1, std::memory_order_relaxed);
            batch.resize(i + 1);
            break;
        }
    }
    if (outBody.back() != ']') outBody += "]";

    g_stats.drained.fetch_add(batch.size(), std::memory_order_relaxed);
    return batch.size();
}

Stats GetStats()
{
    return {
        g_stats.pushed.load(),
        g_stats.dropped.load(),
        g_stats.drained.load(),
        g_stats.droppedOnDrain.load()
    };
}

Config GetConfig()
{
    return {
        g_config.enabled.load(),
        g_config.host,
        g_config.port,
        kQueueCapacity,
        kBatchSize,
        kMaxBodyBytes,
        kConnectTimeoutMs,
        kRequestTimeoutMs,
        kMaxRetries,
        kRetryBackoffMs
    };
}

} // namespace NS::Telemetry
