// Hand-over between threads (StageQueue, IndexPool): order and completeness
// under load, bounded memory, closing, aborting while a side sleeps, cost.

#include "Support/TestCheck.h"
#include "backend/Concurrency/IndexPool.h"
#include "backend/Concurrency/StageQueue.h"

#include <chrono>
#include <memory>
#include <thread>

using fxtest::check;

namespace {

double secondsSince(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void testOrderAndCost() {
    constexpr int Items = 1000000;
    StageQueue<int> queue(3);
    const auto start = std::chrono::steady_clock::now();
    std::thread producer([&] {
        for (int i = 0; i < Items; ++i) {
            queue.push(int(i));
        }
        queue.close();
    });
    int expected = 0;
    int item = 0;
    while (queue.pop(&item)) {
        if (item != expected) {
            break;
        }
        ++expected;
    }
    queue.abort();
    producer.join();
    std::printf("stage queue: %.0f ns per item\n", secondsSince(start) * 1e9 / Items);
    check(expected == Items, QStringLiteral("Item %1 is missing or out of order.").arg(expected));
}

// A slow consumer bounds what is alive; popped items leave nothing behind.
void testBounded() {
    StageQueue<std::shared_ptr<int>> queue(2);
    const auto token = std::make_shared<int>(0);
    std::thread producer([&] {
        for (int i = 0; i < 20; ++i) {
            queue.push(std::shared_ptr<int>(token));
        }
        queue.close();
    });
    long highest = 0;
    std::shared_ptr<int> item;
    while (queue.pop(&item)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        highest = std::max(highest, token.use_count());
        item.reset();
    }
    producer.join();
    // token, the popped one, two queued, one about to be pushed.
    check(highest <= 5, QStringLiteral("%1 items alive.").arg(highest));
    check(token.use_count() == 1, QStringLiteral("The ring keeps popped items."));
    check(queue.producerWaitNs() > 0, QStringLiteral("The producer never waited for the consumer."));
}

void testAbort() {
    // Each side asleep, then aborted: both return at once.
    for (const bool full : {false, true}) {
        StageQueue<int> queue(1);
        if (full) {
            queue.push(1);
        }
        bool result = true;
        std::thread sleeper([&] {
            int item = 0;
            result = full ? queue.push(2) : queue.pop(&item);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        const auto start = std::chrono::steady_clock::now();
        queue.abort();
        sleeper.join();
        check(!result && secondsSince(start) < 0.5, QStringLiteral("abort() did not wake a sleeping thread."));
    }
}

void testIndexPool() {
    IndexPool pool;
    pool.reset(3);
    const int a = pool.acquire();
    const int b = pool.acquire();
    const int c = pool.acquire();
    check(a == 0 && b == 1 && c == 2, QStringLiteral("The pool hands out the lowest free index."));
    std::thread releaser([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pool.release(1);
    });
    check(pool.acquire() == 1, QStringLiteral("acquire() waits for the released index."));
    releaser.join();
    std::thread closer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        pool.close();
    });
    check(pool.acquire() == -1, QStringLiteral("close() ends a waiting acquire()."));
    closer.join();
    pool.reset(IndexPool::Maximum);
    for (int i = 0; i < IndexPool::Maximum; ++i) {
        check(pool.acquire() == i, QStringLiteral("All 64 indices are usable."));
    }
}

} // namespace

int main() {
    testOrderAndCost();
    testBounded();
    testAbort();
    testIndexPool();
    return fxtest::finish("stage_queue_tests");
}
