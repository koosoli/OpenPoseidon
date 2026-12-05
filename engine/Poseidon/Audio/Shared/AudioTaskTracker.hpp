#pragma once

// Worker-task bookkeeping for the audio backends (OpenAL, Steam Audio).
//
// Ported from VBS1 Remastered (GPLv3) commit 6300f26. A wave's async PCM
// decode runs on a TaskPool worker holding one reference to the wave. If every
// other holder let go meanwhile, the worker's Release() ran the wave's
// destructor on that worker: AL / mixer deletes, ~RemoveLinks nulling links that
// main-thread objects own, RString frees. And the sound system's destructor
// never waited for those tasks, which use the system.
//
// Now a worker hands its reference to DeferRelease(); the main thread drops it
// in Drain() (every Commit), and the system's destructor calls WaitIdle() then
// Drain() before it tears anything down. POSEIDON_AUDIO_RACEFIX=0 restores the
// old direct Release() for an A/B without a rebuild.

#include <Poseidon/Core/TaskPool.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

namespace Poseidon::Audio
{

inline bool AudioRacefixEnabled()
{
    static const bool on = []
    {
        const char* e = std::getenv("POSEIDON_AUDIO_RACEFIX");
        return !(e && e[0] == '0' && e[1] == 0);
    }();
    return on;
}

class AudioTaskTracker
{
  public:
    void TaskBegin() { _inFlight.fetch_add(1, std::memory_order_acq_rel); }
    void TaskEnd() { _inFlight.fetch_sub(1, std::memory_order_acq_rel); }

    // Takes over one reference the caller holds (any thread).
    void DeferRelease(const RefCount* obj)
    {
        if (!obj)
            return;
        std::lock_guard<std::mutex> lk(_mutex);
        _deferred.push_back(obj);
    }

    // Main thread: drop what the workers handed back. Swap under the lock and
    // release outside it (a destructor may take the backend's audio mutex).
    void Drain()
    {
        std::vector<const RefCount*> batch;
        {
            std::lock_guard<std::mutex> lk(_mutex);
            if (_deferred.empty())
                return;
            batch.swap(_deferred);
        }
        for (const RefCount* obj : batch)
            obj->Release();
    }

    // Main thread, before teardown: block until no task of ours is running.
    // TaskPool::WaitIdle runs queued tasks on this thread too, so this also
    // returns on a pool with no workers. Returns how many were in flight.
    int WaitIdle()
    {
        const int pending = _inFlight.load(std::memory_order_acquire);
        if (pending <= 0)
            return 0;
        if (auto* pool = GetGlobalTaskPool())
            pool->WaitIdle();
        while (_inFlight.load(std::memory_order_acquire) > 0)
            std::this_thread::yield();
        return pending;
    }

  private:
    std::atomic<int> _inFlight{0};
    std::mutex _mutex;
    std::vector<const RefCount*> _deferred;
};

} // namespace Poseidon::Audio
