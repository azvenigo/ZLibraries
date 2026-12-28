#pragma once

#include <vector>
#include <queue>
#include <memory>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <semaphore>
#include <future>
#include <functional>
#include <atomic>
#include <stdexcept>
#include <assert.h>

//////////////////////////////////////////////////////////////////////////////////////////////////
// ThreadPool: a fixed set of worker threads draining a shared task queue.
//
// Two ways to submit. Both block the calling thread once maxQueueDepth tasks are outstanding, so a fast
// producer cannot outrun the workers and exhaust memory. A task that itself submits to the same pool can
// deadlock against that bound.
//
//   enqueue()           returns a std::future for the result. Submitting to a stopped pool returns a
//                       future whose get() throws std::runtime_error naming that cause.
//   enqueue_detached()  no future. An exception thrown by the task is swallowed.
//
// The destructor sets the stop flag and joins every worker, so it blocks until all queued work has run.
// Detached tasks submitted after destruction begins are silently dropped.
//////////////////////////////////////////////////////////////////////////////////////////////////
class ThreadPool
{
public:
    ThreadPool(size_t threads = std::thread::hardware_concurrency(), size_t maxQueueDepth = 50)
        : stop(false)
        , queueSemaphore(static_cast<ptrdiff_t>(maxQueueDepth))
    {
        // hardware_concurrency() may report 0. A pool with no workers would wedge every submitter once the
        // queue filled.
        if (threads == 0)
            threads = 1;

        for (size_t i = 0; i < threads; ++i)
            workers.emplace_back([this] {
            for (;;)
            {
                std::function<void()> task;
                {
                    std::unique_lock<std::mutex> lock(this->queue_mutex);
                    this->condition.wait(lock,
                        [this] { return this->stop || !this->tasks.empty(); });
                    if (this->stop && this->tasks.empty())
                        return;
                    task = std::move(this->tasks.front());
                    this->tasks.pop();
                    this->queuedCount.fetch_sub(1, std::memory_order_relaxed);
                }

                // A throwing task must not take down the worker thread or strand its queue slot. enqueue()
                // wraps the call in a packaged_task, so only a detached task can reach the catch.
                try
                {
                    task();
                }
                catch (...)
                {
                }

                queueSemaphore.release();  // Allow one more task to be queued
            }
                });
    }

    template<class F, class... Args>
    void enqueue_detached(F&& f, Args&&... args)
    {
        queueSemaphore.acquire();  // Block if queue is full

        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            if (!stop)
            {
                tasks.emplace([f = std::forward<F>(f),
                    ...args = std::forward<Args>(args)]() mutable {
                        std::invoke(std::move(f), std::move(args)...);
                    });
                queuedCount.fetch_add(1, std::memory_order_relaxed);
            }
            else
            {
                queueSemaphore.release();  // Free the slot if stopped
            }
        }
        condition.notify_one();
    }

    template<class F, class... Args>
    auto enqueue(F&& f, Args&&... args) -> std::future<std::invoke_result_t<F, Args...> >
    {
        using return_type = std::invoke_result_t<F, Args...>;

        queueSemaphore.acquire();  // Block if queue is full

        // Not std::bind: it rewrites placeholders and unwraps reference_wrapper, so what it calls can
        // disagree with the invoke_result_t above. Its result type also goes through the deprecated
        // std::result_of in libstdc++, which -Werror rejects.
        auto task = std::make_shared< std::packaged_task<return_type()> >(
            [f = std::forward<F>(f), ...args = std::forward<Args>(args)]() mutable -> return_type
            {
                return std::invoke(std::move(f), std::move(args)...);
            }
        );

        std::future<return_type> res = task->get_future();
        {
            std::unique_lock<std::mutex> lock(queue_mutex);

            if (!stop)
            {
                tasks.emplace([task]() { (*task)(); });
                queuedCount.fetch_add(1, std::memory_order_relaxed);
            }
            else
            {
                queueSemaphore.release();  // Free the slot if stopped

                // The task will never run. Abandoning its shared state would make get() throw an
                // uninformative "broken promise", so hand back an exception that names the cause.
                std::promise<return_type> broken;
                res = broken.get_future();
                broken.set_exception(std::make_exception_ptr(
                    std::runtime_error("ThreadPool::enqueue() called after the pool was stopped")));
            }
        }
        condition.notify_one();
        return res;
    }

    ~ThreadPool()
    {
        {
            std::unique_lock<std::mutex> lock(queue_mutex);
            stop = true;
        }
        condition.notify_all();
        for (std::thread& worker : workers)
            worker.join();
    }

    size_t num_workers() const { return workers.size(); }

    // Tasks queued but not yet picked up by a worker. Lock free, so it can be read from a progress display
    // at any time.
    size_t num_queued_tasks() const { return queuedCount.load(std::memory_order_relaxed); }

private:
    std::vector<std::thread> workers;
    std::queue<std::function<void()>> tasks;
    std::mutex queue_mutex;
    std::condition_variable condition;
    bool stop;

    // Mirrors tasks.size(), maintained under queue_mutex but readable without it. Reading
    // std::queue::size() while a worker pops is a data race, not merely a stale answer.
    std::atomic<size_t> queuedCount{ 0 };

    // Bounds the queue depth: acquired on submit, released when a task finishes or could not be queued
    std::counting_semaphore<> queueSemaphore;
};
