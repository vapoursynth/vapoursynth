/*
* Copyright (c) 2012-2021 Fredrik Mellbin
*
* This file is part of VapourSynth.
*
* VapourSynth is free software; you can redistribute it and/or
* modify it under the terms of the GNU Lesser General Public
* License as published by the Free Software Foundation; either
* version 2.1 of the License, or (at your option) any later version.
*
* VapourSynth is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
* Lesser General Public License for more details.
*
* You should have received a copy of the GNU Lesser General Public
* License along with VapourSynth; if not, write to the Free Software
* Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*/

#include "vscore.h"
#include "lockorder.h"
#include <cassert>
#include <bitset>
#include <chrono>
#ifdef VS_TARGET_CPU_X86
#include "x86utils.h"
#endif

#if defined(HAVE_SCHED_GETAFFINITY)
#include <sched.h>
#elif defined(HAVE_CPUSET_GETAFFINITY)
#include <sys/param.h>
#include <sys/_cpuset.h>
#include <sys/cpuset.h>
#endif

// how often caches may adjust their size based on recent hit/miss statistics, wall clock based
// memory pressure only shortens the interval instead of forcing a sweep on every completed task
static constexpr int64_t normalCacheSweepInterval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(500)).count();
static constexpr int64_t pressureCacheSweepInterval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(150)).count();

// staying over the limit is handled by parking all threads but one and letting the pressure
// sweeps evict, only when that hasn't gotten usage back under the limit for this long is the
// memory held by something only a full pipeline flush can reach, flush as a last resort
static constexpr int64_t flushAfterOverInterval = std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(2000)).count();

static int64_t steadyClockNow() {
    return std::chrono::steady_clock::now().time_since_epoch().count();
}

size_t VSThreadPool::getNumAvailableThreads() {
    size_t nthreads = std::thread::hardware_concurrency();
#ifdef _WIN32
    DWORD_PTR pAff = 0;
    DWORD_PTR sAff = 0;
    BOOL res = GetProcessAffinityMask(GetCurrentProcess(), &pAff, &sAff);
    if (res && pAff != 0) {
        std::bitset<sizeof(sAff) * 8> b(pAff);
        nthreads = b.count();
    }
#elif defined(HAVE_SCHED_GETAFFINITY)
    // Linux only.
    cpu_set_t affinity;
    if (sched_getaffinity(0, sizeof(cpu_set_t), &affinity) == 0)
        nthreads = CPU_COUNT(&affinity);
#elif defined(HAVE_CPUSET_GETAFFINITY)
    // BSD only (FreeBSD only?)
    cpuset_t affinity;
    if (cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_PID, -1, sizeof(cpuset_t), &affinity) == 0)
        nthreads = CPU_COUNT(&affinity);
#endif

    return nthreads;
}

bool VSThreadPool::taskCmp(const PVSFrameContext &a, const PVSFrameContext &b) {
    return (a->reqOrder < b->reqOrder) || (a->reqOrder == b->reqOrder && a->key.second < b->key.second);
}

void VSThreadPool::runTasksWrapper(VSThreadPool *owner, bool &stop) {
    owner->runTasks(stop);
}

void VSThreadPool::runTasks(bool &stop) {
#ifdef VS_TARGET_CPU_X86
    if (!vs_isSSEStateOk())
        core->logFatal("Bad SSE state detected after creating new thread");
#endif

    VSTrackedLock lock(taskLock, vsLockTask);

    std::string deferredLog;

    while (true) {
        // status messages are built while holding taskLock but only emitted here after releasing it,
        // log handlers can block on locks whose holders in turn take taskLock (the python bindings
        // acquire the GIL in their handler) so dispatching them under the lock can deadlock
        if (!deferredLog.empty()) {
            lock.unlock();
            core->logMessage(mtInformation, deferredLog);
            deferredLog.clear();
            lock.lock();
        }

        bool ranTask = false;

/////////////////////////////////////////////////////////////////////////////////////////////
// Go through all tasks from the top (oldest) and process the first one possible

        // Note that seenNodes is only used for fast early rejection, reaching the size limit will not cause any correctness issues
        // Even with many threads and complicated scripts the full task queue is generally less than 10 items
        constexpr size_t maxSeenNodes = 64;
        VSNode *seenNodes[maxSeenNodes];
        size_t seenCount = 0;

        for (auto iter = tasks.begin(); iter != tasks.end(); ++iter) {
            VSFrameContext *frameContext = iter->get();
            VSNode *node = frameContext->key.first;

/////////////////////////////////////////////////////////////////////////////////////////////
// An external request that failed before the filter ever ran (an invalid frame number) is
// returned without calling it, a filter must never see arError without arInitial first

            if (frameContext->external && frameContext->first && frameContext->hasError()) {
                PVSFrameContext mainContextRef = std::move(*iter);
                tasks.erase(iter);
                returnFrame(frameContext, PVSFrame(), lock);
                ranTask = true;
                break;
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// Fast path if a frame is cached

            if (node->cacheEnabled && frameContext->first) {
                PVSFrame f = node->getCachedFrameInternal(frameContext->key.second);

                if (f) {
                    bool needsSort = false;

                    for (size_t i = 0; i < frameContext->notifyCtxList.size(); i++) {
                        PVSFrameContext &notify = frameContext->notifyCtxList[i];
                        notify->availableFrames.push_back({frameContext->key, f});

                        assert(notify->numFrameRequests > 0);
                        if (--notify->numFrameRequests == 0) {
                            queueTask(notify);
                            needsSort = true;
                        }
                    }

                    // this is needed in order to prevent more tasks latching on to a context in the final stages of completion, holds a reference to frameContext
                    PVSFrameContext mainContextRef = std::move(*iter);  
                    tasks.erase(iter);

                    if (frameContext->external)
                        returnFrame(frameContext, std::move(f), lock);
                    else
                        allContexts.erase(frameContext->key);

                    if (needsSort)
                        tasks.sort(taskCmp);

                    ranTask = true;
                    break;
                }
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// This part handles the locking for the different filter modes

            int filterMode = node->filterMode;

            // Don't try to lock the same node twice since it's likely to fail and will produce more out of order requests as well
            if (filterMode != fmFrameState) {
                bool alreadySeen = false;
                for (size_t i = 0; i < seenCount; i++) {
                    if (seenNodes[i] == node) {
                        alreadySeen = true;
                        break;
                    }
                }
                if (alreadySeen)
                    continue;
                if (seenCount < maxSeenNodes)
                    seenNodes[seenCount++] = node;
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// Some filters allocate several frames worth of temporary memory in a
// single call and having many threads enter such calls at once can overshoot the memory limit
// by a large factor before any other mechanism gets a chance to react, so don't start calls
// whose predicted allocations don't fit in the allowed overshoot

            int64_t expectedAlloc = node->expectedTransientAllocation();
            if (expectedAlloc > 0 && processingThreads.load(std::memory_order_relaxed) > 0) {
                int64_t memLimit = static_cast<int64_t>(core->memory->limit());
                if (static_cast<int64_t>(core->memory->allocated_bytes()) + inflightAllocation.load(std::memory_order_relaxed) + expectedAlloc > memLimit + memLimit / 4)
                    continue;
            }

            /* The same admission control against the VRAM budget; only nodes producing GPU
               frames ever predict a nonzero value here. The allowed overshoot is a twentieth
               where the host side gets a quarter: the host limit is a soft target backed by
               swap, while the VRAM limit typically sits a fifth under a hard wall the driver
               enforces, and a quarter of a large card's limit overshoots the card itself. */
            int64_t expectedGPUAlloc = node->expectedGPUTransientAllocation();
            if (expectedGPUAlloc > 0 && processingThreads.load(std::memory_order_relaxed) > 0) {
                int64_t gpuLimit = static_cast<int64_t>(core->memory->gpu_limit());
                if (static_cast<int64_t>(core->memory->gpu_allocated_bytes()) + gpuInflightAllocation.load(std::memory_order_relaxed) + expectedGPUAlloc > gpuLimit + gpuLimit / 20)
                    continue;
            }

            // Does the filter need the per instance mutex? fmFrameState, fmUnordered and fmParallelRequests (when in the arAllFramesReady state) use this
            bool useSerialLock = (filterMode == fmFrameState || filterMode == fmUnordered || (filterMode == fmParallelRequests && !frameContext->first));

            if (useSerialLock) {
                if (!node->serialMutex.try_lock())
                    continue;
                if (filterMode == fmFrameState) {
                    if (node->serialFrame == -1) {
                        node->serialFrame = frameContext->key.second;
                        node->serialOwner = frameContext;
                    } else if (node->serialOwner != frameContext) {
                        node->serialMutex.unlock();
                        continue;
                    }
                }
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// Remove the context from the task list and keep references around until processing is done

            PVSFrameContext frameContextRef = std::move(*iter);
            tasks.erase(iter);

/////////////////////////////////////////////////////////////////////////////////////////////
// Figure out the activation reason

            assert(frameContext->numFrameRequests == 0);
            int ar = arInitial;
            if (frameContext->hasError()) {
                ar = arError;
            } else if (!frameContext->first) {
                ar = arAllFramesReady;
            } else {
                frameContext->first = false;
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// Do the actual processing

            processingThreads.fetch_add(1, std::memory_order_relaxed);
            inflightAllocation.fetch_add(expectedAlloc, std::memory_order_relaxed);
            gpuInflightAllocation.fetch_add(expectedGPUAlloc, std::memory_order_relaxed);

            lock.unlock();

            PVSFrame f = node->getFrameInternal(frameContext->key.second, ar, frameContext);
            ranTask = true;

            gpuInflightAllocation.fetch_sub(expectedGPUAlloc, std::memory_order_relaxed);
            inflightAllocation.fetch_sub(expectedAlloc, std::memory_order_relaxed);
            processingThreads.fetch_sub(1, std::memory_order_relaxed);

            bool frameProcessingDone = f || frameContext->hasError();
            if (frameContext->hasError() && f)
                core->logFatal("A frame was returned by " + node->name + " but an error was also set, this is not allowed");

/////////////////////////////////////////////////////////////////////////////////////////////
// Unlock so the next job can run on the context
            if (useSerialLock) {
                if (frameProcessingDone && filterMode == fmFrameState) {
                    node->serialFrame = -1;
                    node->serialOwner = nullptr;
                }
                node->serialMutex.unlock();
            }

/////////////////////////////////////////////////////////////////////////////////////////////
// Handle frames that were requested
            if (f && frameContext->reqList.size() > 0)
                core->logFatal("A frame was returned at the end of processing by " + node->name + " but there are still outstanding requests");
            bool requestedFrames = frameContext->reqList.size() > 0 && !frameProcessingDone;

            bool needsSort = requestedFrames;

            // memory pressure is sampled after every completed call
            // request cascades mostly happen up front so gating on them leaves long
            // stretches of pure frame production completely unmanaged exactly when usage climbs
            // the fastest, the wall clock pacing keeps the cost of this at a single clock read
            bool overLimit = core->memory->is_over_limit();
            bool overGPULimit = core->memory->is_gpu_over_limit();
            int64_t timeNow = steadyClockNow();
            if (timeNow - lastCacheSweep.load(std::memory_order_relaxed) >= ((overLimit || overGPULimit) ? pressureCacheSweepInterval : normalCacheSweepInterval)) {
                if (!cacheSweepActive.exchange(true)) {
                    lastCacheSweep = timeNow;
                    core->notifyCaches(overLimit, overGPULimit);
                    cacheSweepActive = false;
                }
            }

            lock.lock();

            if ((expectedAlloc > 0 || expectedGPUAlloc > 0) && idleThreads > 0)
                newWork.notify_one(); // tasks skipped by admission control may fit now

            if (requestedFrames) {
                assert(frameContext->numFrameRequests == 0);

                for (size_t i = 0; i < frameContext->reqList.size(); i++) {
                    assert(frameContext->reqList[i].second >= 0); // requestFrameFilter clamps
                    startInternalRequest(frameContextRef, frameContext->reqList[i]);
                }

                frameContext->numFrameRequests = frameContext->reqList.size();
                frameContext->reqList.clear();
            }

            if (overLimit || overGPULimit) {
                if (!overLimitSince) {
                    overLimitSince = timeNow;
                } else if (!flushCaches && timeNow - overLimitSince >= flushAfterOverInterval) {
                    flushCaches = true;
                    deferredLog = "Memory usage still over the limit, flushing pipeline";
                }
            } else {
                overLimitSince = 0;
            }

            if (frameProcessingDone && !frameContext->external)
                allContexts.erase(frameContext->key);

/////////////////////////////////////////////////////////////////////////////////////////////
// Notify all dependent contexts

            if (frameContext->hasError()) {
                for (size_t i = 0; i < frameContextRef->notifyCtxList.size(); i++) {
                    PVSFrameContext &notify = frameContextRef->notifyCtxList[i];
                    notify->setError(frameContextRef->getErrorMessage());

                    assert(notify->numFrameRequests > 0);
                    if (--notify->numFrameRequests == 0) {
                        queueTask(notify);
                        needsSort = true;
                    }
                }

                if (frameContext->external)
                    returnFrame(frameContext, f, lock);
            } else if (f) {
                for (size_t i = 0; i < frameContextRef->notifyCtxList.size(); i++) {
                    PVSFrameContext &notify = frameContextRef->notifyCtxList[i];
                    notify->availableFrames.push_back({frameContextRef->key, f});

                    assert(notify->numFrameRequests > 0);
                    if (--notify->numFrameRequests == 0) {
                        queueTask(notify);
                        needsSort = true;
                    }
                }

                if (frameContext->external)
                    returnFrame(frameContext, std::move(f), lock);
            } else if (requestedFrames) {
                // already scheduled, do nothing
            } else {
                std::string message = "No frame returned at the end of processing by " + node->name;
                lock.unlock();
                core->logFatal(message);
            }

            if (needsSort)
                tasks.sort(taskCmp);

            // Releasing the last reference to a GPU frame waits for the GPU to finish writing it. A finished call's frames are
            // therefore released without the lock, so other threads don't wait as well, and after the dependent contexts were
            // notified, so they don't either. Skipped without a GPU, where the extra unlock only slows down tiny frames.
            if (frameProcessingDone && core->vulkanDeviceIfUp()) {
                lock.unlock();
                f.reset();
                frameContextRef.reset();
                lock.lock();
            }
            break;
        }

        if (!ranTask || (activeThreads > maxThreads) || ((core->memory->is_over_limit() || core->memory->is_gpu_over_limit()) && activeThreads > 1)) {
            --activeThreads;
            if (stop) {
                lock.unlock();
                break;
            }
            
            bool shouldWait = true;

            if (++idleThreads == allThreads.size()) {
                if (flushCaches) {
                    core->clearCaches(true);
                    flushCaches = false;
                    lastCacheSweep = steadyClockNow();
                    overLimitSince = 0; // require another full interval over the limit before flushing again
                    std::swap(tasks, altTasks);
                    deferredLog = "Pipeline flushed, resuming processing";
                    // the thread can't notify itself ahead of waiting so instead skip the wait and just loop back around to check for work immediately
                    shouldWait = false;
                    ++activeThreads;
                    --idleThreads;
                    newWork.notify_all();
                } else {
                    allIdle.notify_one();
                }
            }

            if (shouldWait) {
                // We always need to wait here to unlock the taskLock mutex, if we don't no new work can be added to the queue and the thread will never wake up again
                // Wait predicates don't work since they're the equivalent of a wrapping while loop
                do {
                    newWork.wait(lock.native());
                } while (activeThreads >= maxThreads && !stop);
                --idleThreads;
                ++activeThreads;
            }
        }
    }
}

VSThreadPool::VSThreadPool(VSCore *core) : core(core), activeThreads(0), idleThreads(0), reqCounter(0), overLimitSince(0), lastCacheSweep(0), completedExternalFrames(0), inflightAllocation(0), processingThreads(0), cacheSweepActive(false), stopThreads(false), flushCaches(false) {
    setThreadCount(0);
}

size_t VSThreadPool::threadCount() {
    std::lock_guard<std::mutex> l(taskLock);
    VS_LOCK_HELD(vsLockTask);
    return maxThreads;
}

void VSThreadPool::spawnThread() {
    std::thread *thread = new std::thread(runTasksWrapper, this, std::ref(stopThreads));
    allThreads.insert(std::make_pair(thread->get_id(), thread));
    ++activeThreads;
}

size_t VSThreadPool::setThreadCount(size_t threads) {
    bool countWarning = false;
    size_t result;
    {
        std::lock_guard<std::mutex> l(taskLock);
        VS_LOCK_HELD(vsLockTask);
        maxThreads = threads > 0 ? threads : getNumAvailableThreads();
        if (maxThreads == 0) {
            maxThreads = 1;
            countWarning = true;
        }
        overLimitSince = 0;
        result = maxThreads;
    }
    if (countWarning)
        core->logMessage(mtWarning, "Couldn't detect optimal number of threads. Thread count set to 1.");
    return result;
}

void VSThreadPool::queueTask(const PVSFrameContext &ctx) {
    assert(ctx);
    tasks.push_front(ctx);
    wakeThread();
}

void VSThreadPool::wakeThread() {
    size_t numActive = activeThreads;
    if (numActive < maxThreads) {
        if ((core->memory->is_over_limit() || core->memory->is_gpu_over_limit()) && numActive > 0) {
            // do nothing
        } else {
            if (idleThreads == 0) // newly spawned threads are active so no need to notify an additional thread
                spawnThread();
            else
                newWork.notify_one();
        }
    }
}

void VSThreadPool::startExternal(const PVSFrameContext &context) {
    assert(context);
    std::lock_guard<std::mutex> l(taskLock);
    VS_LOCK_HELD(vsLockTask);
    context->reqOrder = ++reqCounter;
    context->reserveThread = context->reserveThread && (allThreads.count(std::this_thread::get_id()) > 0);
    if (context->reserveThread)
        --activeThreads;
    assert(context);
    // A reserveThread request comes from a pool thread that immediately blocks waiting for this exact
    // frame. Parking it in altTasks during a flush would deadlock: the blocked thread never becomes idle,
    // so the altTasks->tasks swap (which only fires once every pool thread is idle) can never run, so the
    // request that would unblock it is never processed. Queue those normally; only genuinely external
    // (non-pool-thread) requests can be safely deferred until the flush completes.
    if (flushCaches && !context->reserveThread) {
        altTasks.push_back(context);
    } else {
        tasks.push_back(context); // external requests can't be combined so just add to queue
        wakeThread();
    }
}

void VSThreadPool::returnFrame(VSFrameContext *rCtx, PVSFrame f, VSTrackedLock &lock) {
    assert(rCtx->frameDone);
    completedExternalFrames.fetch_add(1, std::memory_order_relaxed);
    bool outputLock = rCtx->lockOnOutput;
    bool reserveThread = rCtx->reserveThread;
    // we need to unlock here so the callback may request more frames without causing a deadlock
    // AND so that slow callbacks will only block operations in this thread, not all the others
    lock.unlock();

    // don't hold on to frame references only used for processing while waiting to output
    rCtx->availableFrames.clear();

    VS_LOCK_BOUNDARY("an application's frameDone");
    if (rCtx->hasError()) {
        if (outputLock)
            callbackLock.lock();
        rCtx->frameDone(rCtx->userData, nullptr, rCtx->key.second, rCtx->key.first, rCtx->errorMessage.c_str());
        if (outputLock)
            callbackLock.unlock();
    } else {
        f->add_ref();
        if (outputLock)
            callbackLock.lock();

        rCtx->frameDone(rCtx->userData, f.get(), rCtx->key.second, rCtx->key.first, nullptr);
        if (outputLock)
            callbackLock.unlock();
    }
    if (core->enableFrameRefDebug)
        core->logMessage(mtInformation, core->getFrameRefInfo());
    // the callback may have freed the frame and its cache let go of it, and releasing the last reference to a GPU frame
    // waits for the GPU to finish writing it
    f.reset();
    lock.lock();
    if (reserveThread)
        ++activeThreads;
}

void VSThreadPool::startInternalRequest(const PVSFrameContext &notify, NodeOutputKey key) {
    //technically this could be done by walking up the context chain and add a new notification to the correct one
    //unfortunately this would probably be quite slow for deep scripts so just hope the cache catches it

    auto it = allContexts.find(key);
    if (it != allContexts.end()) {
        PVSFrameContext &ctx = it->second;
        ctx->notifyCtxList.push_back(notify);
        ctx->reqOrder = std::min(ctx->reqOrder, notify->reqOrder);
    } else {
        PVSFrameContext ctx = new VSFrameContext(key, notify);
        // create a new context and append it to the tasks
        allContexts.insert(std::make_pair(key, ctx));
        queueTask(ctx);
    }
}

void VSThreadPool::waitForDone() {
    std::unique_lock<std::mutex> m(taskLock);
    VS_LOCK_HELD(vsLockTask);
    if (idleThreads < allThreads.size())
        allIdle.wait(m, [&] { return idleThreads == allThreads.size(); });
}

VSThreadPool::~VSThreadPool() {
    VSTrackedLock m(taskLock, vsLockTask);
    stopThreads = true;

    while (!allThreads.empty()) {
        auto iter = allThreads.begin();
        auto thread = iter->second;
        newWork.notify_all();
        m.unlock();
        thread->join();
        m.lock();
        allThreads.erase(iter);
        delete thread;
        newWork.notify_all();
    }

    assert(activeThreads == 0);
    assert(idleThreads == 0);
};
