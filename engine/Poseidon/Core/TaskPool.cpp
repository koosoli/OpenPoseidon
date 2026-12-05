#include <Poseidon/Core/TaskPool.hpp>
#include <Poseidon/Foundation/Threads/ThreadRole.hpp> // thread-role checks (VBS1R c600e3d)
#include <Poseidon/Foundation/Platform/FpEnvironment.hpp>
#include <Poseidon/Foundation/Threads/ThreadAffinity.hpp>

#include <enkiTS/TaskScheduler.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <numeric>
#include <random>
#include <stddef.h>
#include <string>
#include <thread>
#include <utility>

// enki's WaitforTask synchronises workers and the waiter through its own atomics/semaphores, which
// ThreadSanitizer does not model — so it reports false races between a partition's writes and the
// main thread's post-Wait reads (e.g. LandCache::Fill's Pass 4 over the generated segments). Teach
// TSan the real happens-before with explicit acquire/release on the task object. No-op off TSan.
#if defined(__SANITIZE_THREAD__)
#define POSEIDON_TSAN_ENABLED 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define POSEIDON_TSAN_ENABLED 1
#endif
#endif

#ifdef POSEIDON_TSAN_ENABLED
#include <sanitizer/tsan_interface.h>
#define POSEIDON_TSAN_RELEASE(addr) __tsan_release(addr)
#define POSEIDON_TSAN_ACQUIRE(addr) __tsan_acquire(addr)
#else
#define POSEIDON_TSAN_RELEASE(addr) ((void)0)
#define POSEIDON_TSAN_ACQUIRE(addr) ((void)0)
#endif

namespace Poseidon
{

namespace
{

// Adapter: enki::ITaskSet wants a class with an ExecuteRange method.
// `std::function` lifetime is borrowed from the ParallelFor caller —
// the call blocks until WaitforTask returns, so the function outlives
// every worker invocation.
class RangeTask : public enki::ITaskSet
{
  public:
    RangeTask(uint32_t count, const std::function<void(uint32_t, uint32_t)>& work, uint32_t minRange = 1)
        : enki::ITaskSet(count, minRange), _work(work)
    {
    }

    void ExecuteRange(enki::TaskSetPartition range, uint32_t /*threadnum*/) override
    {
        POSEIDON_TSAN_ACQUIRE(this);                  // see the dispatcher's pre-AddTaskSetToPipe writes
        Foundation::EnsureFpEnvironmentMatchesMain(); // roadmap 8.1 — see the note on the ctor
        _work(range.start, range.end);
        POSEIDON_TSAN_RELEASE(this); // publish this partition's writes to the waiter
    }

  private:
    const std::function<void(uint32_t, uint32_t)>& _work;
};

} // namespace

// Adapter for Submit.  Owns the callable by value so the task survives
// across the (asynchronous) Submit-to-Execute gap.  Shared between
// `TaskPool::_pending` (reaped via `GetIsComplete()` on the next Submit
// and at shutdown) and any TaskHandle the caller kept.
namespace Detail
{
struct SubmittedTask : public enki::ITaskSet
{
    std::function<void()> work;
    TaskPool*             pool;

    SubmittedTask(std::function<void()> w, TaskPool* p) : enki::ITaskSet(1), work(std::move(w)), pool(p) {}

    void ExecuteRange(enki::TaskSetPartition /*range*/, uint32_t /*threadnum*/) override
    {
        Foundation::EnsureFpEnvironmentMatchesMain(); // roadmap 8.1 — see the note on the ctor
        work();
    }
};
} // namespace Detail

namespace
{

// Lifetime-of-process slot for the optional global pool.  Tests
// construct their own `TaskPool` directly and bypass this entirely.
std::unique_ptr<TaskPool> g_globalPool;

} // namespace

// Roadmap 8.1. A worker thread starts with the platform-default MXCSR, not the main
// thread's — see Foundation/Platform/FpEnvironment.hpp for why that matters. enkiTS
// exposes a per-thread start hook (`profilerCallbacks.threadStart`), so use it.
static void TaskPoolWorkerThreadStart(uint32_t threadnum)
{
    Threads::SetThreadRole(Threads::ThreadRole::Worker, ("task-pool-" + std::to_string(threadnum)).c_str());
    Foundation::ApplyMainFpEnvironment();
}

TaskPool::TaskPool(uint32_t threadCount) : _scheduler(std::make_unique<enki::TaskScheduler>())
{
    // The threadStart hook alone is NOT sufficient here. GameBase constructs the
    // process-wide pool during command-line parsing, which is well before
    // InitializeEngineCore runs InitFPU — so at thread-start time there is usually
    // nothing captured yet and the hook is a no-op. The per-task
    // `EnsureFpEnvironmentMatchesMain()` in the two task adapters above closes that
    // window: it is a read-and-compare (a few cycles) that writes only when the thread
    // has actually drifted. The hook still earns its place for pools created after
    // startup and for threads that never receive a task from these adapters.
    enki::TaskSchedulerConfig config = _scheduler->GetConfig();
    if (threadCount != 0)
    {
        config.numTaskThreadsToCreate = threadCount - 1;
    }
    config.profilerCallbacks.threadStart = &TaskPoolWorkerThreadStart;
    _scheduler->Initialize(config);
}

TaskPool::~TaskPool()
{
    // enkiTS requires WaitforAllAndShutdown before destruction or
    // outstanding worker threads observe freed scheduler state.
    if (_scheduler)
    {
        _scheduler->WaitforAllAndShutdown();
    }
    // After WaitforAllAndShutdown every pending task has finished —
    // safe to release them all (a TaskHandle may still hold one; it reports done).
    _pending.clear();
}

void TaskPool::ParallelFor(uint32_t count, const std::function<void(uint32_t, uint32_t)>& work)
{
    if (count == 0)
    {
        return;
    }
    if (count == 1 || _modes.serial)
    {
        // Single-item shortcut: avoids scheduling overhead for the
        // degenerate case landscape's nMiss==1 path already hand-coded.
        // Serial mode (POSEIDON_JOBS=0): the whole range on the caller.
        work(0, count);
        return;
    }
    if (_modes.stress)
    {
        StressParallelFor(count, work);
        return;
    }

    std::lock_guard<std::mutex> lock(_submitMutex);
    RangeTask task(count, work);
    POSEIDON_TSAN_RELEASE(&task); // publish the caller's prior writes to the workers
    _scheduler->AddTaskSetToPipe(&task);
    _scheduler->WaitforTask(&task);
    POSEIDON_TSAN_ACQUIRE(&task); // acquire every partition's writes before returning to the caller
}

// Stress mode: up to 64 chunks, a shuffled order, a random yield or short sleep before each.
// The union of the chunks is still exactly [0, count), so a correct caller sees the same result.
void TaskPool::StressParallelFor(uint32_t count, const std::function<void(uint32_t, uint32_t)>& work)
{
    static std::atomic<uint32_t> s_call{0};
    const uint32_t chunks = std::min<uint32_t>(count, 64);
    std::vector<uint32_t> order(chunks);
    std::iota(order.begin(), order.end(), 0u);
    std::minstd_rand rng(0x9E3779B9u ^ s_call.fetch_add(1, std::memory_order_relaxed));
    std::shuffle(order.begin(), order.end(), rng);
    const std::function<void(uint32_t, uint32_t)> run = [&](uint32_t s, uint32_t e)
    {
        for (uint32_t k = s; k < e; ++k)
        {
            const uint32_t c = order[k];
            const uint32_t h = (c * 2654435761u) ^ (k * 40503u);
            if ((h & 3u) == 0)
                std::this_thread::sleep_for(std::chrono::microseconds(h % 200u));
            else
                std::this_thread::yield();
            const uint32_t begin = static_cast<uint32_t>(uint64_t(count) * c / chunks);
            const uint32_t end = static_cast<uint32_t>(uint64_t(count) * (c + 1) / chunks);
            if (begin < end)
                work(begin, end);
        }
    };
    std::lock_guard<std::mutex> lock(_submitMutex);
    RangeTask task(chunks, run, 1);
    POSEIDON_TSAN_RELEASE(&task);
    _scheduler->AddTaskSetToPipe(&task);
    _scheduler->WaitforTask(&task);
    POSEIDON_TSAN_ACQUIRE(&task);
}

TaskHandle TaskPool::Submit(std::function<void()> work)
{
    if (_modes.serial)
    {
        // Serial mode: run it now, on the caller. The handle is empty, i.e. done.
        Foundation::EnsureFpEnvironmentMatchesMain();
        work();
        return {};
    }
    if (_modes.stress)
    {
        static std::atomic<uint32_t> s_job{0};
        const uint32_t delayUs = (s_job.fetch_add(1, std::memory_order_relaxed) * 2654435761u) % 300u;
        work = [w = std::move(work), delayUs]()
        {
            std::this_thread::sleep_for(std::chrono::microseconds(delayUs));
            w();
        };
    }
    std::lock_guard<std::mutex> lock(_submitMutex);
    GcCompletedPending();
    auto task = std::make_shared<Detail::SubmittedTask>(std::move(work), this);
    _pending.push_back(task);
    _scheduler->AddTaskSetToPipe(task.get());
    TaskHandle handle;
    handle._task = std::move(task);
    return handle;
}

bool TaskPool::CallerIsPoolThread() const
{
    return _scheduler && _scheduler->GetThreadNum() != enki::NO_THREAD_NUM;
}

bool TaskHandle::IsDone() const
{
    return !_task || _task->GetIsComplete();
}

void TaskHandle::Wait() const
{
    if (IsDone())
        return;
    TaskPool* pool = _task->pool;
    if (pool && pool->CallerIsPoolThread())
    {
        // Runs other queued jobs while it waits (enkiTS WaitforTask).
        pool->_scheduler->WaitforTask(_task.get());
        return;
    }
    while (!_task->GetIsComplete())
        std::this_thread::yield();
}

TaskPoolModes ParseTaskPoolModes(const char* jobs, const char* stress)
{
    TaskPoolModes m;
    m.serial = jobs && jobs[0] == '0' && jobs[1] == 0;
    m.stress = stress && *stress && std::atoi(stress) != 0;
    return m;
}

void TaskPool::WaitIdle()
{
    // No _submitMutex: Submit is main-thread only, and a task waiting on the
    // mutex would deadlock against us.
    if (_scheduler)
    {
        _scheduler->WaitforAll();
    }
}

void TaskPool::GcCompletedPending()
{
    // Caller holds _submitMutex.  enki::ICompletable::GetIsComplete()
    // is safe to query from any thread that submitted (and is the
    // standard way to poll fire-and-forget tasks).
    std::erase_if(_pending, [](const std::shared_ptr<Detail::SubmittedTask>& task) { return task->GetIsComplete(); });
}

uint32_t TaskPool::ThreadCount() const
{
    return _scheduler ? _scheduler->GetNumTaskThreads() : 0;
}

uint32_t ResolveTaskPoolThreadCount(int cliOverride, unsigned hardwareThreads)
{
    if (cliOverride > 0)
    {
        return static_cast<uint32_t>(cliOverride); // explicit count
    }
    if (cliOverride == 0)
    {
        return 0; // uncapped — 0 makes enkiTS use every logical core
    }
    // auto: cap at the default, but never request more threads than the machine has.
    const unsigned cores = hardwareThreads > 0 ? hardwareThreads : kDefaultMaxTaskThreads;
    return std::min<unsigned>(cores, kDefaultMaxTaskThreads);
}

enki::TaskScheduler* TaskPool::RawScheduler()
{
    return _scheduler.get();
}

TaskPool* GetGlobalTaskPool()
{
    return g_globalPool.get();
}

void InitGlobalTaskPool(uint32_t threadCount)
{
    if (!g_globalPool)
    {
        g_globalPool = std::make_unique<TaskPool>(threadCount);
        g_globalPool->SetModes(ParseTaskPoolModes(std::getenv("POSEIDON_JOBS"), std::getenv("POSEIDON_JOBS_STRESS")));
    }
}

void ShutdownGlobalTaskPool()
{
    g_globalPool.reset();
}

} // namespace Poseidon
