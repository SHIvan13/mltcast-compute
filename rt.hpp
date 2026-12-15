#pragma once

#include "config.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <sched.h>
#include <sys/mman.h>
#include <unistd.h>

class RealtimeGuard {
public:
    RealtimeGuard() = default;
    ~RealtimeGuard() {
        if (dma_latency_fd_ >= 0) {
            close(dma_latency_fd_);
        }
    }

    RealtimeGuard(const RealtimeGuard&) = delete;
    RealtimeGuard& operator=(const RealtimeGuard&) = delete;

    void apply(const Config& cfg) {
        // 1. Привязка процесса/потока к одному ядру CPU (affinity)
        if (cfg.cpu >= 0) {
            cpu_set_t cpuset;
            CPU_ZERO(&cpuset);
            CPU_SET(cfg.cpu, &cpuset);
            if (sched_setaffinity(0, sizeof(cpuset), &cpuset) != 0) {
                std::cerr << "[RT WARN] sched_setaffinity(cpu=" << cfg.cpu
                          << ") failed: " << std::strerror(errno) << "\n";
            } else {
                std::cout << "[Node " << cfg.node_id << "] RT: pinned to CPU "
                          << cfg.cpu << "\n";
            }
        }

        // 2. Блокировка памяти в RAM (исключает page faults в реальном времени)
        const bool want_mlock = cfg.mlock_mem || (cfg.rt_priority > 0);
        if (want_mlock) {
            if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
                std::cerr << "[RT WARN] mlockall() failed: " << std::strerror(errno)
                          << " (run with sudo or CAP_IPC_LOCK)\n";
            } else {
                prefault_stack();
                std::cout << "[Node " << cfg.node_id << "] RT: memory locked (mlockall) & stack prefaulted\n";
            }
        }

        // 3. Планировщик реального времени SCHED_FIFO для PREEMPT_RT
        if (cfg.rt_priority > 0) {
            sched_param param{};
            param.sched_priority = cfg.rt_priority;
            if (sched_setscheduler(0, SCHED_FIFO, &param) != 0) {
                std::cerr << "[RT WARN] sched_setscheduler(SCHED_FIFO, prio=" << cfg.rt_priority
                          << ") failed: " << std::strerror(errno)
                          << " (run with sudo or CAP_SYS_NICE)\n";
            } else {
                std::cout << "[Node " << cfg.node_id << "] RT: SCHED_FIFO priority="
                          << cfg.rt_priority << "\n";
            }
        }

        // 4. Запрет глубоких C-states (сна CPU) через /dev/cpu_dma_latency
        if (cfg.disable_cstates) {
            dma_latency_fd_ = open("/dev/cpu_dma_latency", O_WRONLY);
            if (dma_latency_fd_ < 0) {
                std::cerr << "[RT WARN] open(/dev/cpu_dma_latency) failed: "
                          << std::strerror(errno) << " (run with sudo)\n";
            } else {
                int32_t target_latency_us = 0;
                if (write(dma_latency_fd_, &target_latency_us, sizeof(target_latency_us)) !=
                    static_cast<ssize_t>(sizeof(target_latency_us))) {
                    std::cerr << "[RT WARN] write(/dev/cpu_dma_latency) failed: "
                              << std::strerror(errno) << "\n";
                    close(dma_latency_fd_);
                    dma_latency_fd_ = -1;
                } else {
                    std::cout << "[Node " << cfg.node_id
                              << "] RT: /dev/cpu_dma_latency set to 0us (C-states disabled)\n";
                }
            }
        }
    }

private:
    int dma_latency_fd_ = -1;

    // Прогрев стека, чтобы избежать page faults во время горячего цикла
    static void prefault_stack() {
        constexpr size_t STACK_PREFAULT_BYTES = 64 * 1024;
        volatile uint8_t dummy[STACK_PREFAULT_BYTES];
        for (size_t i = 0; i < STACK_PREFAULT_BYTES; i += 4096) {
            dummy[i] = 0;
        }
        (void)dummy[0];
    }
};
