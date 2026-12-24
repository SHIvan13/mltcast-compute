#pragma once

#include "config.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

constexpr size_t MAX_NODES    = 10;
constexpr size_t MAX_PAYLOAD  = 102400; // 100 КБ
constexpr size_t CHUNK_SIZE   = 1400;   // Без IP-фрагментации при MTU 1500
constexpr size_t MAX_CHUNKS   = (MAX_PAYLOAD + CHUNK_SIZE - 1) / CHUNK_SIZE;
constexpr uint32_t SYNC_MAGIC = 0xFFFFFFFF;

// Функция принудительного краша программы для тестирования (отказоустойчивость, таймауты, GDB core)
[[noreturn]] inline void trigger_crash(const std::string& mode = "segfault") {
    const std::string m = config_detail::to_lower(mode);
    std::cerr << "[CRASH TEST] Triggering intentional crash (mode=" << m << ")\n" << std::flush;

    if (m == "segfault" || m == "sigsegv") {
        std::raise(SIGSEGV);
    } else if (m == "abort" || m == "sigabrt") {
        std::abort();
    } else if (m == "divzero" || m == "sigfpe") {
        std::raise(SIGFPE);
    } else if (m == "sigkill" || m == "kill") {
        std::raise(SIGKILL);
    } else if (m == "exception" || m == "throw") {
        throw std::runtime_error("Intentional test crash (exception)");
    } else {
        std::cerr << "[CRASH TEST] Unknown crash mode '" << mode << "', falling back to abort()\n" << std::flush;
        std::abort();
    }
    std::abort();
}

struct PacketHeader {
    uint32_t cycle_id;
    uint16_t sender_id;
    uint16_t chunk_idx;
    uint16_t total_chunks;
    uint16_t chunk_len;
};

class MulticastNode {
public:
    explicit MulticastNode(const Config& cfg) : cfg_(cfg), crash_enabled_(is_crash_enabled(cfg)) {
        if (cfg_.num_nodes < 2 || cfg_.num_nodes > MAX_NODES)
            throw std::invalid_argument("num_nodes must be in [2, 10]");
        if (cfg_.node_id >= cfg_.num_nodes)
            throw std::invalid_argument("node_id must be in [0, num_nodes - 1]");
        if (cfg_.data_size == 0 || cfg_.data_size > MAX_PAYLOAD)
            throw std::invalid_argument("data_size must be in [1, 102400]");

        total_chunks_ = (cfg_.data_size + CHUNK_SIZE - 1) / CHUNK_SIZE;
        send_buf_.resize(cfg_.data_size);
        result_buf_.resize(cfg_.data_size);
        for (size_t i = 0; i < cfg_.data_size; ++i)
            send_buf_[i] = static_cast<uint8_t>((i + cfg_.node_id) & 0xFF);

        // Предвыделяем 2 слота под текущий (c & 1) и следующий ((c + 1) & 1) циклы
        recv_buf_.assign(2 * MAX_NODES * MAX_PAYLOAD, 0);
        clear_slot(0);
        clear_slot(1);

        setup_socket();
    }

    ~MulticastNode() {
        if (sock_ >= 0) close(sock_);
    }

    // Стартовый барьер: ждём, пока все узлы выйдут на связь (без потери ранних пакетов цикла 0)
    void wait_for_peers() {
        std::cout << "[Node " << cfg_.node_id << "] Init: mode=sequential (0->1->...->"
                  << (cfg_.num_nodes - 1) << ") | nodes=" << cfg_.num_nodes
                  << " | size=" << cfg_.data_size << "B (" << total_chunks_ << " chunks)";
        if (cfg_.duration_sec > 0.0) {
            std::cout << " | duration=" << cfg_.duration_sec << "s";
        } else {
            std::cout << " | cycles=" << cfg_.cycles;
        }
        std::cout << " | mcast=" << cfg_.mcast_ip << ":" << cfg_.port
                  << " | iface=" << (cfg_.iface_ip.empty() ? "INADDR_ANY" : cfg_.iface_ip)
                  << " | loopback=" << (cfg_.loopback ? "on" : "off")
                  << " | timeout=" << cfg_.timeout_us << "us";
        if (crash_enabled_) {
            std::cout << " | crash=" << cfg_.crash_mode << "@" << cfg_.crash_cycle;
        }
        std::cout << std::endl;

        std::array<bool, MAX_NODES> ready{};
        ready[cfg_.node_id] = true;
        uint16_t ready_count = 1;

        std::cout << "[Node " << cfg_.node_id << "] Waiting for peers (1/" << cfg_.num_nodes
                  << " ready)..." << std::endl;

        PacketHeader sync_pkt{SYNC_MAGIC, cfg_.node_id, 0, 1, 0};
        alignas(64) uint8_t buf[sizeof(PacketHeader) + CHUNK_SIZE];

        const auto wait_start = std::chrono::steady_clock::now();
        auto last_log = wait_start;

        while (ready_count < cfg_.num_nodes) {
            sendto(sock_, &sync_pkt, sizeof(sync_pkt), 0,
                   reinterpret_cast<sockaddr*>(&mcast_addr_), sizeof(mcast_addr_));

            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
            while (ready_count < cfg_.num_nodes && std::chrono::steady_clock::now() < deadline) {
                ssize_t n = recvfrom(sock_, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
                if (n >= static_cast<ssize_t>(sizeof(PacketHeader))) {
                    auto* hdr = reinterpret_cast<PacketHeader*>(buf);
                    if (hdr->cycle_id == SYNC_MAGIC) {
                        if (hdr->sender_id < cfg_.num_nodes && !ready[hdr->sender_id]) {
                            ready[hdr->sender_id] = true;
                            ++ready_count;
                            std::cout << "[Node " << cfg_.node_id << "] Peer " << hdr->sender_id
                                      << " connected (" << ready_count << "/" << cfg_.num_nodes
                                      << " ready)" << std::endl;
                        }
                    } else {
                        stash_early_packet(buf, n);
                    }
                }
            }

            auto now = std::chrono::steady_clock::now();
            if (ready_count < cfg_.num_nodes && (now - last_log) >= std::chrono::seconds(1)) {
                auto waited_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - wait_start).count();
                std::cout << "[Node " << cfg_.node_id << "] Still waiting (" << waited_ms
                          << " ms): " << ready_count << "/" << cfg_.num_nodes << " ready, missing:";
                for (uint16_t id = 0; id < cfg_.num_nodes; ++id) {
                    if (!ready[id]) std::cout << " " << id;
                }
                std::cout << std::endl;
                last_log = now;
            }
        }

        // Контрольный залп, чтобы отстающие узлы тоже вышли из барьера;
        // параллельно сохраняем ранние пакеты цикла 0 от узла 0, если он стартовал чуть раньше
        for (int i = 0; i < 3; ++i) {
            sendto(sock_, &sync_pkt, sizeof(sync_pkt), 0,
                   reinterpret_cast<sockaddr*>(&mcast_addr_), sizeof(mcast_addr_));
            auto step_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
            while (std::chrono::steady_clock::now() < step_deadline) {
                ssize_t n = recvfrom(sock_, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr);
                if (n >= static_cast<ssize_t>(sizeof(PacketHeader))) {
                    auto* hdr = reinterpret_cast<PacketHeader*>(buf);
                    if (hdr->cycle_id != SYNC_MAGIC) {
                        stash_early_packet(buf, n);
                    }
                }
            }
        }

        // Очищаем остатки sync-пакетов из сокета, не теряя пакеты циклов 0 и 1
        ssize_t n;
        while ((n = recvfrom(sock_, buf, sizeof(buf), MSG_DONTWAIT, nullptr, nullptr)) > 0) {
            if (n >= static_cast<ssize_t>(sizeof(PacketHeader))) {
                auto* hdr = reinterpret_cast<PacketHeader*>(buf);
                if (hdr->cycle_id != SYNC_MAGIC) {
                    stash_early_packet(buf, n);
                }
            }
        }

        auto total_wait_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - wait_start).count();
        std::cout << "[Node " << cfg_.node_id << "] All " << cfg_.num_nodes
                  << " peers ready in " << total_wait_ms << " ms. Starting ";
        if (cfg_.duration_sec > 0.0) {
            std::cout << "timed sequential run for " << cfg_.duration_sec << "s..." << std::endl;
        } else {
            std::cout << cfg_.cycles << " sequential cycles..." << std::endl;
        }
    }

    // Основной цикл последовательного обмена по очереди:
    //   turn = 0: узел 0 отправляет всем, остальные ждут все чанки от узла 0
    //   turn = 1: узел 1 отправляет всем, остальные ждут все чанки от узла 1
    //   ...
    //   turn = N-1: последний узел отправляет всем, остальные ждут все чанки от него
    //   далее: вычисление результата над всеми полученными данными (включая от последнего узла)
    //
    // Время цикла (t1 - t0): от начала отправки первым узлом (узел 0) до завершения вычислений
    // после получения данных от последнего узла в очереди (узел N-1).
    std::vector<double> run(uint32_t& timeouts_out) {
        const bool timed_mode = cfg_.duration_sec > 0.0;
        std::vector<double> latencies_us;
        latencies_us.reserve(timed_mode ? 65536 : cfg_.cycles);
        timeouts_out = 0;

        alignas(64) uint8_t pkt_buf[sizeof(PacketHeader) + CHUNK_SIZE];

        const auto run_start = std::chrono::steady_clock::now();
        const auto run_end = run_start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(cfg_.duration_sec));

        for (uint32_t c = 0; timed_mode ? (std::chrono::steady_clock::now() < run_end) : (c < cfg_.cycles); ++c) {
            if (crash_enabled_ && cfg_.crash_cycle >= 0 &&
                c == static_cast<uint32_t>(cfg_.crash_cycle)) {
                trigger_crash(cfg_.crash_mode);
            }

            const int slot = c & 1;
            // Засекаем начало цикла (для узла 0 — ровно перед началом его отправки)
            const auto t0 = std::chrono::steady_clock::now();

            bool timed_out = false;
            bool duration_reached = false;

            // Последовательная передача по очереди: 0 -> 1 -> ... -> num_nodes - 1
            for (uint16_t turn = 0; turn < cfg_.num_nodes; ++turn) {
                if (turn == cfg_.node_id) {
                    // Наша очередь: отправляем все чанки текущего цикла всем узлам в мультикаст-группу
                    send_chunks(c, pkt_buf);
                } else {
                    // Чужая очередь: ждём все чанки текущего цикла от узла `turn`
                    while (recv_chunks_[slot][turn] < total_chunks_) {
                        ssize_t n = recvfrom(sock_, pkt_buf, sizeof(pkt_buf), MSG_DONTWAIT, nullptr, nullptr);
                        if (n >= static_cast<ssize_t>(sizeof(PacketHeader))) {
                            store_packet(pkt_buf, n, c);
                        } else {
                            const auto now = std::chrono::steady_clock::now();
                            if (timed_mode && now >= run_end) {
                                duration_reached = true;
                                break;
                            }
                            auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(now - t0).count();
                            if (elapsed > cfg_.timeout_us) {
                                timed_out = true;
                                ++timeouts_out;
                                break;
                            }
                        }
                    }

                    if (duration_reached || timed_out) {
                        break;
                    }
                }
            }

            // В режиме по времени не записываем незавершённый последний цикл,
            // чтобы не вносить ложный таймаут при небольшом расхождении остановки узлов
            if (duration_reached) {
                clear_slot(slot);
                break;
            }

            // Вычисления над данными всех узлов (после получения данных от последнего узла в очереди)
            if (!timed_out) {
                compute(slot, c);
            }

            // Фиксируем время завершения вычислений после приёма данных от последнего узла
            const auto t1 = std::chrono::steady_clock::now();
            double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
            latencies_us.push_back(us);

            clear_slot(slot);
        }
        return latencies_us;
    }

    uint64_t checksum() const { return checksum_; }

private:
    Config cfg_;
    bool crash_enabled_ = false;
    int sock_ = -1;
    sockaddr_in mcast_addr_{};
    size_t total_chunks_ = 0;
    uint64_t checksum_ = 0;

    std::vector<uint8_t> send_buf_;
    std::vector<uint8_t> result_buf_;
    std::vector<uint8_t> recv_buf_;

    uint16_t recv_chunks_[2][MAX_NODES]{};
    uint8_t  seen_[2][MAX_NODES][MAX_CHUNKS]{};

    uint8_t* slot_ptr(int slot, uint16_t peer) {
        return recv_buf_.data() + (slot * MAX_NODES + peer) * MAX_PAYLOAD;
    }

    void clear_slot(int slot) {
        std::memset(recv_chunks_[slot], 0, sizeof(recv_chunks_[slot]));
        std::memset(seen_[slot], 0, sizeof(seen_[slot]));
    }

    // Отправка всех чанков текущего цикла `c` в multicast-группу
    void send_chunks(uint32_t c, uint8_t* pkt_buf) {
        for (uint16_t idx = 0; idx < total_chunks_; ++idx) {
            size_t offset = idx * CHUNK_SIZE;
            uint16_t len = static_cast<uint16_t>(std::min(CHUNK_SIZE, cfg_.data_size - offset));

            PacketHeader hdr{c, cfg_.node_id, idx, static_cast<uint16_t>(total_chunks_), len};
            std::memcpy(pkt_buf, &hdr, sizeof(hdr));
            std::memcpy(pkt_buf + sizeof(hdr), send_buf_.data() + offset, len);

            sendto(sock_, pkt_buf, sizeof(hdr) + len, 0,
                   reinterpret_cast<sockaddr*>(&mcast_addr_), sizeof(mcast_addr_));
        }
    }

    // Разбор и сохранение входящего пакета для текущего (c) или следующего (c + 1) цикла
    void store_packet(const uint8_t* pkt_buf, ssize_t n, uint32_t c) {
        const auto* hdr = reinterpret_cast<const PacketHeader*>(pkt_buf);
        if (hdr->sender_id == cfg_.node_id || hdr->sender_id >= cfg_.num_nodes) {
            return;
        }
        if (hdr->cycle_id != c && hdr->cycle_id != c + 1) {
            return;
        }
        if (hdr->chunk_idx >= total_chunks_ || hdr->chunk_len > CHUNK_SIZE) {
            return;
        }
        if (n < static_cast<ssize_t>(sizeof(PacketHeader) + hdr->chunk_len)) {
            return;
        }

        const int s = hdr->cycle_id & 1;
        if (!seen_[s][hdr->sender_id][hdr->chunk_idx]) {
            seen_[s][hdr->sender_id][hdr->chunk_idx] = 1;
            uint8_t* dst = slot_ptr(s, hdr->sender_id) + hdr->chunk_idx * CHUNK_SIZE;
            std::memcpy(dst, pkt_buf + sizeof(PacketHeader), hdr->chunk_len);
            ++recv_chunks_[s][hdr->sender_id];
        }
    }

    // Сохраняет пакеты циклов 0 и 1, пришедшие пока узел ещё завершал стартовый барьер
    void stash_early_packet(const uint8_t* pkt_buf, ssize_t n) {
        if (n < static_cast<ssize_t>(sizeof(PacketHeader))) return;
        const auto* hdr = reinterpret_cast<const PacketHeader*>(pkt_buf);
        if (hdr->cycle_id > 1) return;
        store_packet(pkt_buf, n, 0);
    }

    // Поэлементное сложение и XOR по всем буферам строго в порядке очереди 0 -> 1 -> ... -> N-1
    // (итоговый result_buf_ и checksum_ гарантированно совпадают на всех узлах кластера)
    void compute(int slot, uint32_t cycle_id) {
        const uint8_t* first = (cfg_.node_id == 0) ? send_buf_.data() : slot_ptr(slot, 0);
        std::memcpy(result_buf_.data(), first, cfg_.data_size);

        for (uint16_t p = 1; p < cfg_.num_nodes; ++p) {
            const uint8_t* src = (p == cfg_.node_id) ? send_buf_.data() : slot_ptr(slot, p);
            for (size_t i = 0; i < cfg_.data_size; ++i) {
                result_buf_[i] = static_cast<uint8_t>((result_buf_[i] + src[i]) ^ 0x5A);
            }
        }

        // Накопление контрольной суммы, чтобы компилятор не вырезал вычисления
        uint64_t acc = 0;
        for (size_t i = 0; i < cfg_.data_size; ++i) acc += result_buf_[i];
        checksum_ ^= (acc + static_cast<uint64_t>(cycle_id) + 1ULL);
    }

    void setup_socket() {
        sock_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (sock_ < 0) throw std::runtime_error("socket() failed");

        int yes = 1;
        setsockopt(sock_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        setsockopt(sock_, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));

        // Увеличенные буферы ядра для пакетов до 100 КБ x 10 узлов
        int buf_sz = 4 * 1024 * 1024;
        setsockopt(sock_, SOL_SOCKET, SO_RCVBUF, &buf_sz, sizeof(buf_sz));
        setsockopt(sock_, SOL_SOCKET, SO_SNDBUF, &buf_sz, sizeof(buf_sz));

#ifdef SO_BUSY_POLL
        int busy_poll_us = 50;
        setsockopt(sock_, SOL_SOCKET, SO_BUSY_POLL, &busy_poll_us, sizeof(busy_poll_us));
#endif

        uint8_t loop = cfg_.loopback ? 1 : 0;
        setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

        uint8_t ttl = 1;
        setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));

        in_addr iface{};
        iface.s_addr = cfg_.iface_ip.empty() ? htonl(INADDR_ANY) : inet_addr(cfg_.iface_ip.c_str());
        setsockopt(sock_, IPPROTO_IP, IP_MULTICAST_IF, &iface, sizeof(iface));

        sockaddr_in local_addr{};
        local_addr.sin_family = AF_INET;
        local_addr.sin_port = htons(cfg_.port);
        local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(sock_, reinterpret_cast<sockaddr*>(&local_addr), sizeof(local_addr)) < 0)
            throw std::runtime_error("bind() failed");

        ip_mreq mreq{};
        mreq.imr_multiaddr.s_addr = inet_addr(cfg_.mcast_ip.c_str());
        mreq.imr_interface = iface;
        if (setsockopt(sock_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0)
            throw std::runtime_error("IP_ADD_MEMBERSHIP failed");

        mcast_addr_.sin_family = AF_INET;
        mcast_addr_.sin_port = htons(cfg_.port);
        mcast_addr_.sin_addr.s_addr = inet_addr(cfg_.mcast_ip.c_str());
    }
};
