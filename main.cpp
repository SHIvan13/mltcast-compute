#include "node.hpp"
#include "rt.hpp"

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>

int main(int argc, char** argv) {
    Config cfg;

    try {
        if (!parse_cli_and_config(argc, argv, cfg)) {
            return 0;
        }

        // Тестовый краш сразу при старте (если включён и не задан конкретный цикл)
        if (is_crash_enabled(cfg) && cfg.crash_cycle < 0) {
            trigger_crash(cfg.crash_mode);
        }

        // Настройка CPU affinity и PREEMPT_RT (SCHED_FIFO, mlockall, C-states)
        RealtimeGuard rt_guard;
        rt_guard.apply(cfg);

        MulticastNode node(cfg);
        node.wait_for_peers();

        uint32_t timeouts = 0;
        auto latencies = node.run(timeouts);

        std::ofstream f(cfg.out_file);
        f << "cycle,latency_us\n";
        for (size_t i = 0; i < latencies.size(); ++i)
            f << i << "," << std::fixed << std::setprecision(3) << latencies[i] << "\n";

        if (!latencies.empty()) {
            auto sorted = latencies;
            std::sort(sorted.begin(), sorted.end());
            auto pct = [&](double p) { return sorted[static_cast<size_t>(p * (sorted.size() - 1))]; };

            std::cout << "[Node " << cfg.node_id << "] cycles=" << latencies.size()
                      << " | size=" << cfg.data_size
                      << "B | p50=" << pct(0.50) << "us | p95=" << pct(0.95)
                      << "us | p99=" << pct(0.99) << "us | max=" << sorted.back()
                      << "us | timeouts=" << timeouts << " | chk=" << node.checksum() << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
