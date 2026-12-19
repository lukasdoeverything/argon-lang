#include "swan/runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <new>
#include <thread>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
struct alignas(std::max_align_t) RuntimeAllocationHeader {
    uint64_t size;
    uint64_t magic;
    SwanRuntimeContext* owner;
};
constexpr uint64_t RuntimeAllocationMagic = UINT64_C(0x5357414E414C4C4F);
struct CleanupEntry { SwanRuntimeCleanup callback; void* data; };
struct CallbackEntry { SwanRuntimeCallback callback; void* data; };

uint64_t defaultClock(void*) {
    using Clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count());
}
template <size_t N>
void copyText(char (&destination)[N], const char* source) {
    if (!source) source = "";
    std::strncpy(destination, source, N - 1);
    destination[N - 1] = '\0';
}

}

namespace {
thread_local SwanRuntimeContext* currentRuntimeContext = nullptr;
thread_local uint64_t currentRuntimeGeneration = 0;
thread_local SwanRuntimeContext* generatedMainOwnedContext = nullptr;
thread_local uint64_t generatedMainOwnedGeneration = 0;

struct ContextRegistry {
    std::mutex mutex;
    std::unordered_map<SwanRuntimeContext*, uint64_t> live;
    std::atomic<uint64_t> nextGeneration{1};
};

ContextRegistry& contextRegistry() {
    // Function-local initialization avoids cross-translation-unit static
    // initialization order dependencies in statically linked executables.
    static ContextRegistry registry;
    return registry;
}

uint64_t generationFor(SwanRuntimeContext* context) {
    if (!context) return 0;
    auto& registry = contextRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto found = registry.live.find(context);
    return found == registry.live.end() ? 0 : found->second;
}

bool isLiveGeneration(SwanRuntimeContext* context, uint64_t generation) {
    if (!context || !generation) return false;
    auto& registry = contextRegistry();
    std::lock_guard<std::mutex> lock(registry.mutex);
    const auto found = registry.live.find(context);
    return found != registry.live.end() && found->second == generation;
}

bool isCapabilityWhitespace(char value) {
    return value == ' ' || value == '\t' || value == '\r' ||
           value == '\n' || value == '\f' || value == '\v';
}

uint64_t runtimeCapabilitiesFromEnvironment() {
    const char* configured = std::getenv("SWAN_RUNTIME_CAPABILITIES");
    if (!configured) return 0;
    const std::string_view input(configured);
    uint64_t capabilities = 0;
    std::size_t start = 0;
    while (start <= input.size()) {
        const std::size_t end = input.find(',', start);
        std::string_view token = input.substr(
            start, end == std::string_view::npos ? input.size() - start : end - start);
        while (!token.empty() && isCapabilityWhitespace(token.front()))
            token.remove_prefix(1);
        while (!token.empty() && isCapabilityWhitespace(token.back()))
            token.remove_suffix(1);
        if (token == "filesystem") capabilities |= SWAN_CAPABILITY_FILESYSTEM;
        else if (token == "network") capabilities |= SWAN_CAPABILITY_NETWORK;
        else if (token == "environment") capabilities |= SWAN_CAPABILITY_ENVIRONMENT;
        else if (token == "process") capabilities |= SWAN_CAPABILITY_PROCESS;
        else if (token == "ui") capabilities |= SWAN_CAPABILITY_UI;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return capabilities;
}
}

struct SwanRuntimeContext {
    SwanRuntimeConfig config{};
    uint64_t generation{0};
    std::thread::id owner;
    std::atomic<bool> cancelled{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> destroying{false};
    std::atomic<uint64_t> steps{0};
    std::atomic<uint64_t> reserved{0};
    std::atomic<uint64_t> peakReserved{0};
    std::atomic<uint64_t> callbacksRejected{0};
    std::atomic<uint64_t> callbacksExecuted{0};
    std::atomic<uint64_t> errors{0};
    std::atomic<uint64_t> logsEmitted{0};
    std::atomic<uint64_t> logsDropped{0};
    std::atomic<uint64_t> traceId{0};
    std::atomic<uint64_t> spanId{0};
    std::atomic<uint64_t> frameCount{0};
    std::atomic<uint64_t> lastFrameNs{0};
    std::atomic<uint64_t> peakFrameNs{0};
    std::atomic<uint64_t> randomState{0};
    uint64_t startedAt{0};
    mutable std::mutex mutex;
    std::condition_variable pauseChanged;
    std::condition_variable safepointsDrained;
    uint64_t activeSafepoints{0};
    uint64_t activeTasks{0};
    std::unordered_map<std::thread::id, uint64_t> activeTaskThreads;
    std::unordered_map<std::thread::id, uint64_t> activeSafepointThreads;
    bool paused{false};
    SwanRuntimeDebugHook debugHook{nullptr};
    void* debugUserData{nullptr};
    std::vector<CleanupEntry> cleanups;
    std::unordered_set<void*> allocations;
    std::deque<CallbackEntry> callbacks;
    std::unordered_map<std::thread::id, std::vector<SwanRuntimeFrame>> frames;
    SwanRuntimeError error{};
    SwanRuntimeLogHandler logHandler{nullptr};
    void* logUserData{nullptr};

    uint64_t now() const {
        return (config.clock ? config.clock : defaultClock)(config.clock_user_data);
    }
};




namespace {
void updatePeak(std::atomic<uint64_t>& peak, uint64_t value) {
    uint64_t current = peak.load(std::memory_order_relaxed);
    while (current < value && !peak.compare_exchange_weak(
        current, value, std::memory_order_relaxed, std::memory_order_relaxed)) {}
}

void setError(SwanRuntimeContext* context, int32_t kind, const char* message,
              uint32_t line, uint32_t column) {
    if (!context || kind == SWAN_RUNTIME_ERROR_NONE) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    // Preserve the first failure until the host explicitly clears it. In
    // particular, a later cancellation poll must not hide the timeout cause.
    if (context->error.kind != SWAN_RUNTIME_ERROR_NONE) return;
    context->error = {};
    context->error.kind = kind;
    context->error.line = line;
    context->error.column = column;
    copyText(context->error.message, message);
    const auto found = context->frames.find(std::this_thread::get_id());
    if (found != context->frames.end()) {
        const auto& stack = found->second;
        const size_t count = std::min(stack.size(), size_t{32});
        context->error.frame_count = static_cast<uint32_t>(count);
        for (size_t i = 0; i < count; ++i)
            context->error.frames[i] = stack[stack.size() - count + i];
    }
    context->errors.fetch_add(1, std::memory_order_relaxed);
    context->failed.store(true, std::memory_order_release);
}

struct RuntimeTaskGuard {
    explicit RuntimeTaskGuard(SwanRuntimeContext* value) : context(value) {
        active = context && swan_runtime_task_enter(context);
    }
    ~RuntimeTaskGuard() {
        if (active) swan_runtime_task_leave(context);
    }
    SwanRuntimeContext* context;
    bool active{false};
};
}

extern "C" SwanRuntimeContext* swan_runtime_create(const SwanRuntimeConfig* config) {
    auto* context = new (std::nothrow) SwanRuntimeContext();
    if (!context) return nullptr;
    if (config) context->config = *config;
    if (context->config.max_pending_callbacks == 0)
        context->config.max_pending_callbacks = 1024;
    context->owner = std::this_thread::get_id();
    context->startedAt = context->now();
    context->traceId.store(context->config.trace_id, std::memory_order_relaxed);
    context->spanId.store(context->config.span_id, std::memory_order_relaxed);
    context->randomState.store(context->config.random_seed ?
        context->config.random_seed : UINT64_C(0x9e3779b97f4a7c15),
        std::memory_order_relaxed);
    auto& registry = contextRegistry();
    context->generation = registry.nextGeneration.fetch_add(1, std::memory_order_relaxed);
    if (!context->generation)
        context->generation = registry.nextGeneration.fetch_add(1, std::memory_order_relaxed);
    try {
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.live.emplace(context, context->generation);
    } catch (...) {
        delete context;
        return nullptr;
    }
    return context;
}

extern "C" void swan_runtime_destroy(SwanRuntimeContext* context) {
    if (!context) return;
    {
        // Registry-before-context is the global lock order used by task
        // registration too. This validates the raw pointer before dereference
        // and serializes concurrent destroy calls, including delayed callers.
        auto& registry = contextRegistry();
        std::lock_guard<std::mutex> registryLock(registry.mutex);
        if (registry.live.find(context) == registry.live.end()) return;
        std::lock_guard<std::mutex> contextLock(context->mutex);
        const auto currentThread = std::this_thread::get_id();
        const auto currentTasks = context->activeTaskThreads.find(currentThread);
        const auto currentSafepoints =
            context->activeSafepointThreads.find(currentThread);
        const bool insideTask = currentTasks != context->activeTaskThreads.end() &&
                                currentTasks->second != 0;
        const bool insideSafepoint =
            currentSafepoints != context->activeSafepointThreads.end() &&
            currentSafepoints->second != 0;
        if (insideTask || insideSafepoint) {
            // Record under the lifetime lock: reporting after unlock could
            // race another thread completing teardown and freeing the context.
            if (context->error.kind == SWAN_RUNTIME_ERROR_NONE) {
                context->error = {};
                context->error.kind = SWAN_RUNTIME_ERROR_HOST;
                copyText(context->error.message, insideTask
                    ? "Runtime context cannot be destroyed from its active task"
                    : "Runtime context cannot be destroyed from its active safepoint");
                context->errors.fetch_add(1, std::memory_order_relaxed);
                context->failed.store(true, std::memory_order_release);
            }
            return;
        }
        bool expectedDestroying = false;
        if (!context->destroying.compare_exchange_strong(
                expectedDestroying, true, std::memory_order_acq_rel,
                std::memory_order_acquire)) return;
    }
    if (currentRuntimeContext == context) {
        currentRuntimeContext = nullptr;
        currentRuntimeGeneration = 0;
    }
    if (generatedMainOwnedContext == context) {
        generatedMainOwnedContext = nullptr;
        generatedMainOwnedGeneration = 0;
    }
    context->cancelled.store(true, std::memory_order_release);
    context->pauseChanged.notify_all();
    std::vector<CleanupEntry> cleanups;
    {
        std::unique_lock<std::mutex> lock(context->mutex);
        context->paused = false;
        context->pauseChanged.notify_all();
        context->safepointsDrained.wait(lock, [context] {
            return context->activeSafepoints == 0 && context->activeTasks == 0;
        });
        cleanups.swap(context->cleanups);
        context->callbacks.clear();
        context->frames.clear();
    }
    for (auto it = cleanups.rbegin(); it != cleanups.rend(); ++it) {
        try { if (it->callback) it->callback(it->data); }
        catch (...) { /* Teardown must continue even if a host finalizer fails. */ }
    }
    std::unordered_set<void*> allocations;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        allocations.swap(context->allocations);
    }
    for (void* allocation : allocations) {
        auto* header = static_cast<RuntimeAllocationHeader*>(allocation) - 1;
        header->magic = 0;
        std::free(header);
    }
    {
        auto& registry = contextRegistry();
        std::lock_guard<std::mutex> lock(registry.mutex);
        registry.live.erase(context);
    }
    delete context;
}

extern "C" SwanRuntimeContext* swan_runtime_set_current(SwanRuntimeContext* context) {
    SwanRuntimeContext* previous = swan_runtime_current();
    const uint64_t generation = generationFor(context);
    currentRuntimeContext = generation ? context : nullptr;
    currentRuntimeGeneration = generation;
    return previous;
}

extern "C" SwanRuntimeContext* swan_runtime_current(void) {
    if (!currentRuntimeContext) return nullptr;
    if (!isLiveGeneration(currentRuntimeContext, currentRuntimeGeneration)) {
        currentRuntimeContext = nullptr;
        currentRuntimeGeneration = 0;
        return nullptr;
    }
    return currentRuntimeContext;
}

extern "C" int32_t swan_runtime_generated_enter(SwanRuntimeContext* context,
    const char* functionName, const char* fileName, uint32_t line, uint32_t column) {
    if (!context) return 1;
    if (!swan_runtime_task_enter(context)) return 0;
    if (!swan_runtime_enter_frame(context, functionName, fileName, line, column)) {
        swan_runtime_task_leave(context);
        return 0;
    }
    return 1;
}

extern "C" void swan_runtime_generated_leave(SwanRuntimeContext* context) {
    if (!context) return;
    swan_runtime_leave_frame(context);
    swan_runtime_task_leave(context);
}

extern "C" int32_t swan_runtime_generated_update_frame_location(
    SwanRuntimeContext* context, const char* fileName,
    uint32_t line, uint32_t column) {
    if (!context) return 1;
    return swan_runtime_update_frame_location(context, fileName, line, column);
}

extern "C" int32_t swan_runtime_generated_safepoint(SwanRuntimeContext* context) {
    if (!context) return 1;
    return swan_runtime_safepoint(context);
}

extern "C" int32_t swan_runtime_generated_consume_steps(
    SwanRuntimeContext* context, uint64_t steps) {
    if (!context) return 1;
    return swan_runtime_consume_steps(context, steps);
}

extern "C" SwanRuntimeContext* swan_runtime_generated_main_enter_with_capabilities(
    uint64_t capabilities) {
    if (SwanRuntimeContext* current = swan_runtime_current()) return current;
    if (generatedMainOwnedContext &&
        isLiveGeneration(generatedMainOwnedContext, generatedMainOwnedGeneration)) {
        currentRuntimeContext = generatedMainOwnedContext;
        currentRuntimeGeneration = generatedMainOwnedGeneration;
        return generatedMainOwnedContext;
    }
    generatedMainOwnedContext = nullptr;
    generatedMainOwnedGeneration = 0;
    SwanRuntimeConfig config{};
    // Environment grants are supplied by the host launcher. An unset or
    // empty variable preserves the runtime's default-deny capability policy.
    config.capabilities = capabilities | runtimeCapabilitiesFromEnvironment();
    generatedMainOwnedContext = swan_runtime_create(&config);
    if (generatedMainOwnedContext) {
        generatedMainOwnedGeneration = generationFor(generatedMainOwnedContext);
        currentRuntimeContext = generatedMainOwnedContext;
        currentRuntimeGeneration = generatedMainOwnedGeneration;
    }
    return generatedMainOwnedContext;
}

extern "C" SwanRuntimeContext* swan_runtime_generated_main_enter(void) {
    return swan_runtime_generated_main_enter_with_capabilities(0);
}

extern "C" void swan_runtime_generated_main_leave(SwanRuntimeContext* context) {
    if (!context || generatedMainOwnedContext != context ||
        !isLiveGeneration(context, generatedMainOwnedGeneration)) return;
    if (currentRuntimeContext == context) {
        currentRuntimeContext = nullptr;
        currentRuntimeGeneration = 0;
    }
    generatedMainOwnedContext = nullptr;
    generatedMainOwnedGeneration = 0;
    swan_runtime_destroy(context);
}

extern "C" int32_t swan_runtime_add_cleanup(SwanRuntimeContext* context,
                                               SwanRuntimeCleanup cleanup, void* userData) {
    if (!context || !cleanup) return 0;
    auto& registry = contextRegistry();
    std::lock_guard<std::mutex> registryLock(registry.mutex);
    if (registry.live.find(context) == registry.live.end()) return 0;
    std::lock_guard<std::mutex> contextLock(context->mutex);
    if (context->destroying.load(std::memory_order_acquire)) return 0;
    try {
        context->cleanups.push_back({cleanup, userData});
        return 1;
    } catch (...) {
        if (context->error.kind == SWAN_RUNTIME_ERROR_NONE) {
            context->error = {};
            context->error.kind = SWAN_RUNTIME_ERROR_HOST;
            copyText(context->error.message, "Unable to register cleanup callback");
            context->errors.fetch_add(1, std::memory_order_relaxed);
            context->failed.store(true, std::memory_order_release);
        }
        return 0;
    }
}

extern "C" int32_t swan_runtime_task_enter(SwanRuntimeContext* context) {
    if (!context) return 0;
    bool registered = false;
    {
        // Validate liveness while holding the registry lock, then acquire the
        // context lock in the same order as destroy. A successful registration
        // is visible before teardown can mark the context as destroying.
        auto& registry = contextRegistry();
        std::lock_guard<std::mutex> registryLock(registry.mutex);
        if (registry.live.find(context) == registry.live.end()) return 0;
        std::lock_guard<std::mutex> contextLock(context->mutex);
        if (context->destroying.load(std::memory_order_acquire) ||
            context->cancelled.load(std::memory_order_acquire) ||
            context->activeTasks == std::numeric_limits<uint64_t>::max()) return 0;
        try {
            auto& threadTasks = context->activeTaskThreads[std::this_thread::get_id()];
            if (threadTasks == std::numeric_limits<uint64_t>::max()) return 0;
            ++threadTasks;
            ++context->activeTasks;
            registered = true;
        } catch (...) {
            // Record the failure while both lifetime locks still protect the
            // context; reporting after unlock could race final destruction.
            if (context->error.kind == SWAN_RUNTIME_ERROR_NONE) {
                context->error = {};
                context->error.kind = SWAN_RUNTIME_ERROR_HOST;
                copyText(context->error.message,
                         "Unable to register runtime task lifetime");
                context->errors.fetch_add(1, std::memory_order_relaxed);
                context->failed.store(true, std::memory_order_release);
            }
        }
    }
    if (!registered) return 0;
    return 1;
}

extern "C" void swan_runtime_task_leave(SwanRuntimeContext* context) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    const auto found = context->activeTaskThreads.find(std::this_thread::get_id());
    if (found == context->activeTaskThreads.end() || found->second == 0) return;
    if (--found->second == 0) context->activeTaskThreads.erase(found);
    if (context->activeTasks == 0) return;
    if (--context->activeTasks == 0 && context->activeSafepoints == 0)
        context->safepointsDrained.notify_all();
}

extern "C" void swan_runtime_cancel(SwanRuntimeContext* context) {
    if (!context) return;
    context->cancelled.store(true, std::memory_order_release);
    context->pauseChanged.notify_all();
}
extern "C" int32_t swan_runtime_is_cancelled(SwanRuntimeContext* context) {
    return context && context->cancelled.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" void swan_runtime_request_pause(SwanRuntimeContext* context) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    context->paused = true;
}

extern "C" void swan_runtime_resume(SwanRuntimeContext* context) {
    if (!context) return;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        context->paused = false;
    }
    context->pauseChanged.notify_all();
}

extern "C" void swan_runtime_set_debugger_hook(SwanRuntimeContext* context,
    SwanRuntimeDebugHook hook, void* userData) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    context->debugHook = hook;
    context->debugUserData = userData;
}

extern "C" int32_t swan_runtime_safepoint(SwanRuntimeContext* context) {
    if (!context) return 0;
    const auto currentThread = std::this_thread::get_id();
    {
        // Register the safepoint under the same registry-before-context lock
        // order as task entry and destruction. This protects even direct host
        // safepoint calls from teardown racing their first context access.
        auto& registry = contextRegistry();
        std::lock_guard<std::mutex> registryLock(registry.mutex);
        if (registry.live.find(context) == registry.live.end()) return 0;
        std::lock_guard<std::mutex> contextLock(context->mutex);
        if (context->destroying.load(std::memory_order_acquire) ||
            context->activeSafepoints == std::numeric_limits<uint64_t>::max()) return 0;
        try {
            auto& threadSafepoints = context->activeSafepointThreads[currentThread];
            if (threadSafepoints == std::numeric_limits<uint64_t>::max()) return 0;
            ++threadSafepoints;
            ++context->activeSafepoints;
        } catch (...) {
            if (context->error.kind == SWAN_RUNTIME_ERROR_NONE) {
                context->error = {};
                context->error.kind = SWAN_RUNTIME_ERROR_HOST;
                copyText(context->error.message,
                         "Unable to register runtime safepoint lifetime");
                context->errors.fetch_add(1, std::memory_order_relaxed);
                context->failed.store(true, std::memory_order_release);
            }
            return 0;
        }
    }
    struct SafepointGuard {
        SwanRuntimeContext* context;
        std::thread::id thread;
        ~SafepointGuard() {
            std::lock_guard<std::mutex> lock(context->mutex);
            const auto found = context->activeSafepointThreads.find(thread);
            if (found != context->activeSafepointThreads.end()) {
                if (--found->second == 0)
                    context->activeSafepointThreads.erase(found);
            }
            if (context->activeSafepoints && --context->activeSafepoints == 0)
                context->safepointsDrained.notify_all();
        }
    } guard{context, currentThread};
    if (!swan_runtime_check(context)) return 0;
    SwanRuntimeDebugHook hook = nullptr;
    void* userData = nullptr;
    SwanRuntimeFrame frame{};
    bool hasFrame = false;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        hook = context->debugHook;
        userData = context->debugUserData;
        const auto found = context->frames.find(std::this_thread::get_id());
        if (found != context->frames.end() && !found->second.empty()) {
            frame = found->second.back();
            hasFrame = true;
        }
    }
    if (hook) {
        try { hook(userData, hasFrame ? &frame : nullptr); }
        catch (...) {
            setError(context, SWAN_RUNTIME_ERROR_HOST, "Debugger hook threw an exception", 0, 0);
            return 0;
        }
    }
    std::unique_lock<std::mutex> lock(context->mutex);
    while (context->paused && !context->cancelled.load(std::memory_order_acquire)) {
        context->pauseChanged.wait_for(lock, std::chrono::milliseconds(1));
        lock.unlock();
        if (!swan_runtime_check(context)) return 0;
        lock.lock();
    }
    lock.unlock();
    return swan_runtime_check(context);
}

extern "C" void swan_runtime_record_frame(SwanRuntimeContext* context, uint64_t duration) {
    if (!context) return;
    context->frameCount.fetch_add(1, std::memory_order_relaxed);
    context->lastFrameNs.store(duration, std::memory_order_relaxed);
    updatePeak(context->peakFrameNs, duration);
}

extern "C" int32_t swan_runtime_check(SwanRuntimeContext* context) {
    if (!context) return 0;
    // A structured failure is sticky until explicitly cleared. Generated C
    // and LLVM code both poll this fast atomic at safepoints and step guards.
    if (context->failed.load(std::memory_order_acquire)) return 0;
    if (context->cancelled.load(std::memory_order_acquire)) {
        setError(context, SWAN_RUNTIME_ERROR_CANCELLED, "Execution cancelled", 0, 0);
        return 0;
    }
    const uint64_t currentTime = context->now();
    if (context->config.timeout_ns && currentTime >= context->startedAt &&
        currentTime - context->startedAt >= context->config.timeout_ns) {
        context->cancelled.store(true, std::memory_order_release);
        setError(context, SWAN_RUNTIME_ERROR_TIMEOUT, "Execution deadline exceeded", 0, 0);
        return 0;
    }
    return 1;
}

extern "C" int32_t swan_runtime_consume_steps(SwanRuntimeContext* context, uint64_t amount) {
    if (!context) return 0;

    // Generated code already polls the full runtime state at each basic-block
    // safepoint. In the common unlimited-execution configuration, instruction
    // accounting only needs to observe sticky failure/cancellation flags here;
    // calling swan_runtime_check for every IR instruction also reads the clock
    // and repeats timeout bookkeeping on the loop's hottest path.
    if (context->config.max_steps == 0 && context->config.timeout_ns == 0) {
        if (context->failed.load(std::memory_order_acquire) ||
            context->cancelled.load(std::memory_order_acquire))
            return 0;
        uint64_t current = context->steps.load(std::memory_order_relaxed);
        for (;;) {
            const uint64_t next = amount > std::numeric_limits<uint64_t>::max() - current
                ? std::numeric_limits<uint64_t>::max() : current + amount;
            if (context->steps.compare_exchange_weak(current, next,
                std::memory_order_relaxed, std::memory_order_relaxed)) return 1;
        }
    }

    if (!swan_runtime_check(context)) return 0;
    if (!context->config.max_steps) {
        uint64_t current = context->steps.load(std::memory_order_relaxed);
        for (;;) {
            const uint64_t next = amount > std::numeric_limits<uint64_t>::max() - current
                ? std::numeric_limits<uint64_t>::max() : current + amount;
            if (context->steps.compare_exchange_weak(current, next,
                std::memory_order_relaxed, std::memory_order_relaxed)) return 1;
        }
    }
    uint64_t current = context->steps.load(std::memory_order_relaxed);
    for (;;) {
        if (amount > context->config.max_steps - std::min(current, context->config.max_steps)) {
            setError(context, SWAN_RUNTIME_ERROR_STEP_LIMIT, "Instruction budget exhausted", 0, 0);
            return 0;
        }
        if (context->steps.compare_exchange_weak(current, current + amount,
            std::memory_order_relaxed, std::memory_order_relaxed)) return 1;
    }
}

extern "C" int32_t swan_runtime_enter_frame(SwanRuntimeContext* context,
    const char* functionName, const char* fileName, uint32_t line, uint32_t column) {
    if (!context || !swan_runtime_check(context)) return 0;
    try {
        bool exceeded = false;
        {
            std::lock_guard<std::mutex> lock(context->mutex);
            auto& stack = context->frames[std::this_thread::get_id()];
            exceeded = context->config.max_stack_depth &&
                       stack.size() >= context->config.max_stack_depth;
            if (!exceeded) {
                SwanRuntimeFrame frame{};
                copyText(frame.function_name, functionName);
                copyText(frame.file_name, fileName);
                frame.line = line;
                frame.column = column;
                stack.push_back(frame);
            }
        }
        if (exceeded) {
            setError(context, SWAN_RUNTIME_ERROR_STACK_LIMIT,
                     "Maximum call depth exceeded", line, column);
            return 0;
        }
        return 1;
    } catch (...) {
        setError(context, SWAN_RUNTIME_ERROR_HOST, "Unable to record call frame", line, column);
        return 0;
    }
}

extern "C" int32_t swan_runtime_update_frame_location(
    SwanRuntimeContext* context, const char* fileName,
    uint32_t line, uint32_t column) {
    if (!context || !swan_runtime_check(context)) return 0;
    bool updated = false;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        auto found = context->frames.find(std::this_thread::get_id());
        if (found != context->frames.end() && !found->second.empty()) {
            SwanRuntimeFrame& frame = found->second.back();
            if (fileName && fileName[0] != '\0')
                copyText(frame.file_name, fileName);
            // Compiler-generated synthetic instructions may have no source
            // span. Preserve the last known location rather than erasing it.
            if (line != 0 || column != 0) {
                frame.line = line;
                frame.column = column;
            }
            updated = true;
        }
    }
    if (!updated) {
        setError(context, SWAN_RUNTIME_ERROR_HOST,
                 "Runtime source location update requires an active frame",
                 line, column);
        return 0;
    }
    return 1;
}

extern "C" void swan_runtime_leave_frame(SwanRuntimeContext* context) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    auto found = context->frames.find(std::this_thread::get_id());
    if (found == context->frames.end() || found->second.empty()) return;
    found->second.pop_back();
    if (found->second.empty()) context->frames.erase(found);
}

extern "C" void swan_runtime_set_error(SwanRuntimeContext* context, int32_t kind,
    const char* message, uint32_t line, uint32_t column) {
    setError(context, kind, message, line, column);
}
extern "C" int32_t swan_runtime_get_error(SwanRuntimeContext* context, SwanRuntimeError* output) {
    if (!context || !output) return 0;
    std::lock_guard<std::mutex> lock(context->mutex);
    *output = context->error;
    return output->kind != SWAN_RUNTIME_ERROR_NONE;
}
extern "C" void swan_runtime_clear_error(SwanRuntimeContext* context) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    context->error = {};
    context->failed.store(false, std::memory_order_release);
}

extern "C" void* swan_runtime_alloc(SwanRuntimeContext* context, uint64_t bytes) {
    if (!context || !swan_runtime_task_enter(context)) return nullptr;
    if (bytes > static_cast<uint64_t>(
            std::numeric_limits<size_t>::max() - sizeof(RuntimeAllocationHeader))) {
        setError(context, SWAN_RUNTIME_ERROR_MEMORY_LIMIT,
                 "Runtime allocation size overflow", 0, 0);
        swan_runtime_task_leave(context);
        return nullptr;
    }
    void* result = nullptr;
    const size_t total = sizeof(RuntimeAllocationHeader) + static_cast<size_t>(bytes);
    const uint64_t allocationCharge = static_cast<uint64_t>(total);
    if (swan_runtime_reserve_memory(context, allocationCharge)) {
        auto* header = static_cast<RuntimeAllocationHeader*>(std::malloc(total));
        if (!header) {
            swan_runtime_release_memory(context, allocationCharge);
            setError(context, SWAN_RUNTIME_ERROR_HOST, "Runtime allocation failed", 0, 0);
        } else {
            header->size = allocationCharge;
            header->magic = RuntimeAllocationMagic;
            header->owner = context;
            result = header + 1;
            bool registered = false;
            try {
                std::lock_guard<std::mutex> lock(context->mutex);
                registered = context->allocations.insert(result).second;
            } catch (...) {
                registered = false;
            }
            if (!registered) {
                header->magic = 0;
                std::free(header);
                swan_runtime_release_memory(context, allocationCharge);
                setError(context, SWAN_RUNTIME_ERROR_HOST,
                         "Unable to register runtime allocation", 0, 0);
                result = nullptr;
            }
        }
    }
    swan_runtime_task_leave(context);
    return result;
}

extern "C" void swan_runtime_free(SwanRuntimeContext* context, void* allocation) {
    if (!context || !allocation || !swan_runtime_task_enter(context)) return;
    bool owned = false;
    bool valid = false;
    uint64_t bytes = 0;
    RuntimeAllocationHeader* header = nullptr;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        const auto found = context->allocations.find(allocation);
        owned = found != context->allocations.end();
        if (owned) {
            // Only derive and inspect the header after registry membership is
            // established. This avoids pointer arithmetic on arbitrary or
            // already-freed caller pointers.
            header = static_cast<RuntimeAllocationHeader*>(allocation) - 1;
            valid = header->magic == RuntimeAllocationMagic && header->owner == context;
            if (valid) {
                bytes = header->size;
                context->allocations.erase(found);
            }
        }
    }
    if (!owned || !valid) {
        setError(context, SWAN_RUNTIME_ERROR_HOST,
                 owned ? "Corrupt runtime allocation header"
                       : "Invalid or already freed runtime allocation", 0, 0);
        swan_runtime_task_leave(context);
        return;
    }
    header->magic = 0;
    swan_runtime_release_memory(context, bytes);
    std::free(header);
    swan_runtime_task_leave(context);
}

extern "C" int32_t swan_runtime_reserve_memory(SwanRuntimeContext* context, uint64_t bytes) {
    if (!context || !swan_runtime_check(context)) return 0;
    uint64_t current = context->reserved.load(std::memory_order_relaxed);
    for (;;) {
        if (bytes > std::numeric_limits<uint64_t>::max() - current ||
            (context->config.max_heap_bytes &&
             bytes > context->config.max_heap_bytes - std::min(current, context->config.max_heap_bytes))) {
            setError(context, SWAN_RUNTIME_ERROR_MEMORY_LIMIT, "Runtime heap quota exceeded", 0, 0);
            return 0;
        }
        if (context->reserved.compare_exchange_weak(current, current + bytes,
            std::memory_order_relaxed, std::memory_order_relaxed)) {
            updatePeak(context->peakReserved, current + bytes);
            return 1;
        }
    }
}
extern "C" void swan_runtime_release_memory(SwanRuntimeContext* context, uint64_t bytes) {
    if (!context) return;
    uint64_t current = context->reserved.load(std::memory_order_relaxed);
    for (;;) {
        const uint64_t next = bytes >= current ? 0 : current - bytes;
        if (context->reserved.compare_exchange_weak(current, next,
            std::memory_order_relaxed, std::memory_order_relaxed)) return;
    }
}

extern "C" int32_t swan_runtime_has_capability(SwanRuntimeContext* context, uint64_t capability) {
    constexpr uint64_t knownCapabilities =
        SWAN_CAPABILITY_FILESYSTEM | SWAN_CAPABILITY_NETWORK |
        SWAN_CAPABILITY_ENVIRONMENT | SWAN_CAPABILITY_PROCESS |
        SWAN_CAPABILITY_UI;
    return context && capability && (capability & ~knownCapabilities) == 0 &&
           (context->config.capabilities & capability) == capability;
}
extern "C" int32_t swan_runtime_require_capability(SwanRuntimeContext* context, uint64_t capability) {
    if (swan_runtime_has_capability(context, capability)) return 1;
    setError(context, SWAN_RUNTIME_ERROR_CAPABILITY, "Required host capability was not granted", 0, 0);
    return 0;
}

extern "C" int32_t swan_runtime_enqueue(SwanRuntimeContext* context,
    SwanRuntimeCallback callback, void* userData) {
    if (!context || !callback) return 0;
    RuntimeTaskGuard task(context);
    if (!task.active) return 0;
    try {
        bool full = false;
        {
            std::lock_guard<std::mutex> lock(context->mutex);
            full = context->callbacks.size() >= context->config.max_pending_callbacks;
            if (!full) context->callbacks.push_back({callback, userData});
        }
        if (full) {
            context->callbacksRejected.fetch_add(1, std::memory_order_relaxed);
            setError(context, SWAN_RUNTIME_ERROR_QUEUE_FULL, "Host callback queue is full", 0, 0);
            return 0;
        }
        return 1;
    } catch (...) {
        context->callbacksRejected.fetch_add(1, std::memory_order_relaxed);
        setError(context, SWAN_RUNTIME_ERROR_HOST, "Unable to enqueue host callback", 0, 0);
        return 0;
    }
}

extern "C" uint64_t swan_runtime_drain(SwanRuntimeContext* context, uint64_t maximum) {
    if (!context) return 0;
    RuntimeTaskGuard task(context);
    if (!task.active || context->owner != std::this_thread::get_id()) return 0;
    if (maximum == 0) {
        // Drain only the batch present at entry. Work posted by a callback
        // is deferred to the next frame to prevent an unbounded drain loop.
        std::lock_guard<std::mutex> lock(context->mutex);
        maximum = static_cast<uint64_t>(context->callbacks.size());
    }
    uint64_t count = 0;
    while (count < maximum && swan_runtime_check(context)) {
        CallbackEntry entry{};
        {
            std::lock_guard<std::mutex> lock(context->mutex);
            if (context->callbacks.empty()) break;
            entry = context->callbacks.front();
            context->callbacks.pop_front();
        }
        try {
            entry.callback(entry.data);
        } catch (...) {
            setError(context, SWAN_RUNTIME_ERROR_HOST, "Host callback threw an exception", 0, 0);
        }
        context->callbacksExecuted.fetch_add(1, std::memory_order_relaxed);
        ++count;
    }
    return count;
}

extern "C" void swan_runtime_set_log_handler(SwanRuntimeContext* context,
    SwanRuntimeLogHandler handler, void* userData) {
    if (!context) return;
    std::lock_guard<std::mutex> lock(context->mutex);
    context->logHandler = handler;
    context->logUserData = userData;
}
extern "C" void swan_runtime_set_trace_context(SwanRuntimeContext* context,
    uint64_t traceId, uint64_t spanId) {
    if (!context) return;
    context->traceId.store(traceId, std::memory_order_relaxed);
    context->spanId.store(spanId, std::memory_order_relaxed);
}

extern "C" void swan_runtime_log_at(SwanRuntimeContext* context, int32_t level, const char* message,
    const char* fileName, uint32_t line, uint32_t column) {
    if (!context || !message) return;
    RuntimeTaskGuard task(context);
    if (!task.active) return;
    uint64_t emitted = context->logsEmitted.load(std::memory_order_relaxed);
    for (;;) {
        if (context->config.max_logs_per_run && emitted >= context->config.max_logs_per_run) {
            context->logsDropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        if (context->logsEmitted.compare_exchange_weak(emitted, emitted + 1,
            std::memory_order_relaxed, std::memory_order_relaxed)) break;
    }
    SwanRuntimeLogHandler handler;
    void* userData;
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        handler = context->logHandler;
        userData = context->logUserData;
    }
    const uint64_t traceId = context->traceId.load(std::memory_order_relaxed);
    const uint64_t spanId = context->spanId.load(std::memory_order_relaxed);
    if (handler) {
        try { handler(userData, level, message, context->config.run_id, traceId, spanId,
                       fileName ? fileName : "", line, column); }
        catch (...) { setError(context, SWAN_RUNTIME_ERROR_HOST, "Log handler threw an exception", 0, 0); }
    } else {
        std::fprintf(stderr, "[swan:%llu:%llu:%llu:%d] %s:%u:%u: %s\n",
            static_cast<unsigned long long>(context->config.run_id),
            static_cast<unsigned long long>(traceId),
            static_cast<unsigned long long>(spanId), level,
            fileName ? fileName : "", line, column, message);
    }
}

extern "C" void swan_runtime_log(SwanRuntimeContext* context, int32_t level, const char* message) {
    swan_runtime_log_at(context, level, message, nullptr, 0, 0);
}

extern "C" uint64_t swan_runtime_now_ns(SwanRuntimeContext* context) {
    return context ? context->now() : defaultClock(nullptr);
}
extern "C" uint64_t swan_runtime_random_u64(SwanRuntimeContext* context) {
    if (!context) return 0;
    uint64_t old = context->randomState.load(std::memory_order_relaxed);
    for (;;) {
        uint64_t next = old;
        next ^= next >> 12;
        next ^= next << 25;
        next ^= next >> 27;
        if (context->randomState.compare_exchange_weak(old, next,
            std::memory_order_relaxed, std::memory_order_relaxed))
            return next * UINT64_C(2685821657736338717);
    }
}

extern "C" void swan_runtime_get_metrics(SwanRuntimeContext* context, SwanRuntimeMetrics* output) {
    if (!context || !output) return;
    output->run_id = context->config.run_id;
    output->steps_consumed = context->steps.load(std::memory_order_relaxed);
    output->reserved_heap_bytes = context->reserved.load(std::memory_order_relaxed);
    output->peak_reserved_heap_bytes = context->peakReserved.load(std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(context->mutex);
        output->callbacks_pending = context->callbacks.size();
    }
    output->callbacks_rejected = context->callbacksRejected.load(std::memory_order_relaxed);
    output->callbacks_executed = context->callbacksExecuted.load(std::memory_order_relaxed);
    output->errors = context->errors.load(std::memory_order_relaxed);
    output->started_at_ns = context->startedAt;
    const uint64_t now = context->now();
    output->elapsed_ns = now >= context->startedAt ? now - context->startedAt : 0;
    output->frame_count = context->frameCount.load(std::memory_order_relaxed);
    output->last_frame_ns = context->lastFrameNs.load(std::memory_order_relaxed);
    output->peak_frame_ns = context->peakFrameNs.load(std::memory_order_relaxed);
    output->logs_emitted = context->logsEmitted.load(std::memory_order_relaxed);
    output->logs_dropped = context->logsDropped.load(std::memory_order_relaxed);
}
