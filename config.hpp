#pragma once

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

struct Config {
    uint16_t node_id      = 0;
    uint16_t num_nodes    = 2;
    size_t data_size      = 2048;
    uint32_t cycles       = 1000;
    double duration_sec   = 0.0; // > 0: запуск по времени (в секундах) вместо фиксированного числа циклов
    std::string mcast_ip  = "239.255.0.1";
    std::string iface_ip  = ""; // Пусто = INADDR_ANY
    uint16_t port         = 5000;
    uint32_t timeout_us   = 50000;
    bool loopback         = false;
    std::string out_file  = "latencies.csv";

    // Параметры реального времени (PREEMPT_RT и CPU affinity)
    int cpu               = -1;    // -1 = без привязки, >= 0 = номер ядра CPU
    int rt_priority       = 0;     // 0 = обычный планировщик, 1..99 = SCHED_FIFO
    bool mlock_mem        = false; // true = mlockall(MCL_CURRENT | MCL_FUTURE)
    bool disable_cstates  = false; // true = удерживать /dev/cpu_dma_latency = 0

    // Параметры тестового краша
    // Режимы: "none" (отключено), "segfault", "abort", "divzero", "sigkill", "exception"
    std::string crash_mode = "none";
    // -1 = краш сразу при запуске (если crash_mode != "none"), >= 0 = краш на указанном цикле
    int64_t crash_cycle    = -1;
};

namespace config_detail {

inline std::string trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

inline std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline std::string strip_quotes(const std::string& s) {
    if (s.size() >= 2 &&
        ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        return s.substr(1, s.size() - 2);
    }
    return s;
}

inline bool parse_bool(const std::string& raw, const std::string& key) {
    std::string v = to_lower(raw);
    if (v == "1" || v == "true" || v == "yes" || v == "on")  return true;
    if (v == "0" || v == "false" || v == "no" || v == "off") return false;
    throw std::invalid_argument("Invalid boolean value '" + raw + "' for key '" + key + "'");
}

} // namespace config_detail

inline bool is_crash_enabled(const Config& cfg) {
    std::string m = config_detail::to_lower(cfg.crash_mode);
    return !m.empty() && m != "none" && m != "off" && m != "false";
}

inline void load_config_file(const std::string& path, Config& cfg) {
    std::ifstream in(path);
    if (!in.is_open()) {
        throw std::runtime_error("Cannot open config file: " + path);
    }

    std::string line;
    size_t line_num = 0;
    while (std::getline(in, line)) {
        ++line_num;

        // Удаляем комментарии (# или ;) вне кавычек
        bool in_quotes = false;
        char quote_char = '\0';
        for (size_t i = 0; i < line.size(); ++i) {
            char ch = line[i];
            if ((ch == '"' || ch == '\'') && (i == 0 || line[i - 1] != '\\')) {
                if (!in_quotes) {
                    in_quotes = true;
                    quote_char = ch;
                } else if (ch == quote_char) {
                    in_quotes = false;
                }
            } else if (!in_quotes && (ch == '#' || ch == ';')) {
                line.erase(i);
                break;
            }
        }

        line = config_detail::trim(line);
        if (line.empty()) continue;

        auto eq = line.find('=');
        if (eq == std::string::npos) {
            throw std::invalid_argument("Config syntax error at " + path + ":" +
                                        std::to_string(line_num) + " (expected key = value)");
        }

        std::string key = config_detail::to_lower(config_detail::trim(line.substr(0, eq)));
        std::string val = config_detail::strip_quotes(config_detail::trim(line.substr(eq + 1)));

        try {
            if      (key == "node_id" || key == "id")                 cfg.node_id         = static_cast<uint16_t>(std::stoul(val));
            else if (key == "num_nodes" || key == "nodes")            cfg.num_nodes       = static_cast<uint16_t>(std::stoul(val));
            else if (key == "data_size" || key == "size")             cfg.data_size       = std::stoull(val);
            else if (key == "cycles")                                 cfg.cycles          = static_cast<uint32_t>(std::stoul(val));
            else if (key == "duration_sec" || key == "duration" ||
                     key == "time_sec" || key == "run_time")          cfg.duration_sec    = std::stod(val);
            else if (key == "mcast_ip" || key == "mcast")             cfg.mcast_ip        = val;
            else if (key == "iface_ip" || key == "iface")             cfg.iface_ip        = val;
            else if (key == "port")                                   cfg.port            = static_cast<uint16_t>(std::stoul(val));
            else if (key == "timeout_us" || key == "timeout")         cfg.timeout_us      = static_cast<uint32_t>(std::stoul(val));
            else if (key == "loopback")                               cfg.loopback        = config_detail::parse_bool(val, key);
            else if (key == "out_file" || key == "out")               cfg.out_file        = val;
            else if (key == "cpu" || key == "cpu_id" || key == "core") cfg.cpu            = std::stoi(val);
            else if (key == "rt_priority" || key == "rt_prio")        cfg.rt_priority     = std::stoi(val);
            else if (key == "mlock_mem" || key == "mlock")            cfg.mlock_mem       = config_detail::parse_bool(val, key);
            else if (key == "disable_cstates" || key == "no_cstates") cfg.disable_cstates = config_detail::parse_bool(val, key);
            else if (key == "crash_mode" || key == "crash")           cfg.crash_mode      = config_detail::to_lower(val);
            else if (key == "crash_cycle" || key == "crash_at_cycle") cfg.crash_cycle     = std::stoll(val);
            else {
                throw std::invalid_argument("Unknown config key '" + key + "'");
            }
        } catch (const std::exception& e) {
            throw std::invalid_argument("Config error at " + path + ":" +
                                        std::to_string(line_num) + ": " + e.what());
        }
    }
}

inline void print_usage(const char* prog) {
    std::cout
        << "Usage: " << prog << " [options]\n"
        << "\nOptions (CLI flags override values from --config):\n"
        << "  -c, --config <file>     Load parameters from config file (key = value)\n"
        << "      --id <uint16>       Node ID (0..num_nodes-1, default: 0)\n"
        << "      --nodes <uint16>    Total number of nodes (2..10, default: 2)\n"
        << "      --size <bytes>      Payload size in bytes (1..102400, default: 2048)\n"
        << "      --cycles <uint32>   Number of compute cycles (default: 1000)\n"
        << "      --duration <sec>    Run for N seconds instead of fixed cycles (0 = use --cycles)\n"
        << "      --mcast <ip>        Multicast group IP (default: 239.255.0.1)\n"
        << "      --iface <ip>        Local interface IP (default: INADDR_ANY)\n"
        << "      --port <uint16>     UDP port (default: 5000)\n"
        << "      --timeout <us>      Cycle receive timeout in microseconds (default: 50000)\n"
        << "      --out <file>        Output CSV path (default: latencies.csv)\n"
        << "      --loopback          Enable multicast loopback\n"
        << "      --no-loopback       Disable multicast loopback\n"
        << "      --cpu <int>         Pin process to a single CPU core (-1 = disabled)\n"
        << "      --rt-prio <0..99>   Enable SCHED_FIFO real-time priority (PREEMPT_RT, 0 = off)\n"
        << "      --mlock             Lock memory in RAM via mlockall()\n"
        << "      --no-mlock          Disable explicit mlockall()\n"
        << "      --no-cstates        Hold /dev/cpu_dma_latency=0 to prevent CPU sleep states\n"
        << "      --crash <mode>      Trigger intentional crash for testing:\n"
        << "                          none | segfault | abort | divzero | sigkill | exception\n"
        << "      --crash-cycle <N>   Cycle to crash on (-1 = immediately on start, default: -1)\n"
        << "  -h, --help              Show this help message\n";
}

// Возвращает false, если был передан --help (нужно завершить программу с кодом 0)
inline bool parse_cli_and_config(int argc, char** argv, Config& cfg) {
    std::string config_path;

    // Проход 1: ищем --help и --config, чтобы файл конфигурации загрузился до CLI-переопределений
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-h" || arg == "--help") {
            print_usage(argv[0]);
            return false;
        }
        if (arg == "-c" || arg == "--config") {
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + arg);
            config_path = argv[++i];
        }
    }

    if (!config_path.empty()) {
        load_config_file(config_path, cfg);
    }

    bool cli_cycles_set = false;
    bool cli_duration_set = false;

    // Проход 2: применяем CLI-флаги поверх конфигурации
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("Missing value for " + arg);
            return argv[++i];
        };

        if      (arg == "-c" || arg == "--config") { (void)next(); }
        else if (arg == "--id")          cfg.node_id         = static_cast<uint16_t>(std::stoul(next()));
        else if (arg == "--nodes")       cfg.num_nodes       = static_cast<uint16_t>(std::stoul(next()));
        else if (arg == "--size")        cfg.data_size       = std::stoull(next());
        else if (arg == "--cycles")    { cfg.cycles          = static_cast<uint32_t>(std::stoul(next())); cli_cycles_set = true; }
        else if (arg == "--duration")  { cfg.duration_sec    = std::stod(next()); cli_duration_set = true; }
        else if (arg == "--mcast")       cfg.mcast_ip        = next();
        else if (arg == "--iface")       cfg.iface_ip        = next();
        else if (arg == "--port")        cfg.port            = static_cast<uint16_t>(std::stoul(next()));
        else if (arg == "--timeout")     cfg.timeout_us      = static_cast<uint32_t>(std::stoul(next()));
        else if (arg == "--out")         cfg.out_file        = next();
        else if (arg == "--loopback")    cfg.loopback        = true;
        else if (arg == "--no-loopback") cfg.loopback        = false;
        else if (arg == "--cpu")         cfg.cpu             = std::stoi(next());
        else if (arg == "--rt-prio")     cfg.rt_priority     = std::stoi(next());
        else if (arg == "--mlock")       cfg.mlock_mem       = true;
        else if (arg == "--no-mlock")    cfg.mlock_mem       = false;
        else if (arg == "--no-cstates")  cfg.disable_cstates = true;
        else if (arg == "--crash")       cfg.crash_mode      = config_detail::to_lower(next());
        else if (arg == "--crash-cycle") cfg.crash_cycle     = std::stoll(next());
        else {
            throw std::invalid_argument("Unknown argument: " + arg);
        }
    }

    // Если в CLI явно задан --cycles без --duration, переключаемся в режим по циклам
    if (cli_cycles_set && !cli_duration_set) {
        cfg.duration_sec = 0.0;
    }

    if (cfg.duration_sec < 0.0) {
        throw std::invalid_argument("duration_sec must be >= 0");
    }
    if (cfg.rt_priority < 0 || cfg.rt_priority > 99) {
        throw std::invalid_argument("rt_priority must be in [0, 99]");
    }

    return true;
}
