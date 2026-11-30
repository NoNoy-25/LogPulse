#ifndef LOGPULSE_HPP
#define LOGPULSE_HPP

#include <cstdint>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <semaphore.h>
#include <sys/types.h>

constexpr int MAX_WORKERS  = 8;
constexpr int TOP_K        = 10;
constexpr int MAX_IP_LEN   = 46;
constexpr int MAX_URL_LEN  = 256;
constexpr int MAX_PATH_LEN = 256;

constexpr const char* SHM_NAME = "/logpulse_shm_v1";

struct IpStat {
    char ip[MAX_IP_LEN];
    uint64_t count;
};

struct UrlStat {
    char url[MAX_URL_LEN];
    uint64_t count;
    double avg_time;
};

struct WorkerMetrics {
    pid_t pid;
    bool active;
    bool finished;
    bool crashed;
    char filepath[MAX_PATH_LEN];

    uint64_t total_requests;
    uint64_t malformed_lines;
    uint64_t bytes_transferred;

    uint64_t status_2xx;
    uint64_t status_3xx;
    uint64_t status_4xx;
    uint64_t status_5xx;

    double elapsed_seconds;
    uint64_t minor_faults;
    uint64_t major_faults;
    uint64_t rss_kb;

    IpStat top_ips[TOP_K];
    UrlStat top_urls_freq[TOP_K];
    UrlStat top_urls_slow[TOP_K];
};

struct SharedMemoryBlock {
    sem_t sem;
    int num_workers;
    WorkerMetrics workers[MAX_WORKERS];
};

enum class PipeEventType : int {
    STARTED = 1,
    FINISHED = 2,
    ERROR = 3
};

struct PipeMessage {
    int worker_index;
    pid_t pid;
    PipeEventType type;
    char info[128];
};

struct ParsedEntry {
    bool valid = false;
    std::string_view ip;
    std::string_view method;
    std::string_view url;
    int status = 0;
    uint64_t bytes = 0;
    bool has_response_time = false;
    double response_time = 0.0;
};

struct UrlAccumulator {
    uint64_t count = 0;
    uint64_t timed_count = 0;
    double total_time = 0.0;
};

struct LocalAggregator {
    uint64_t total_requests = 0;
    uint64_t malformed_lines = 0;
    uint64_t bytes_transferred = 0;
    uint64_t status_2xx = 0;
    uint64_t status_3xx = 0;
    uint64_t status_4xx = 0;
    uint64_t status_5xx = 0;

    std::unordered_map<std::string, uint64_t> ip_counts;
    std::unordered_map<std::string, UrlAccumulator> url_stats;

    void add_entry(const ParsedEntry& entry);
    void merge_from(const LocalAggregator& other);
    void export_to_metrics(WorkerMetrics& out) const;
};

ParsedEntry parse_log_line(std::string_view line);
bool export_metrics_csv(const SharedMemoryBlock* shm, const std::string& filename);

SharedMemoryBlock* create_shared_memory(int num_workers, int& shm_fd);
SharedMemoryBlock* open_shared_memory(int& shm_fd);
void destroy_shared_memory(SharedMemoryBlock* shm, int shm_fd, bool is_owner);

int run_worker(int worker_idx, const char* filepath, bool live_mode, bool use_read_syscall, int num_parsers, int pipe_write_fd);

#endif // LOGPULSE_HPP
