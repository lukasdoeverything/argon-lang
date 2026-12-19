#include "swan/runtime.h"

#include <cassert>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <thread>
#include <string>
#include <vector>

namespace {
bool setRuntimeCapabilitiesEnvironment(const char* value) {
#ifdef _WIN32
    return _putenv_s("SWAN_RUNTIME_CAPABILITIES", value ? value : "") == 0;
#else
    return value ? setenv("SWAN_RUNTIME_CAPABILITIES", value, 1) == 0
                 : unsetenv("SWAN_RUNTIME_CAPABILITIES") == 0;
#endif
}

std::vector<int> cleanupOrder;
void cleanup(void* value) { cleanupOrder.push_back(*static_cast<int*>(value)); }
int callbackCount = 0;
int callbackThrows = 0;
SwanRuntimeContext* requeueContext = nullptr;
int requeueCount = 0;
int cleanupThrows = 0;
int reentrantCleanupCalls = 0;
std::atomic<bool> blockingCleanupStarted{false};
std::atomic<bool> finishBlockingCleanup{false};
SwanRuntimeContext* reentrantDestroyContext = nullptr;
SwanRuntimeContext* selfDestroyTaskContext = nullptr;
std::atomic<bool> selfDestroyCallbackReturned{false};
void retainNoop(void*) {}
void releaseNoop(void*) {}
void throwingCleanup(void*) { ++cleanupThrows; throw 1; }
void reentrantDestroyCleanup(void*) {
    ++reentrantCleanupCalls;
    swan_runtime_destroy(reentrantDestroyContext);
}
void blockingCleanup(void*) {
    blockingCleanupStarted.store(true, std::memory_order_release);
    while (!finishBlockingCleanup.load(std::memory_order_acquire))
        std::this_thread::yield();
}
void destroyFromCallback(void*) {
    swan_runtime_destroy(selfDestroyTaskContext);
    selfDestroyCallbackReturned.store(true, std::memory_order_release);
}
void callback(void*) { ++callbackCount; }
void throwingCallback(void*) { ++callbackThrows; throw 1; }
void requeueCallback(void*) {
    ++requeueCount;
    if (requeueCount == 1) assert(swan_runtime_enqueue(requeueContext, requeueCallback, nullptr));
}
uint64_t fakeTime = 100;
uint64_t clock(void*) { return fakeTime; }
uint64_t loggedRun = 0, loggedTrace = 0, loggedSpan = 0;
uint32_t loggedLine = 0, loggedColumn = 0;
std::string loggedFile;
void logHandler(void*, int32_t, const char*, uint64_t run, uint64_t trace, uint64_t span,
                const char* file, uint32_t line, uint32_t column) {
    loggedRun = run; loggedTrace = trace; loggedSpan = span;
    loggedFile = file ? file : ""; loggedLine = line; loggedColumn = column;
}
std::atomic<int> debugCalls{0};
SwanRuntimeContext* selfDestroySafepointContext = nullptr;
std::atomic<bool> directSafepointHookStarted{false};
void debugHook(void*, const SwanRuntimeFrame*) { debugCalls.fetch_add(1); }
void signalDirectSafepointHook(void*, const SwanRuntimeFrame*) {
    directSafepointHookStarted.store(true, std::memory_order_release);
}
void destroyFromDebugHook(void*, const SwanRuntimeFrame*) {
    swan_runtime_destroy(selfDestroySafepointContext);
}
}

int main() {
    // Generated code remains runnable without an embedding runtime context.
    assert(swan_runtime_generated_update_frame_location(nullptr, nullptr, 1, 1));

    // Capability environment parsing trims all ASCII whitespace, accepts
    // known comma-separated grants, and ignores unknown tokens by default.
    const char* previousCapabilities = std::getenv("SWAN_RUNTIME_CAPABILITIES");
    const bool hadPreviousCapabilities = previousCapabilities != nullptr;
    const std::string savedCapabilities =
        previousCapabilities ? previousCapabilities : "";
    assert(setRuntimeCapabilitiesEnvironment("  filesystem,\t\nnetwork, ui ,unknown  "));
    SwanRuntimeContext* environmentCapabilities =
        swan_runtime_generated_main_enter_with_capabilities(0);
    assert(environmentCapabilities);
    assert(swan_runtime_has_capability(environmentCapabilities,
                                       SWAN_CAPABILITY_FILESYSTEM));
    assert(swan_runtime_has_capability(environmentCapabilities,
                                       SWAN_CAPABILITY_NETWORK));
    assert(swan_runtime_has_capability(environmentCapabilities,
                                       SWAN_CAPABILITY_UI));
    assert(!swan_runtime_has_capability(environmentCapabilities,
                                        SWAN_CAPABILITY_ENVIRONMENT));
    assert(!swan_runtime_has_capability(environmentCapabilities,
                                        SWAN_CAPABILITY_PROCESS));
    swan_runtime_generated_main_leave(environmentCapabilities);
    assert(setRuntimeCapabilitiesEnvironment(
        hadPreviousCapabilities ? savedCapabilities.c_str() : nullptr));

    // A context destroyed by another thread invalidates stale thread-local
    // bindings without dereferencing the freed context on the worker.
    SwanRuntimeContext* crossThreadContext = swan_runtime_create(nullptr);
    assert(crossThreadContext);
    std::atomic<bool> contextBound{false};
    std::atomic<bool> inspectBinding{false};
    std::atomic<bool> staleBindingCleared{false};
    std::thread staleBindingWorker([&] {
        assert(swan_runtime_set_current(crossThreadContext) == nullptr);
        contextBound.store(true, std::memory_order_release);
        while (!inspectBinding.load(std::memory_order_acquire))
            std::this_thread::yield();
        staleBindingCleared.store(swan_runtime_current() == nullptr,
                                  std::memory_order_release);
    });
    while (!contextBound.load(std::memory_order_acquire))
        std::this_thread::yield();
    swan_runtime_destroy(crossThreadContext);
    inspectBinding.store(true, std::memory_order_release);
    staleBindingWorker.join();
    assert(staleBindingCleared.load(std::memory_order_acquire));

    // The generated-main owner slot is generation-checked as well, so a
    // worker can safely start a fresh run after another thread tears down
    // its previous run.
    std::atomic<SwanRuntimeContext*> generatedMainToDestroy{nullptr};
    std::atomic<bool> inspectGeneratedMain{false};
    std::atomic<bool> generatedMainRecreated{false};
    std::thread generatedMainWorker([&] {
        SwanRuntimeContext* oldMain = swan_runtime_generated_main_enter();
        assert(oldMain);
        generatedMainToDestroy.store(oldMain, std::memory_order_release);
        while (!inspectGeneratedMain.load(std::memory_order_acquire))
            std::this_thread::yield();
        assert(swan_runtime_current() == nullptr);
        SwanRuntimeContext* replacementMain = swan_runtime_generated_main_enter();
        assert(replacementMain);
        generatedMainRecreated.store(true, std::memory_order_release);
        swan_runtime_generated_main_leave(replacementMain);
    });
    SwanRuntimeContext* oldGeneratedMain = nullptr;
    while (!(oldGeneratedMain =
        generatedMainToDestroy.load(std::memory_order_acquire)))
        std::this_thread::yield();
    swan_runtime_destroy(oldGeneratedMain);
    inspectGeneratedMain.store(true, std::memory_order_release);
    generatedMainWorker.join();
    assert(generatedMainRecreated.load(std::memory_order_acquire));

    // Bounded MPMC channels block producers under pressure and wake on close.
    SwanRuntimeChannel* channel = swan_runtime_channel_create(1);
    assert(channel);
    int firstMessage = 1, secondMessage = 2;
    assert(swan_runtime_channel_send(nullptr, channel, &firstMessage, 0));
    assert(swan_runtime_channel_size(channel) == 1);
    assert(!swan_runtime_channel_send(nullptr, channel, &secondMessage, 1000000));
    void* received = nullptr;
    assert(swan_runtime_channel_receive(nullptr, channel, &received, 0));
    assert(received == &firstMessage);
    assert(!swan_runtime_channel_receive(nullptr, channel, &received, 1000000));

    std::atomic<bool> senderStarted{false};
    std::atomic<bool> senderFinished{false};
    assert(swan_runtime_channel_send(nullptr, channel, &firstMessage, 0));
    std::thread blockedSender([&] {
        senderStarted.store(true);
        senderFinished.store(swan_runtime_channel_send(nullptr, channel, &secondMessage, 0));
    });
    while (!senderStarted.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(!senderFinished.load());
    assert(swan_runtime_channel_receive(nullptr, channel, &received, 0));
    assert(received == &firstMessage);
    blockedSender.join();
    assert(senderFinished.load());
    assert(swan_runtime_channel_receive(nullptr, channel, &received, 0));
    assert(received == &secondMessage);

    std::atomic<bool> receiverStarted{false};
    std::atomic<bool> receiverFinished{false};
    std::thread blockedReceiver([&] {
        receiverStarted.store(true);
        void* ignored = nullptr;
        receiverFinished.store(swan_runtime_channel_receive(nullptr, channel, &ignored, 0));
    });
    while (!receiverStarted.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(!receiverFinished.load());
    swan_runtime_channel_close(channel);
    blockedReceiver.join();
    assert(!receiverFinished.load());
    assert(!swan_runtime_channel_send(nullptr, channel, &firstMessage, 0));
    swan_runtime_channel_destroy(channel);

    // Closing a full channel also wakes blocked producers without consuming
    // the message already buffered.
    SwanRuntimeChannel* fullChannel = swan_runtime_channel_create(1);
    assert(fullChannel);
    assert(swan_runtime_channel_send(nullptr, fullChannel, &firstMessage, 0));
    std::atomic<bool> blockedProducerStopped{false};
    std::thread blockedProducer([&] {
        blockedProducerStopped.store(!swan_runtime_channel_send(
            nullptr, fullChannel, &secondMessage, 0));
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    swan_runtime_channel_close(fullChannel);
    blockedProducer.join();
    assert(blockedProducerStopped.load());
    assert(swan_runtime_channel_receive(nullptr, fullChannel, &received, 0));
    assert(received == &firstMessage);
    swan_runtime_channel_destroy(fullChannel);

    SwanRuntimeConfig config{};
    config.run_id = 42;
    config.trace_id = 11;
    config.span_id = 22;
    config.max_logs_per_run = 1;
    config.max_heap_bytes = 128;
    config.max_steps = 10;
    config.max_stack_depth = 2;
    config.max_pending_callbacks = 2;
    config.capabilities = SWAN_CAPABILITY_UI;
    config.random_seed = 123;
    config.clock = clock;
    SwanRuntimeContext* context = swan_runtime_create(&config);
    assert(context);
    SwanRuntimeError error{};

    assert(swan_runtime_current() == nullptr);
    assert(swan_runtime_set_current(context) == nullptr);
    assert(swan_runtime_current() == context);
    assert(!swan_runtime_alloc(context, UINT64_MAX));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(context);
    assert(!__swan_allocate(UINT64_MAX, nullptr));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(context);
    std::atomic<bool> isolatedBinding{false};
    std::thread bindingWorker([&] {
        isolatedBinding.store(swan_runtime_current() == nullptr);
        assert(swan_runtime_set_current(context) == nullptr);
        assert(swan_runtime_current() == context);
        assert(swan_runtime_set_current(nullptr) == context);
    });
    // The worker's context is created below; use the current context here
    // to validate that bindings are isolated per thread.
    bindingWorker.join();
    assert(isolatedBinding.load());
    assert(swan_runtime_current() == context);
    assert(swan_runtime_set_current(nullptr) == context);
    assert(swan_runtime_current() == nullptr);
    assert(swan_runtime_generated_enter(nullptr, "unbound", nullptr, 1, 1));
    assert(swan_runtime_generated_safepoint(nullptr));
    assert(swan_runtime_generated_consume_steps(nullptr, 1));
    swan_runtime_generated_leave(nullptr);
    SwanRuntimeContext* generatedMain = swan_runtime_generated_main_enter();
    assert(generatedMain && swan_runtime_current() == generatedMain);
    swan_runtime_generated_main_leave(generatedMain);
    assert(swan_runtime_current() == nullptr);
    SwanRuntimeContext* generatedUiMain =
        swan_runtime_generated_main_enter_with_capabilities(SWAN_CAPABILITY_UI);
    assert(generatedUiMain && swan_runtime_has_capability(
        generatedUiMain, SWAN_CAPABILITY_UI));
    swan_runtime_generated_main_leave(generatedUiMain);
    assert(swan_runtime_current() == nullptr);
    SwanRuntimeContext* directlyDestroyedMain = swan_runtime_generated_main_enter();
    assert(directlyDestroyedMain);
    swan_runtime_destroy(directlyDestroyedMain);
    assert(swan_runtime_current() == nullptr);
    SwanRuntimeContext* recreatedMain = swan_runtime_generated_main_enter();
    assert(recreatedMain && swan_runtime_current() == recreatedMain);
    swan_runtime_generated_main_leave(recreatedMain);
    assert(swan_runtime_current() == nullptr);
    assert(swan_runtime_set_current(context) == nullptr);
    assert(swan_runtime_generated_main_enter() == context);
    swan_runtime_generated_main_leave(context);
    assert(swan_runtime_current() == context);
    assert(swan_runtime_set_current(nullptr) == context);

    void* quotaAllocation = swan_runtime_alloc(context, 32);
    assert(quotaAllocation);
    assert(reinterpret_cast<uintptr_t>(quotaAllocation) % alignof(std::max_align_t) == 0);
    assert(!swan_runtime_alloc(context, 80));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(context);
    swan_runtime_free(context, quotaAllocation);
    swan_runtime_free(context, quotaAllocation);
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(context);
    int unrelatedStackValue = 0;
    swan_runtime_free(context, &unrelatedStackValue);
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(context);
    SwanRuntimeContext* foreignContext = swan_runtime_create(nullptr);
    assert(foreignContext);
    void* ownedAllocation = swan_runtime_alloc(context, 8);
    assert(ownedAllocation);
    swan_runtime_free(foreignContext, ownedAllocation);
    assert(swan_runtime_get_error(foreignContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(foreignContext);
    swan_runtime_free(context, ownedAllocation);
    swan_runtime_destroy(foreignContext);

    // Zero-payload runtime allocations still consume their fixed headers and
    // therefore cannot bypass a byte quota with unbounded metadata objects.
    std::vector<void*> zeroRuntimeAllocations;
    while (void* zero = swan_runtime_alloc(context, 0))
        zeroRuntimeAllocations.push_back(zero);
    assert(!zeroRuntimeAllocations.empty());
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(context);
    for (void* zero : zeroRuntimeAllocations) swan_runtime_free(context, zero);

    SwanRuntimeMetrics allocationMetrics{};
    swan_runtime_get_metrics(context, &allocationMetrics);
    assert(allocationMetrics.reserved_heap_bytes == 0);
    assert(allocationMetrics.peak_reserved_heap_bytes > 100 &&
           allocationMetrics.peak_reserved_heap_bytes <= 128);

    // Legacy reference-counted allocations are charged to the bound run.
    // Their quota lease is detached during teardown so a surviving object can
    // still be released safely after its originating context is gone.
    SwanRuntimeConfig managedQuotaConfig{};
    managedQuotaConfig.max_heap_bytes = 96;
    SwanRuntimeContext* managedQuotaContext = swan_runtime_create(&managedQuotaConfig);
    assert(managedQuotaContext);
    swan_runtime_set_current(managedQuotaContext);
    void* managedAllocation = __swan_allocate(48, nullptr);
    assert(managedAllocation);
    SwanRuntimeMetrics managedMetrics{};
    swan_runtime_get_metrics(managedQuotaContext, &managedMetrics);
    assert(managedMetrics.reserved_heap_bytes > 48 &&
           managedMetrics.reserved_heap_bytes <= 96);
    assert(!__swan_allocate(17, nullptr));
    assert(!swan_runtime_check(managedQuotaContext));
    __swan_release(managedAllocation);
    swan_runtime_clear_error(managedQuotaContext);
    swan_runtime_get_metrics(managedQuotaContext, &managedMetrics);
    assert(managedMetrics.reserved_heap_bytes == 0);

    // Zero-sized managed objects still consume object-header quota.
    std::vector<void*> zeroManagedAllocations;
    while (void* zero = __swan_allocate(0, nullptr))
        zeroManagedAllocations.push_back(zero);
    assert(!zeroManagedAllocations.empty());
    assert(swan_runtime_get_error(managedQuotaContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(managedQuotaContext);
    for (void* zero : zeroManagedAllocations) __swan_release(zero);
    swan_runtime_get_metrics(managedQuotaContext, &managedMetrics);
    assert(managedMetrics.reserved_heap_bytes == 0);

    // Repeated allocate/free churn must unregister dead quota leases instead
    // of accumulating one context finalizer per historical allocation.
    for (int i = 0; i < 5000; ++i) {
        void* churned = __swan_allocate(8, nullptr);
        assert(churned);
        __swan_release(churned);
    }
    swan_runtime_get_metrics(managedQuotaContext, &managedMetrics);
    assert(managedMetrics.reserved_heap_bytes == 0);

    void* survivingManagedAllocation = __swan_allocate(48, nullptr);
    assert(survivingManagedAllocation);
    swan_runtime_set_current(nullptr);
    swan_runtime_destroy(managedQuotaContext);
    // Context cleanup releases quota accounting before the object itself.
    __swan_release(survivingManagedAllocation);

    // Array, enum, and task payload buffers are inline and charged as
    // part of their owning managed object, not hidden raw malloc allocations.
    SwanRuntimeConfig aggregateQuotaConfig{};
    aggregateQuotaConfig.max_heap_bytes = 32;
    SwanRuntimeContext* aggregateQuotaContext = swan_runtime_create(&aggregateQuotaConfig);
    assert(aggregateQuotaContext);
    swan_runtime_set_current(aggregateQuotaContext);
    assert(!__swan_array_new(4, sizeof(void*), retainNoop, releaseNoop));
    assert(swan_runtime_get_error(aggregateQuotaContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(aggregateQuotaContext);
    const std::uint64_t enumPayload[4] = {0, 0, 0, 0};
    const std::uint8_t enumManaged[4] = {0, 0, 0, 0};
    assert(!__swan_enum_new(1, 4, enumPayload, enumManaged));
    assert(swan_runtime_get_error(aggregateQuotaContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(aggregateQuotaContext);
    const std::uint8_t taskPayload[64] = {};
    assert(!__swan_task_new(taskPayload, sizeof(taskPayload), nullptr, nullptr));
    assert(swan_runtime_get_error(aggregateQuotaContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_set_current(nullptr);
    swan_runtime_destroy(aggregateQuotaContext);

    // A panic inside a managed run becomes a structured runtime error
    // instead of terminating the host process.
    SwanRuntimeContext* panicContext = swan_runtime_create(nullptr);
    assert(panicContext);
    swan_runtime_set_current(panicContext);
    __swan_panic("controlled panic");
    assert(swan_runtime_get_error(panicContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_PANIC);
    assert(std::string(error.message) == "controlled panic");
    assert(!swan_runtime_check(panicContext));
    assert(!swan_runtime_safepoint(panicContext));
    assert(!swan_runtime_consume_steps(panicContext, 1));
    swan_runtime_clear_error(panicContext);
    assert(swan_runtime_check(panicContext));
    swan_runtime_set_current(nullptr);
    swan_runtime_destroy(panicContext);

    // A cleanup callback cannot recursively start a second teardown.
    reentrantDestroyContext = swan_runtime_create(nullptr);
    assert(reentrantDestroyContext);
    assert(swan_runtime_add_cleanup(
        reentrantDestroyContext, reentrantDestroyCleanup, nullptr));
    swan_runtime_destroy(reentrantDestroyContext);
    assert(reentrantCleanupCalls == 1);
    reentrantDestroyContext = nullptr;

    // A callback cannot destroy the context whose drain task is currently
    // executing; the request is rejected and the host can tear down later.
    selfDestroyTaskContext = swan_runtime_create(nullptr);
    assert(selfDestroyTaskContext);
    selfDestroyCallbackReturned.store(false, std::memory_order_relaxed);
    assert(swan_runtime_enqueue(
        selfDestroyTaskContext, destroyFromCallback, nullptr));
    assert(swan_runtime_drain(selfDestroyTaskContext, 1) == 1);
    assert(selfDestroyCallbackReturned.load(std::memory_order_acquire));
    assert(!swan_runtime_is_cancelled(selfDestroyTaskContext));
    assert(swan_runtime_get_error(selfDestroyTaskContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(selfDestroyTaskContext);
    swan_runtime_destroy(selfDestroyTaskContext);
    selfDestroyTaskContext = nullptr;

    // Concurrent destroy attempts must not run cleanup twice or free the
    // context while the first teardown owner is still executing finalizers.
    SwanRuntimeContext* concurrentDestroyContext = swan_runtime_create(nullptr);
    assert(concurrentDestroyContext);
    blockingCleanupStarted.store(false, std::memory_order_relaxed);
    finishBlockingCleanup.store(false, std::memory_order_relaxed);
    assert(swan_runtime_add_cleanup(
        concurrentDestroyContext, blockingCleanup, nullptr));
    std::thread destroyOwner([&] { swan_runtime_destroy(concurrentDestroyContext); });
    while (!blockingCleanupStarted.load(std::memory_order_acquire))
        std::this_thread::yield();
    // The handle is still registered during finalization, but new tasks and
    // finalizers must be rejected once the single teardown owner is active.
    assert(!swan_runtime_task_enter(concurrentDestroyContext));
    int lateCleanupValue = 99;
    assert(!swan_runtime_add_cleanup(
        concurrentDestroyContext, cleanup, &lateCleanupValue));
    swan_runtime_destroy(concurrentDestroyContext);
    finishBlockingCleanup.store(true, std::memory_order_release);
    destroyOwner.join();
    // Stale raw handles are rejected by the registry without dereferencing
    // freed storage, including late duplicate destroy and task registration.
    assert(!swan_runtime_task_enter(concurrentDestroyContext));
    assert(!swan_runtime_add_cleanup(concurrentDestroyContext, cleanup, nullptr));
    assert(swan_runtime_drain(concurrentDestroyContext, 1) == 0);
    assert(!swan_runtime_safepoint(concurrentDestroyContext));
    std::vector<std::thread> lateDestroyers;
    for (int i = 0; i < 8; ++i)
        lateDestroyers.emplace_back([&] {
            swan_runtime_destroy(concurrentDestroyContext);
        });
    for (auto& lateDestroyer : lateDestroyers) lateDestroyer.join();

    // Race task admission against teardown. Either admission wins and teardown
    // drains it, or teardown wins and admission is rejected; no raw-pointer
    // dereference is allowed after the registry entry disappears.
    SwanRuntimeContext* admissionRaceContext = swan_runtime_create(nullptr);
    assert(admissionRaceContext);
    std::atomic<bool> startAdmissionRace{false};
    std::atomic<bool> admissionRaceFinished{false};
    std::atomic<bool> lateAdmissionSucceeded{false};
    std::thread admissionWorker([&] {
        while (!startAdmissionRace.load(std::memory_order_acquire))
            std::this_thread::yield();
        if (swan_runtime_task_enter(admissionRaceContext)) {
            std::this_thread::yield();
            swan_runtime_task_leave(admissionRaceContext);
        }
        lateAdmissionSucceeded.store(
            swan_runtime_task_enter(admissionRaceContext) != 0,
            std::memory_order_release);
        if (lateAdmissionSucceeded.load(std::memory_order_acquire))
            swan_runtime_task_leave(admissionRaceContext);
        admissionRaceFinished.store(true, std::memory_order_release);
    });
    startAdmissionRace.store(true, std::memory_order_release);
    swan_runtime_destroy(admissionRaceContext);
    admissionWorker.join();
    assert(!lateAdmissionSucceeded.load(std::memory_order_acquire));
    assert(admissionRaceFinished.load(std::memory_order_acquire));

    int first = 1, second = 2;
    assert(swan_runtime_add_cleanup(context, cleanup, &first));
    assert(swan_runtime_add_cleanup(context, throwingCleanup, nullptr));
    assert(swan_runtime_add_cleanup(context, cleanup, &second));

    assert(swan_runtime_reserve_memory(context, 100));
    assert(!swan_runtime_reserve_memory(context, 29));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_MEMORY_LIMIT);
    swan_runtime_clear_error(context);
    swan_runtime_release_memory(context, 100);

    assert(swan_runtime_consume_steps(context, 7));
    assert(!swan_runtime_consume_steps(context, 4));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_STEP_LIMIT);
    swan_runtime_clear_error(context);

    assert(swan_runtime_task_enter(context));
    assert(swan_runtime_enter_frame(context, "main", "main.swan", 1, 1));
    assert(swan_runtime_enter_frame(context, "nested", "main.swan", 2, 3));
    assert(!swan_runtime_enter_frame(context, "too_deep", "main.swan", 3, 5));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_STACK_LIMIT);
    assert(error.frame_count == 2);
    assert(error.frames[0].line == 1 && error.frames[1].line == 2);
    swan_runtime_clear_error(context);
    assert(swan_runtime_update_frame_location(
        context, "nested-updated.swan", 9, 11));
    assert(swan_runtime_update_frame_location(context, nullptr, 0, 0));
    swan_runtime_set_error(context, SWAN_RUNTIME_ERROR_HOST,
                           "source location snapshot", 0, 0);
    assert(swan_runtime_get_error(context, &error));
    assert(error.frame_count == 2);
    assert(error.frames[1].line == 9 && error.frames[1].column == 11);
    assert(std::strcmp(error.frames[1].file_name, "nested-updated.swan") == 0);
    swan_runtime_leave_frame(context);
    swan_runtime_leave_frame(context);
    swan_runtime_task_leave(context);
    swan_runtime_clear_error(context);

    assert(swan_runtime_has_capability(context, SWAN_CAPABILITY_UI));
    assert(!swan_runtime_require_capability(context, SWAN_CAPABILITY_NETWORK));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_CAPABILITY);
    swan_runtime_clear_error(context);
    constexpr uint64_t unknownCapability = UINT64_C(1) << 63;
    assert(!swan_runtime_has_capability(context, unknownCapability));
    assert(!swan_runtime_require_capability(context, unknownCapability));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_CAPABILITY);
    swan_runtime_clear_error(context);

    assert(swan_runtime_enqueue(context, callback, nullptr));
    assert(swan_runtime_enqueue(context, callback, nullptr));
    assert(!swan_runtime_enqueue(context, callback, nullptr));
    assert(swan_runtime_get_error(context, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_QUEUE_FULL);
    swan_runtime_clear_error(context);
    SwanRuntimeMetrics metrics{};
    swan_runtime_get_metrics(context, &metrics);
    assert(metrics.callbacks_pending == 2);
    assert(metrics.callbacks_rejected == 1);
    assert(swan_runtime_drain(context, 1) == 1);
    assert(callbackCount == 1);

    // Work can be posted from workers, but host/UI callbacks run only on owner.
    std::thread producer([&] { assert(swan_runtime_enqueue(context, throwingCallback, nullptr)); });
    producer.join();
    assert(swan_runtime_drain(context, 0) == 2);
    assert(callbackCount == 2);
    assert(callbackThrows == 1);
    SwanRuntimeError callbackError{};
    assert(swan_runtime_get_error(context, &callbackError));
    assert(callbackError.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(context);

    // A zero-limit drain processes one entry-time batch only, so callbacks
    // cannot keep the UI frame alive by continually re-enqueueing themselves.
    requeueContext = context;
    requeueCount = 0;
    assert(swan_runtime_enqueue(context, requeueCallback, nullptr));
    assert(swan_runtime_drain(context, 0) == 1);
    assert(requeueCount == 1);
    swan_runtime_get_metrics(context, &metrics);
    assert(metrics.callbacks_pending == 1);
    assert(swan_runtime_drain(context, 0) == 1);
    assert(requeueCount == 2);
    requeueContext = nullptr;

    swan_runtime_get_metrics(context, &metrics);
    assert(metrics.callbacks_executed == 5);

    swan_runtime_set_log_handler(context, logHandler, nullptr);
    swan_runtime_set_trace_context(context, 33, 44);
    swan_runtime_log_at(context, 2, "test", "source.swan", 77, 9);
    swan_runtime_log(context, 2, "sampled out");
    assert(loggedRun == 42 && loggedTrace == 33 && loggedSpan == 44);
    assert(loggedFile == "source.swan" && loggedLine == 77 && loggedColumn == 9);

    swan_runtime_set_debugger_hook(context, debugHook, nullptr);
    swan_runtime_request_pause(context);
    std::atomic<bool> safepointReturned{false};
    std::thread pausedWorker([&] {
        assert(swan_runtime_safepoint(context));
        safepointReturned.store(true);
    });
    while (debugCalls.load() == 0) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(!safepointReturned.load());
    swan_runtime_resume(context);
    pausedWorker.join();
    assert(safepointReturned.load());
    assert(debugCalls.load() == 1);

    // A debugger hook may request destruction, but the active safepoint
    // registration rejects it rather than waiting on itself.
    selfDestroySafepointContext = swan_runtime_create(nullptr);
    assert(selfDestroySafepointContext);
    swan_runtime_set_debugger_hook(
        selfDestroySafepointContext, destroyFromDebugHook, nullptr);
    assert(!swan_runtime_safepoint(selfDestroySafepointContext));
    assert(swan_runtime_get_error(selfDestroySafepointContext, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_HOST);
    swan_runtime_clear_error(selfDestroySafepointContext);
    swan_runtime_set_debugger_hook(selfDestroySafepointContext, nullptr, nullptr);
    swan_runtime_destroy(selfDestroySafepointContext);
    selfDestroySafepointContext = nullptr;

    // Direct host safepoints self-register, so a concurrent destroy cancels
    // and drains them even when the host did not open a longer task scope.
    SwanRuntimeContext* directSafepointContext = swan_runtime_create(nullptr);
    assert(directSafepointContext);
    directSafepointHookStarted.store(false, std::memory_order_relaxed);
    swan_runtime_set_debugger_hook(
        directSafepointContext, signalDirectSafepointHook, nullptr);
    swan_runtime_request_pause(directSafepointContext);
    std::atomic<bool> directSafepointReturned{false};
    std::thread directSafepointWorker([&] {
        assert(!swan_runtime_safepoint(directSafepointContext));
        directSafepointReturned.store(true, std::memory_order_release);
    });
    while (!directSafepointHookStarted.load(std::memory_order_acquire))
        std::this_thread::yield();
    swan_runtime_destroy(directSafepointContext);
    directSafepointWorker.join();
    assert(directSafepointReturned.load(std::memory_order_acquire));

    swan_runtime_record_frame(context, 16000000);
    swan_runtime_record_frame(context, 21000000);

    SwanRuntimeConfig deterministic = config;
    deterministic.clock = nullptr;
    SwanRuntimeContext* randomA = swan_runtime_create(&deterministic);
    SwanRuntimeContext* randomB = swan_runtime_create(&deterministic);
    assert(randomA && randomB);
    assert(swan_runtime_random_u64(randomA) == swan_runtime_random_u64(randomB));
    swan_runtime_destroy(randomA);
    swan_runtime_destroy(randomB);

    fakeTime += 1000;
    config.timeout_ns = 500;
    SwanRuntimeContext* timed = swan_runtime_create(&config);
    assert(timed);
    fakeTime += 501;
    assert(!swan_runtime_check(timed));
    assert(swan_runtime_get_error(timed, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_TIMEOUT);
    assert(!swan_runtime_check(timed));
    assert(swan_runtime_get_error(timed, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_TIMEOUT); // Cancellation polling preserves the root cause.
    swan_runtime_destroy(timed);

    SwanRuntimeContext* cancelled = swan_runtime_create(&config);
    assert(cancelled);
    swan_runtime_request_pause(cancelled);
    std::atomic<bool> cancellationWorkerStarted{false};
    std::atomic<bool> cancellationObserved{false};
    std::thread cancellationWorker([&] {
        cancellationWorkerStarted.store(true);
        cancellationObserved.store(!swan_runtime_safepoint(cancelled));
    });
    while (!cancellationWorkerStarted.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    swan_runtime_cancel(cancelled);
    cancellationWorker.join();
    assert(cancellationObserved.load());
    assert(swan_runtime_get_error(cancelled, &error));
    assert(error.kind == SWAN_RUNTIME_ERROR_CANCELLED);
    swan_runtime_destroy(cancelled);

    // Destroying a runtime cancels and drains a blocked channel operation
    // before freeing the context it polls.
    SwanRuntimeContext* taskShutdownContext = swan_runtime_create(nullptr);
    SwanRuntimeChannel* taskShutdownChannel = swan_runtime_channel_create(1);
    assert(taskShutdownContext && taskShutdownChannel);
    std::atomic<bool> taskReceiverStarted{false};
    std::atomic<bool> taskReceiverStopped{false};
    std::thread taskReceiver([&] {
        taskReceiverStarted.store(true);
        void* ignored = nullptr;
        taskReceiverStopped.store(!swan_runtime_channel_receive(
            taskShutdownContext, taskShutdownChannel, &ignored, 0));
    });
    while (!taskReceiverStarted.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    swan_runtime_destroy(taskShutdownContext);
    taskReceiver.join();
    assert(taskReceiverStopped.load());
    swan_runtime_channel_destroy(taskShutdownChannel);

    // Context teardown reclaims allocations the host forgot to free.
    SwanRuntimeContext* allocationShutdownContext = swan_runtime_create(nullptr);
    assert(allocationShutdownContext);
    assert(swan_runtime_alloc(allocationShutdownContext, 24));
    swan_runtime_destroy(allocationShutdownContext);

    // Destruction releases a paused safepoint and waits for it to leave
    // before freeing context state, preventing a paused worker from waking
    // into a destroyed context.
    SwanRuntimeContext* shutdownContext = swan_runtime_create(nullptr);
    assert(shutdownContext);
    swan_runtime_request_pause(shutdownContext);
    std::atomic<bool> shutdownWorkerStarted{false};
    std::atomic<bool> shutdownSafepointReturned{false};
    std::thread shutdownWorker([&] {
        assert(swan_runtime_task_enter(shutdownContext));
        shutdownWorkerStarted.store(true);
        assert(!swan_runtime_safepoint(shutdownContext));
        shutdownSafepointReturned.store(true);
        swan_runtime_task_leave(shutdownContext);
    });
    while (!shutdownWorkerStarted.load()) std::this_thread::yield();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    swan_runtime_destroy(shutdownContext);
    shutdownWorker.join();
    assert(shutdownSafepointReturned.load());

    swan_runtime_get_metrics(context, &metrics);
    assert(metrics.run_id == 42);
    assert(metrics.steps_consumed == 7);
    assert(metrics.peak_reserved_heap_bytes > 100 &&
           metrics.peak_reserved_heap_bytes <= 128);
    assert(metrics.frame_count == 2);
    assert(metrics.last_frame_ns == 21000000);
    assert(metrics.peak_frame_ns == 21000000);
    assert(metrics.logs_emitted == 1);
    assert(metrics.logs_dropped == 1);
    swan_runtime_cancel(context);
    assert(swan_runtime_is_cancelled(context));
    swan_runtime_destroy(context);
    assert(cleanupOrder.size() == 2);
    assert(cleanupOrder[0] == 2 && cleanupOrder[1] == 1);
    assert(cleanupThrows == 1);

    // Unlimited execution metrics saturate rather than wrapping on overflow.
    SwanRuntimeContext* unbounded = swan_runtime_create(nullptr);
    assert(unbounded);
    assert(swan_runtime_consume_steps(unbounded, UINT64_MAX));
    assert(swan_runtime_consume_steps(unbounded, 1));
    SwanRuntimeMetrics unboundedMetrics{};
    swan_runtime_get_metrics(unbounded, &unboundedMetrics);
    assert(unboundedMetrics.steps_consumed == UINT64_MAX);
    // The unlimited fast path still observes asynchronous cancellation.
    swan_runtime_cancel(unbounded);
    assert(!swan_runtime_consume_steps(unbounded, 1));
    swan_runtime_destroy(unbounded);
    return 0;
}
