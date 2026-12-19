#include "threadpool.h"
#include <array>
#include <atomic>
#include <iostream>
#include <latch>
#include <string>
#include <thread>

int main() {
    ThreadPool pool(1);
    for (int round = 0; round < 100; ++round) {
        std::latch entered(1), ready(1), done(8);
        std::string actual;
        // 占住唯一的工作线程，等两个队列都填好再开始出队。
        pool.AddTask([&] { entered.count_down(); ready.wait(); });
        entered.wait();
        for (char id : std::string("abc12345")) {
            pool.AddTask([&, id] {
                actual += id;
                done.count_down();
            }, id >= '1' && id <= '5');
        }
        ready.count_down();
        done.wait();
        if (actual != "1a2b3c45") {
            std::cerr << "Unexpected task order: " << actual << '\n';
            pool.stop();
            return 1;
        }
    }
    pool.stop();
    std::cout << "100 rounds of single worker FIFO and interleaving passed\n";

    ThreadPool workers(4);
    std::latch priorityDone(1);
    workers.AddTask([&] { priorityDone.count_down(); }, true);
    priorityDone.wait();

    constexpr int producers = 8, perProducer = 1000;
    std::array<std::atomic<int>, producers * perProducer> calls{};
    std::latch start(producers), done(calls.size());
    std::array<std::thread, producers> senders;
    for (int i = 0; i < producers; ++i) {
        senders[i] = std::thread([&, i] {
            start.arrive_and_wait();
            for (int id = i * perProducer; id < (i + 1) * perProducer; ++id) {
                workers.AddTask([&, id] {
                    if (++calls[id] == 1) done.count_down();
                }, id % 2 == 0);
            }
        });
    }
    for (auto& sender : senders) sender.join();
    done.wait();
    workers.stop();
    for (int count : calls) {
        if (count != 1) {
            std::cerr << "Task executed " << count << " times\n";
            return 1;
        }
    }
    std::cout << "Priority-only dispatch and 8000 distinct tasks on four workers passed\n";
}
