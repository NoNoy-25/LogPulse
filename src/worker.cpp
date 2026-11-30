#include "logpulse.hpp"
#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <csignal>

#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <sys/resource.h>
#include <poll.h>

static std::atomic<bool> worker_running{true};

static void worker_sig_handler(int) {
    worker_running.store(false, std::memory_order_relaxed);
}

class BoundedBuffer {
public:
    explicit BoundedBuffer(size_t cap) : buffer_(cap), capacity_(cap) {}

    void push(std::string&& item) {
        std::unique_lock<std::mutex> lock(mtx_);
        not_full_.wait(lock, [this]() { return count_ < capacity_; });
        buffer_[tail_] = std::move(item);
        tail_ = (tail_ + 1) % capacity_;
        ++count_;
        not_empty_.notify_one();
    }

    bool pop(std::string& out) {
        std::unique_lock<std::mutex> lock(mtx_);
        not_empty_.wait(lock, [this]() { return count_ > 0; });
        out = std::move(buffer_[head_]);
        head_ = (head_ + 1) % capacity_;
        --count_;
        not_full_.notify_one();
        return out != POISON_PILL;
    }

    static constexpr const char* POISON_PILL = "__LOGPULSE_POISON_PILL__";

private:
    std::vector<std::string> buffer_;
    size_t capacity_;
    size_t head_ = 0;
    size_t tail_ = 0;
    size_t count_ = 0;
    std::mutex mtx_;
    std::condition_variable not_full_;
    std::condition_variable not_empty_;
};

static uint64_t read_vm_rss_kb() {
    std::ifstream status("/proc/self/status");
    std::string line;
    while (std::getline(status, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            uint64_t kb = 0;
            std::sscanf(line.c_str() + 6, "%lu", &kb);
            return kb;
        }
    }
    return 0;
}

static void send_pipe_msg(int pipe_fd, int idx, PipeEventType type, const char* msg) {
    if (pipe_fd < 0) return;
    PipeMessage pm{};
    pm.worker_index = idx;
    pm.pid = getpid();
    pm.type = type;
    std::strncpy(pm.info, msg, sizeof(pm.info) - 1);
    ssize_t ignored = write(pipe_fd, &pm, sizeof(pm));
    (void)ignored;
}

static bool produce_batch_mmap(const char* filepath, BoundedBuffer& buf) {
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) return false;

    struct stat st{};
    if (fstat(fd, &st) < 0) {
        close(fd);
        return false;
    }

    size_t file_size = static_cast<size_t>(st.st_size);
    if (file_size == 0) {
        close(fd);
        return true;
    }

    void* addr = mmap(nullptr, file_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (addr == MAP_FAILED) {
        close(fd);
        return false;
    }

    madvise(addr, file_size, MADV_SEQUENTIAL);

    const char* data = static_cast<const char*>(addr);
    size_t start = 0;
    for (size_t i = 0; i < file_size && worker_running.load(std::memory_order_relaxed); ++i) {
        if (data[i] == '\n') {
            if (i > start) {
                buf.push(std::string(data + start, i - start));
            }
            start = i + 1;
        }
    }
    if (start < file_size && worker_running.load(std::memory_order_relaxed)) {
        buf.push(std::string(data + start, file_size - start));
    }

    munmap(addr, file_size);
    close(fd);
    return true;
}

// Alternativa con read() para comparativa experimental en el informe
static bool produce_batch_read(const char* filepath, BoundedBuffer& buf) {
    int fd = open(filepath, O_RDONLY);
    if (fd < 0) return false;

    constexpr size_t CHUNK_SIZE = 65536;
    std::vector<char> chunk(CHUNK_SIZE);
    std::string partial;

    while (worker_running.load(std::memory_order_relaxed)) {
        ssize_t n = read(fd, chunk.data(), chunk.size());
        if (n < 0) {
            close(fd);
            return false;
        }
        if (n == 0) break;

        size_t start = 0;
        for (ssize_t i = 0; i < n; ++i) {
            if (chunk[i] == '\n') {
                if (!partial.empty()) {
                    partial.append(chunk.data() + start, i - start);
                    buf.push(std::move(partial));
                    partial.clear();
                } else if (i > static_cast<ssize_t>(start)) {
                    buf.push(std::string(chunk.data() + start, i - start));
                }
                start = i + 1;
            }
        }
        if (start < static_cast<size_t>(n)) {
            partial.append(chunk.data() + start, n - start);
        }
    }

    if (!partial.empty() && worker_running.load(std::memory_order_relaxed)) {
        buf.push(std::move(partial));
    }

    close(fd);
    return true;
}

static bool produce_live_inotify(const char* filepath, BoundedBuffer& buf) {
    int inotify_fd = inotify_init1(IN_NONBLOCK);
    if (inotify_fd < 0) return false;

    int fd = open(filepath, O_RDONLY);
    if (fd < 0) {
        close(inotify_fd);
        return false;
    }

    struct stat st{};
    fstat(fd, &st);
    ino_t current_inode = st.st_ino;
    off_t offset = lseek(fd, 0, SEEK_END);

    int wd = inotify_add_watch(inotify_fd, filepath, IN_MODIFY | IN_MOVE_SELF | IN_DELETE_SELF);
    std::string pending_partial;
    char read_buf[16384];
    char event_buf[4096];

    auto drain_new_bytes = [&]() {
        while (worker_running.load(std::memory_order_relaxed)) {
            ssize_t n = pread(fd, read_buf, sizeof(read_buf), offset);
            if (n <= 0) break;
            offset += n;

            size_t line_start = 0;
            for (ssize_t i = 0; i < n; ++i) {
                if (read_buf[i] == '\n') {
                    if (!pending_partial.empty()) {
                        pending_partial.append(read_buf + line_start, i - line_start);
                        buf.push(std::move(pending_partial));
                        pending_partial.clear();
                    } else if (i > static_cast<ssize_t>(line_start)) {
                        buf.push(std::string(read_buf + line_start, i - line_start));
                    }
                    line_start = i + 1;
                }
            }
            if (line_start < static_cast<size_t>(n)) {
                pending_partial.append(read_buf + line_start, n - line_start);
            }
        }
    };

    struct pollfd pfd{};
    pfd.fd = inotify_fd;
    pfd.events = POLLIN;

    while (worker_running.load(std::memory_order_relaxed)) {
        int ret = poll(&pfd, 1, 250);
        if (ret > 0 && (pfd.revents & POLLIN)) {
            ssize_t len = read(inotify_fd, event_buf, sizeof(event_buf));
            (void)len;
            drain_new_bytes();
        }

        struct stat path_st{};
        if (stat(filepath, &path_st) == 0) {
            if (path_st.st_ino != current_inode || path_st.st_size < offset) {
                drain_new_bytes();
                if (!pending_partial.empty()) {
                    buf.push(std::move(pending_partial));
                    pending_partial.clear();
                }

                int new_fd = open(filepath, O_RDONLY);
                if (new_fd >= 0) {
                    close(fd);
                    fd = new_fd;
                    current_inode = path_st.st_ino;
                    offset = 0;
                    if (wd >= 0) inotify_rm_watch(inotify_fd, wd);
                    wd = inotify_add_watch(inotify_fd, filepath, IN_MODIFY | IN_MOVE_SELF | IN_DELETE_SELF);
                    drain_new_bytes();
                }
            }
        }
    }

    if (wd >= 0) inotify_rm_watch(inotify_fd, wd);
    close(inotify_fd);
    close(fd);
    return true;
}

int run_worker(int worker_idx, const char* filepath, bool live_mode, bool use_read_syscall, int num_parsers, int pipe_write_fd) {
    struct sigaction sa{};
    sa.sa_handler = worker_sig_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    int shm_fd = -1;
    SharedMemoryBlock* shm = open_shared_memory(shm_fd);
    if (!shm) {
        send_pipe_msg(pipe_write_fd, worker_idx, PipeEventType::ERROR, "Fallo al abrir SHM");
        return 1;
    }

    sem_wait(&shm->sem);
    shm->workers[worker_idx].pid = getpid();
    shm->workers[worker_idx].active = true;
    shm->workers[worker_idx].finished = false;
    shm->workers[worker_idx].crashed = false;
    std::strncpy(shm->workers[worker_idx].filepath, filepath, MAX_PATH_LEN - 1);
    sem_post(&shm->sem);

    send_pipe_msg(pipe_write_fd, worker_idx, PipeEventType::STARTED, filepath);

    struct rusage ru_start{};
    getrusage(RUSAGE_SELF, &ru_start);
    auto t_start = std::chrono::steady_clock::now();

    BoundedBuffer buffer(2048);
    std::vector<LocalAggregator> thread_aggs(num_parsers);
    std::vector<std::mutex> agg_mutexes(num_parsers);
    std::mutex pub_mtx;
    std::condition_variable pub_cv;
    bool publishers_done = false;

    std::vector<std::thread> parsers;
    parsers.reserve(num_parsers);
    for (int t = 0; t < num_parsers; ++t) {
        parsers.emplace_back([&, t]() {
            std::string line;
            while (buffer.pop(line)) {
                ParsedEntry entry = parse_log_line(line);
                std::lock_guard<std::mutex> lk(agg_mutexes[t]);
                thread_aggs[t].add_entry(entry);
            }
        });
    }

    auto publish_snapshot = [&](bool is_final) {
        LocalAggregator total;
        for (int t = 0; t < num_parsers; ++t) {
            std::lock_guard<std::mutex> lk(agg_mutexes[t]);
            total.merge_from(thread_aggs[t]);
        }

        struct rusage ru_now{};
        getrusage(RUSAGE_SELF, &ru_now);
        auto t_now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(t_now - t_start).count();

        sem_wait(&shm->sem);
        total.export_to_metrics(shm->workers[worker_idx]);
        shm->workers[worker_idx].elapsed_seconds = elapsed;
        shm->workers[worker_idx].minor_faults = static_cast<uint64_t>(ru_now.ru_minflt - ru_start.ru_minflt);
        shm->workers[worker_idx].major_faults = static_cast<uint64_t>(ru_now.ru_majflt - ru_start.ru_majflt);
        shm->workers[worker_idx].rss_kb = read_vm_rss_kb();
        if (is_final) {
            shm->workers[worker_idx].active = false;
            shm->workers[worker_idx].finished = true;
        }
        sem_post(&shm->sem);
    };

    std::thread publisher([&]() {
        std::unique_lock<std::mutex> lk(pub_mtx);
        while (!publishers_done && worker_running.load(std::memory_order_relaxed)) {
            pub_cv.wait_for(lk, std::chrono::milliseconds(300), [&]() { return publishers_done; });
            if (!publishers_done) {
                lk.unlock();
                publish_snapshot(false);
                lk.lock();
            }
        }
    });

    bool ok = false;
    if (live_mode) {
        ok = produce_live_inotify(filepath, buffer);
    } else if (use_read_syscall) {
        ok = produce_batch_read(filepath, buffer);
    } else {
        ok = produce_batch_mmap(filepath, buffer);
    }

    for (int t = 0; t < num_parsers; ++t) {
        buffer.push(std::string(BoundedBuffer::POISON_PILL));
    }

    for (auto& th : parsers) {
        if (th.joinable()) th.join();
    }

    {
        std::lock_guard<std::mutex> lk(pub_mtx);
        publishers_done = true;
    }
    pub_cv.notify_all();
    if (publisher.joinable()) publisher.join();

    publish_snapshot(true);

    if (ok) {
        send_pipe_msg(pipe_write_fd, worker_idx, PipeEventType::FINISHED, "Procesamiento completado");
    } else {
        send_pipe_msg(pipe_write_fd, worker_idx, PipeEventType::ERROR, "Error leyendo archivo");
    }

    close(pipe_write_fd);
    destroy_shared_memory(shm, shm_fd, false);
    return ok ? 0 : 1;
}
