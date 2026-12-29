#pragma once
// Synchronous batches of independent CPU work. No GTA pointers or callbacks on workers.
#include <algorithm>
#include <atomic>
#include <exception>
#include <windows.h>
#include <xmmintrin.h>

namespace selfdrive::planning::batch {
inline constexpr size_t kLanes = 4; // includes the submitting thread

// Parallel test worlds already occupy the pool. Do not fork another batch
// inside one of their callbacks (or wait on children in the same pool).
inline thread_local bool inBatch = false;

// Work is claimed dynamically (different paths have different costs), but
// the consumer writes to slots by index, never in completion order.
template<class F>
void Run(size_t count, size_t minimumPerLane, F visit) {
    if (inBatch) {
        for (size_t i = 0; i < count; ++i) visit(i, 0);
        return;
    }
    static const size_t processors = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    const size_t lanes = std::min({processors, kLanes, count / minimumPerLane});
    struct Job {
        F& visit;
        size_t count;
        unsigned control;
        std::atomic<size_t> next{0}, worker{1};
        std::exception_ptr errors[kLanes]{};

        void Drain(size_t lane) noexcept {
            inBatch = true;
            try {
                for (;;) {
                    const size_t i = next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= count) break;
                    visit(i, lane);
                }
            } catch (...) {
                errors[lane] = std::current_exception();
                next.store(count, std::memory_order_relaxed);
            }
            inBatch = false;
        }
        static void CALLBACK Work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
            auto& job = *static_cast<Job*>(context);
            // GTA may use different SSE rounding/denormal settings than the pool.
            const unsigned saved = _mm_getcsr();
            _mm_setcsr(job.control);
            job.Drain(job.worker.fetch_add(1, std::memory_order_relaxed));
            _mm_setcsr(saved);
        }
    } job{visit, count, _mm_getcsr()};

    PTP_WORK work = lanes > 1 ? CreateThreadpoolWork(Job::Work, &job, nullptr) : nullptr;
    if (!work) {
        for (size_t i = 0; i < count; ++i) visit(i, 0);
        return;
    }
    for (size_t i = 1; i < lanes; ++i) SubmitThreadpoolWork(work);
    job.Drain(0);
    // All indices have been claimed. Cancel callbacks still queued, join the
    // rest before the stack frame or the hot-reloadable module can go away.
    WaitForThreadpoolWorkCallbacks(work, TRUE);
    CloseThreadpoolWork(work);
    for (const auto& error : job.errors) if (error) std::rethrow_exception(error);
}
} // namespace selfdrive::planning::batch
