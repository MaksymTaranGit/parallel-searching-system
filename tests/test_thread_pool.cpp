#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/thread_pool.h"

namespace {

TEST(ThreadPoolTest, ThreadCountAndZeroClamping) {
  ThreadPool zero_pool(0);
  EXPECT_EQ(zero_pool.thread_count(), 1U);

  ThreadPool single_pool(1);
  EXPECT_EQ(single_pool.thread_count(), 1U);

  ThreadPool multi_pool(4);
  EXPECT_EQ(multi_pool.thread_count(), 4U);
}

TEST(ThreadPoolTest, ExecutesLargeBatchInParallel) {
  ThreadPool pool(4);
  constexpr int total_tasks = 1000;
  std::atomic<int> completed{0};

  for (int i = 0; i < total_tasks; ++i) {
    pool.enqueue([&completed]() {
      completed.fetch_add(1, std::memory_order_relaxed);
    });
  }

  pool.wait_all();
  EXPECT_EQ(completed.load(std::memory_order_acquire), total_tasks);
}

TEST(ThreadPoolTest, WaitAllBlocksUntilActiveTasksComplete) {
  ThreadPool pool(2);

  std::promise<void> task_started_promise;
  std::future<void> task_started = task_started_promise.get_future();

  std::promise<void> release_promise;
  std::shared_future<void> release_gate = release_promise.get_future().share();

  std::atomic<bool> task_finished{false};

  pool.enqueue([&]() {
    task_started_promise.set_value();
    release_gate.wait();
    task_finished.store(true, std::memory_order_release);
  });

  // Ensure the worker has popped the task from the queue and is actively running it.
  ASSERT_EQ(task_started.wait_for(std::chrono::seconds(2)), std::future_status::ready);

  std::promise<void> wait_all_returned_promise;
  std::future<void> wait_all_returned = wait_all_returned_promise.get_future();

  std::thread waiter([&]() {
    pool.wait_all();
    wait_all_returned_promise.set_value();
  });

  // Queue is empty, but active_tasks_ == 1 -> wait_all() must still block.
  EXPECT_EQ(wait_all_returned.wait_for(std::chrono::milliseconds(50)),
            std::future_status::timeout);
  EXPECT_FALSE(task_finished.load(std::memory_order_acquire));

  release_promise.set_value();
  ASSERT_EQ(wait_all_returned.wait_for(std::chrono::seconds(2)),
            std::future_status::ready);
  EXPECT_TRUE(task_finished.load(std::memory_order_acquire));

  waiter.join();
}

TEST(ThreadPoolTest, RepeatedWaitAllOnEmptyAndMultipleBatches) {
  ThreadPool pool(3);

  pool.wait_all();
  pool.wait_all();

  std::atomic<int> sum{0};
  for (int i = 1; i <= 50; ++i) {
    pool.enqueue([&sum, i]() { sum.fetch_add(i, std::memory_order_relaxed); });
  }
  pool.wait_all();
  EXPECT_EQ(sum.load(std::memory_order_acquire), 1275);

  for (int i = 1; i <= 50; ++i) {
    pool.enqueue([&sum, i]() { sum.fetch_add(i, std::memory_order_relaxed); });
  }
  pool.wait_all();
  EXPECT_EQ(sum.load(std::memory_order_acquire), 2550);

  pool.wait_all();
}

TEST(ThreadPoolTest, SingleThreadPoolExecutesAllTasksInOrder) {
  ThreadPool pool(1);
  std::vector<int> execution_order;

  for (int i = 0; i < 32; ++i) {
    pool.enqueue([&execution_order, i]() {
      execution_order.push_back(i);
    });
  }
  pool.wait_all();

  ASSERT_EQ(execution_order.size(), 32U);
  for (int i = 0; i < 32; ++i) {
    EXPECT_EQ(execution_order[static_cast<std::size_t>(i)], i);
  }
}

TEST(ThreadPoolTest, ExceptionInsideTaskDoesNotBreakPool) {
  ThreadPool pool(2);
  std::atomic<int> good_tasks{0};

  pool.enqueue([]() { throw std::runtime_error("intentional test failure"); });
  for (int i = 0; i < 20; ++i) {
    pool.enqueue([&good_tasks]() {
      good_tasks.fetch_add(1, std::memory_order_relaxed);
    });
  }

  pool.wait_all();
  EXPECT_EQ(good_tasks.load(std::memory_order_acquire), 20);
}

TEST(ThreadPoolTest, DestructorDrainsPendingTasksWithoutWaitAll) {
  std::atomic<int> completed{0};
  constexpr int task_count = 64;

  {
    ThreadPool pool(4);
    for (int i = 0; i < task_count; ++i) {
      pool.enqueue([&completed]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        completed.fetch_add(1, std::memory_order_relaxed);
      });
    }
  }

  EXPECT_EQ(completed.load(std::memory_order_acquire), task_count);
}

}  // namespace
