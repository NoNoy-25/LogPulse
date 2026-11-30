#include "logpulse.hpp"
#include <iostream>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>
#include <algorithm>
#include <unordered_map>
#include <cstring>
#include <cstdio>
#include <csignal>

#include <unistd.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <ncurses.h>

static std::atomic<bool> global_running{true};

static void handle_termination_signal(int) {
    global_running.store(false, std::memory_order_relaxed);
}

static void handle_sigchld(int) {
    // Manejador vacío para interrumpir esperas si es necesario; waitpid se hace en hilo de estado
}

static void print_usage(const char* prog) {
    std::cerr << "Uso: " << prog << " [-m lote|vivo] [-t N] [--read] archivo1 [archivo2 ...]\n"
              << "  -m lote|vivo : Modo de lectura (por defecto: lote)\n"
              << "  -t N         : Hilos parseadores por archivo (1 a 16, por defecto: 4)\n"
              << "  --read       : Usa read() en lugar de mmap() en modo lote (comparativa)\n";
}

struct AggregatedView {
    uint64_t total_requests = 0;
    uint64_t malformed_lines = 0;
    uint64_t bytes_transferred = 0;
    uint64_t status_2xx = 0;
    uint64_t status_3xx = 0;
    uint64_t status_4xx = 0;
    uint64_t status_5xx = 0;
    double max_elapsed = 0.0;
    uint64_t total_minflt = 0;
    uint64_t total_majflt = 0;
    uint64_t total_rss_kb = 0;

    std::vector<std::pair<std::string, uint64_t>> top_ips;
    std::vector<UrlStat> top_urls_freq;
    std::vector<UrlStat> top_urls_slow;
    std::vector<WorkerMetrics> workers_snapshot;
};

static AggregatedView build_view(SharedMemoryBlock* shm) {
    AggregatedView view;
    std::unordered_map<std::string, uint64_t> ip_map;
    std::unordered_map<std::string, std::pair<uint64_t, double>> url_freq_map;
    std::unordered_map<std::string, std::pair<uint64_t, double>> url_slow_map;

    sem_wait(&shm->sem);
    int n = shm->num_workers;
    view.workers_snapshot.reserve(n);

    for (int i = 0; i < n; ++i) {
        const auto& w = shm->workers[i];
        view.workers_snapshot.push_back(w);
        view.total_requests += w.total_requests;
        view.malformed_lines += w.malformed_lines;
        view.bytes_transferred += w.bytes_transferred;
        view.status_2xx += w.status_2xx;
        view.status_3xx += w.status_3xx;
        view.status_4xx += w.status_4xx;
        view.status_5xx += w.status_5xx;
        if (w.elapsed_seconds > view.max_elapsed) view.max_elapsed = w.elapsed_seconds;
        view.total_minflt += w.minor_faults;
        view.total_majflt += w.major_faults;
        view.total_rss_kb += w.rss_kb;

        for (int k = 0; k < TOP_K; ++k) {
            if (w.top_ips[k].ip[0] != '\0') {
                ip_map[w.top_ips[k].ip] += w.top_ips[k].count;
            }
            if (w.top_urls_freq[k].url[0] != '\0') {
                auto& entry = url_freq_map[w.top_urls_freq[k].url];
                entry.first += w.top_urls_freq[k].count;
                entry.second = std::max(entry.second, w.top_urls_freq[k].avg_time);
            }
            if (w.top_urls_slow[k].url[0] != '\0') {
                auto& entry = url_slow_map[w.top_urls_slow[k].url];
                entry.first += w.top_urls_slow[k].count;
                entry.second = std::max(entry.second, w.top_urls_slow[k].avg_time);
            }
        }
    }
    sem_post(&shm->sem);

    for (const auto& [ip, cnt] : ip_map) view.top_ips.push_back({ip, cnt});
    std::sort(view.top_ips.begin(), view.top_ips.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    if (view.top_ips.size() > TOP_K) view.top_ips.resize(TOP_K);

    for (const auto& [u, p] : url_freq_map) {
        UrlStat st{};
        std::strncpy(st.url, u.c_str(), MAX_URL_LEN - 1);
        st.count = p.first;
        st.avg_time = p.second;
        view.top_urls_freq.push_back(st);
    }
    std::sort(view.top_urls_freq.begin(), view.top_urls_freq.end(),
              [](const auto& a, const auto& b) { return a.count > b.count; });
    if (view.top_urls_freq.size() > TOP_K) view.top_urls_freq.resize(TOP_K);

    for (const auto& [u, p] : url_slow_map) {
        UrlStat st{};
        std::strncpy(st.url, u.c_str(), MAX_URL_LEN - 1);
        st.count = p.first;
        st.avg_time = p.second;
        view.top_urls_slow.push_back(st);
    }
    std::sort(view.top_urls_slow.begin(), view.top_urls_slow.end(),
              [](const auto& a, const auto& b) { return a.avg_time > b.avg_time; });
    if (view.top_urls_slow.size() > TOP_K) view.top_urls_slow.resize(TOP_K);

    return view;
}

int main(int argc, char* argv[]) {
    bool live_mode = false;
    bool use_read_syscall = false;
    bool batch_exit = false;
    int num_parsers = 4;
    std::vector<std::string> files;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-m" && i + 1 < argc) {
            std::string mode = argv[++i];
            if (mode == "vivo") live_mode = true;
            else if (mode == "lote") live_mode = false;
            else {
                print_usage(argv[0]);
                return 1;
            }
        } else if (arg == "-t" && i + 1 < argc) {
            num_parsers = std::stoi(argv[++i]);
            if (num_parsers < 1 || num_parsers > 16) {
                std::cerr << "Error: -t debe estar entre 1 y 16.\n";
                return 1;
            }
        } else if (arg == "--read") {
            use_read_syscall = true;
        } else if (arg == "--batch-exit") {
            batch_exit = true;
        } else if (arg == "--batch-exit") {
            batch_exit = true;
        } else if (arg[0] != '-') {
            files.push_back(arg);
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (files.empty() || static_cast<int>(files.size()) > MAX_WORKERS) {
        print_usage(argv[0]);
        return 1;
    }

    struct sigaction sa{};
    sa.sa_handler = handle_termination_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    struct sigaction sa_chld{};
    sa_chld.sa_handler = handle_sigchld;
    sigemptyset(&sa_chld.sa_mask);
    sa_chld.sa_flags = SA_RESTART;
    sigaction(SIGCHLD, &sa_chld, nullptr);

    int shm_fd = -1;
    SharedMemoryBlock* shm = create_shared_memory(static_cast<int>(files.size()), shm_fd);
    if (!shm) return 1;

    int pipe_fds[2];
    if (pipe(pipe_fds) < 0) {
        std::perror("pipe");
        destroy_shared_memory(shm, shm_fd, true);
        return 1;
    }

    std::vector<pid_t> child_pids(files.size(), -1);
    for (size_t i = 0; i < files.size(); ++i) {
        pid_t pid = fork();
        if (pid < 0) {
            std::perror("fork");
            global_running.store(false, std::memory_order_relaxed);
            break;
        } else if (pid == 0) {
            close(pipe_fds[0]);
            int ret = run_worker(static_cast<int>(i), files[i].c_str(), live_mode, use_read_syscall, num_parsers, pipe_fds[1]);
            _exit(ret);
        } else {
            child_pids[i] = pid;
        }
    }
    close(pipe_fds[1]);

    int flags = fcntl(pipe_fds[0], F_GETFL, 0);
    fcntl(pipe_fds[0], F_SETFL, flags | O_NONBLOCK);

    std::mutex status_mtx;
    std::string last_status_msg = "Sistema iniciado. Esperando datos...";

    std::thread status_thread([&]() {
        PipeMessage msg{};
        while (global_running.load(std::memory_order_relaxed)) {
            ssize_t r = read(pipe_fds[0], &msg, sizeof(msg));
            if (r == sizeof(msg)) {
                std::lock_guard<std::mutex> lk(status_mtx);
                last_status_msg = "Worker #" + std::to_string(msg.worker_index) +
                                  " (PID " + std::to_string(msg.pid) + "): " + msg.info;
            }

            int status = 0;
            pid_t dead_pid;
            while ((dead_pid = waitpid(-1, &status, WNOHANG)) > 0) {
                bool abnormal = WIFSIGNALED(status) || (WIFEXITED(status) && WEXITSTATUS(status) != 0);
                sem_wait(&shm->sem);
                for (int i = 0; i < shm->num_workers; ++i) {
                    if (shm->workers[i].pid == dead_pid) {
                        shm->workers[i].active = false;
                        if (abnormal) {
                            shm->workers[i].crashed = true;
                        } else {
                            shm->workers[i].finished = true;
                        }
                    }
                }
                sem_post(&shm->sem);

                if (abnormal) {
                    std::lock_guard<std::mutex> lk(status_mtx);
                    last_status_msg = "ALERTA: Trabajador PID " + std::to_string(dead_pid) + " murio inesperadamente!";
                }
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });

    if (batch_exit) {
        while (global_running.load(std::memory_order_relaxed)) {
            bool all_done = true;
            sem_wait(&shm->sem);
            for (int i = 0; i < shm->num_workers; ++i) {
                if (!shm->workers[i].finished && !shm->workers[i].crashed) {
                    all_done = false;
                    break;
                }
            }
            sem_post(&shm->sem);
            if (all_done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        AggregatedView final_v = build_view(shm);
        double rps = (final_v.max_elapsed > 0.0) ? (final_v.total_requests / final_v.max_elapsed) : 0.0;
        std::printf("RESULTADO|hilos=%d|metodo=%s|validas=%lu|mal_formadas=%lu|tiempo_s=%.4f|rps=%.2f|minflt=%lu|majflt=%lu|rss_kb=%lu\n",
                    num_parsers, use_read_syscall ? "read" : "mmap",
                    final_v.total_requests, final_v.malformed_lines,
                    final_v.max_elapsed, rps,
                    final_v.total_minflt, final_v.total_majflt, final_v.total_rss_kb);
        global_running.store(false, std::memory_order_relaxed);
        for (pid_t pid : child_pids) if (pid > 0) waitpid(pid, nullptr, 0);
        if (status_thread.joinable()) status_thread.join();
        close(pipe_fds[0]);
        destroy_shared_memory(shm, shm_fd, true);
        return 0;
    }

    if (batch_exit) {
        while (global_running.load(std::memory_order_relaxed)) {
            bool all_done = true;
            sem_wait(&shm->sem);
            for (int i = 0; i < shm->num_workers; ++i) {
                if (!shm->workers[i].finished && !shm->workers[i].crashed) {
                    all_done = false;
                    break;
                }
            }
            sem_post(&shm->sem);
            if (all_done) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        AggregatedView final_v = build_view(shm);
        double rps = (final_v.max_elapsed > 0.0) ? (final_v.total_requests / final_v.max_elapsed) : 0.0;
        std::printf("RESULTADO|hilos=%d|metodo=%s|validas=%lu|mal_formadas=%lu|tiempo_s=%.4f|rps=%.2f|minflt=%lu|majflt=%lu|rss_kb=%lu\n",
                    num_parsers, use_read_syscall ? "read" : "mmap",
                    final_v.total_requests, final_v.malformed_lines,
                    final_v.max_elapsed, rps,
                    final_v.total_minflt, final_v.total_majflt, final_v.total_rss_kb);
        global_running.store(false, std::memory_order_relaxed);
        for (pid_t pid : child_pids) if (pid > 0) waitpid(pid, nullptr, 0);
        if (status_thread.joinable()) status_thread.join();
        close(pipe_fds[0]);
        destroy_shared_memory(shm, shm_fd, true);
        return 0;
    }

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    nodelay(stdscr, TRUE);

    bool paused = false;
    AggregatedView current_view;
    auto last_refresh = std::chrono::steady_clock::now() - std::chrono::seconds(2);

    while (global_running.load(std::memory_order_relaxed)) {
        int ch = getch();
        if (ch == 'q' || ch == 'Q') {
            global_running.store(false, std::memory_order_relaxed);
            break;
        } else if (ch == 'p' || ch == 'P') {
            paused = !paused;
            std::lock_guard<std::mutex> lk(status_mtx);
            last_status_msg = paused ? "PANEL PAUSADO (presione 'p' para reanudar)" : "Panel reanudado";
        } else if (ch == 'e' || ch == 'E') {
            sem_wait(&shm->sem);
            bool exported = export_metrics_csv(shm, "logpulse_report.csv");
            sem_post(&shm->sem);
            std::lock_guard<std::mutex> lk(status_mtx);
            last_status_msg = exported ? "Metricas exportadas a logpulse_report.csv" : "Error al exportar CSV";
        }

        auto now = std::chrono::steady_clock::now();
        if (!paused && (now - last_refresh >= std::chrono::milliseconds(500))) {
            current_view = build_view(shm);
            last_refresh = now;
        }

        erase();
        int max_y, max_x;
        getmaxyx(stdscr, max_y, max_x);

        mvprintw(0, 0, "=== LOGPULSE (Modo: %s | Lectura: %s | Hilos/Worker: %d) ===",
                 live_mode ? "VIVO" : "LOTE",
                 live_mode ? "inotify" : (use_read_syscall ? "read()" : "mmap()"),
                 num_parsers);
        mvprintw(1, 0, "Controles: [p] Pausar/Reanudar  |  [e] Exportar CSV  |  [q] Salir limpio");

        double rps = (current_view.max_elapsed > 0.0)
                     ? (static_cast<double>(current_view.total_requests) / current_view.max_elapsed)
                     : 0.0;

        mvprintw(3, 0, "Validas: %lu | Mal formadas: %lu | Tasa: %.1f req/s | Tiempo: %.3f s",
                 current_view.total_requests, current_view.malformed_lines, rps, current_view.max_elapsed);
        mvprintw(4, 0, "Bytes: %lu | 2xx: %lu | 3xx: %lu | 4xx: %lu | 5xx: %lu",
                 current_view.bytes_transferred, current_view.status_2xx, current_view.status_3xx,
                 current_view.status_4xx, current_view.status_5xx);
        mvprintw(5, 0, "VmRSS: %lu KB | Fallos pagina menores: %lu | Mayores: %lu",
                 current_view.total_rss_kb, current_view.total_minflt, current_view.total_majflt);

        int row = 7;
        mvprintw(row++, 0, "--- Trabajadores (%zu) ---", current_view.workers_snapshot.size());
        for (size_t i = 0; i < current_view.workers_snapshot.size() && row < max_y - 14; ++i) {
            const auto& w = current_view.workers_snapshot[i];
            const char* st_str = w.crashed ? "CAIDO (SIGKILL)" : (w.finished ? "FINALIZADO" : "ACTIVO");
            mvprintw(row++, 1, "[#%zu] PID=%d | %-15s | Reqs: %lu | %s",
                     i, w.pid, st_str, w.total_requests, w.filepath);
        }

        row++;
        if (row < max_y - 3) {
            if (max_x >= 115) {
                mvprintw(row++, 0, "Top 10 IPs                       | Top 10 URLs Mas Solicitadas         | Top 10 URLs Mas Lentas (Avg)");
                for (int k = 0; k < TOP_K && row < max_y - 2; ++k) {
                    if (k < static_cast<int>(current_view.top_ips.size())) {
                        mvprintw(row, 0, "%2d. %-15s (%lu)", k + 1,
                                 current_view.top_ips[k].first.c_str(), current_view.top_ips[k].second);
                    }
                    if (k < static_cast<int>(current_view.top_urls_freq.size())) {
                        mvprintw(row, 35, "%2d. %-22.22s (%lu)", k + 1,
                                 current_view.top_urls_freq[k].url, current_view.top_urls_freq[k].count);
                    }
                    if (k < static_cast<int>(current_view.top_urls_slow.size())) {
                        mvprintw(row, 73, "%2d. %-22.22s (%.3fs)", k + 1,
                                 current_view.top_urls_slow[k].url, current_view.top_urls_slow[k].avg_time);
                    }
                    row++;
                }
            } else {
                mvprintw(row++, 0, "Top 10 IPs                | Top 10 URLs (Sol. / Tiempo Avg)");
                for (int k = 0; k < TOP_K && row < max_y - 2; ++k) {
                    if (k < static_cast<int>(current_view.top_ips.size())) {
                        mvprintw(row, 0, "%2d. %-15s %lu", k + 1,
                                 current_view.top_ips[k].first.c_str(), current_view.top_ips[k].second);
                    }
                    if (k < static_cast<int>(current_view.top_urls_slow.size())) {
                        mvprintw(row, 28, "%2d. %-20.20s %lu (%.2fs)", k + 1,
                                 current_view.top_urls_slow[k].url,
                                 current_view.top_urls_slow[k].count,
                                 current_view.top_urls_slow[k].avg_time);
                    }
                    row++;
                }
            }
        }

        {
            std::lock_guard<std::mutex> lk(status_mtx);
            mvprintw(max_y - 1, 0, "Estado: %s", last_status_msg.c_str());
        }

        refresh();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    endwin();

    for (pid_t pid : child_pids) {
        if (pid > 0) kill(pid, SIGTERM);
    }
    for (pid_t pid : child_pids) {
        if (pid > 0) waitpid(pid, nullptr, 0);
    }

    if (status_thread.joinable()) status_thread.join();

    close(pipe_fds[0]);
    destroy_shared_memory(shm, shm_fd, true);
    std::cout << "LogPulse cerrado limpiamente. Recursos liberados.\n";
    return 0;
}
