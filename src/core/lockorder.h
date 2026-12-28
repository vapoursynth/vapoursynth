/* Lock-order instrumentation for the graph in section 2 of vsvulkanexec_protocol.md.
 *
 * That section says the graph is "measured rather than argued": every lock acquisition was
 * instrumented to record what the acquiring thread already held, collected over the suites and
 * the GPU workloads, and no pair appeared in both orders. The instrumentation itself was not
 * kept. This is it rebuilt, to the description given there -- a scoped object recording the
 * thread's held set after each acquisition, plus a check at each boundary where nothing of ours
 * may be held.
 *
 * Why this rather than ThreadSanitizer, which already reports lock-order inversions: TSan can
 * only report a pair it has seen taken in BOTH orders, so it needs the bad interleaving to
 * actually happen. This records every edge the first time it occurs, so a newly added edge shows
 * up as a new line in the report whether or not anything ever took it the other way. The two are
 * complementary and the cost here is a thread_local push and pop.
 *
 * Off unless VS_LOCK_ORDER_CHECK is defined, and compiles to nothing when it is not.
 */
#ifndef VS_LOCKORDER_H
#define VS_LOCKORDER_H

#include <mutex>

enum VSLockId {
    vsLockVulkanDevice = 0, /* VSCore::vulkanDeviceLock */
    vsLockExecPools,        /* VSVulkanDevice::execPoolsMutex */
    vsLockClaim,            /* VSVulkanExecPool::claimMutex */
    vsLockQueue,            /* VSVulkanQueue, the one a plugin can hold */
    vsLockFlush,            /* VSVulkanDevice::flushMutex */
    vsLockAllocator,        /* the allocator's block and free lists */
    vsLockCacheSet,         /* VSCore::cacheLock */
    vsLockNodeCache,        /* VSNode::cacheMutex */
    vsLockLog,              /* VSCore::logMutex, never held while a handler runs */
    vsLockHandOff,          /* VSVulkanDevice::handOffLock */
    vsLockNodeUnit,         /* VSNode::unitMutex, a leaf */
    vsLockTask,             /* VSThreadPool::taskLock */
    vsLockCount
};

#ifdef VS_LOCK_ORDER_CHECK

const char *vsLockName(int id);
/* Records (everything already held) -> id, and pops on scope exit. */
void vsLockOrderPush(int id);
void vsLockOrderPop(int id);
/* The boundaries where the core must hold nothing of its own: a filter's getFrame, a tiled
   filter's or map's callbacks, a release callback, a filter free callback, a plugin function's
   invoke, a log handler and an application's frameDone. */
void vsLockOrderAssertNoneHeld(const char *boundary);
/* Where a thread waits for the GPU. Every worker needs taskLock, so a wait under it stops them
   all. Only the pipeline flush may, whose waits hold cacheLock as well: it runs once every worker
   is idle (I40). */
void vsLockOrderAssertGPUWait();

class VSLockHeld {
public:
    explicit VSLockHeld(int id) : id_(id) { vsLockOrderPush(id_); }
    ~VSLockHeld() { vsLockOrderPop(id_); }
    VSLockHeld(const VSLockHeld &) = delete;
    VSLockHeld &operator=(const VSLockHeld &) = delete;
private:
    int id_;
};

#define VS_LOCK_PASTE2(a, b) a##b
#define VS_LOCK_PASTE(a, b) VS_LOCK_PASTE2(a, b)
#define VS_LOCK_HELD(id) ::VSLockHeld VS_LOCK_PASTE(vsLockHeld_, __LINE__)(id)
#define VS_LOCK_ACQUIRED(id) ::vsLockOrderPush(id)
#define VS_LOCK_RELEASING(id) ::vsLockOrderPop(id)
#define VS_LOCK_BOUNDARY(what) ::vsLockOrderAssertNoneHeld(what)
#define VS_LOCK_GPU_WAIT() ::vsLockOrderAssertGPUWait()

#else

#define VS_LOCK_HELD(id) ((void)0)
#define VS_LOCK_ACQUIRED(id) ((void)0)
#define VS_LOCK_RELEASING(id) ((void)0)
#define VS_LOCK_BOUNDARY(what) ((void)0)
#define VS_LOCK_GPU_WAIT() ((void)0)

#endif /* VS_LOCK_ORDER_CHECK */

/* A unique_lock whose lock()/unlock() keep the record in step, for a lock dropped mid-scope. */
class VSTrackedLock {
public:
    VSTrackedLock(std::mutex &mutex, int id) : lock_(mutex), id_(id) { VS_LOCK_ACQUIRED(id_); }
    ~VSTrackedLock() {
        if (lock_.owns_lock())
            VS_LOCK_RELEASING(id_);
    }
    void unlock() {
        VS_LOCK_RELEASING(id_);
        lock_.unlock();
    }
    void lock() {
        lock_.lock();
        VS_LOCK_ACQUIRED(id_);
    }
    /* For condition variables. */
    std::unique_lock<std::mutex> &native() { return lock_; }
    VSTrackedLock(const VSTrackedLock &) = delete;
    VSTrackedLock &operator=(const VSTrackedLock &) = delete;
private:
    std::unique_lock<std::mutex> lock_;
    [[maybe_unused]] int id_;
};

#endif /* VS_LOCKORDER_H */
