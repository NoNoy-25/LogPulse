#include "logpulse.hpp"
#include <algorithm>
#include <vector>
#include <fstream>
#include <cstring>
#include <iomanip>

void LocalAggregator::add_entry(const ParsedEntry& entry) {
    if (!entry.valid) {
        malformed_lines++;
        return;
    }

    total_requests++;
    bytes_transferred += entry.bytes;

    if (entry.status >= 200 && entry.status < 300) status_2xx++;
    else if (entry.status >= 300 && entry.status < 400) status_3xx++;
    else if (entry.status >= 400 && entry.status < 500) status_4xx++;
    else if (entry.status >= 500 && entry.status < 600) status_5xx++;

    ip_counts[std::string(entry.ip)]++;

    auto& ustat = url_stats[std::string(entry.url)];
    ustat.count++;
    if (entry.has_response_time) {
        ustat.timed_count++;
        ustat.total_time += entry.response_time;
    }
}

void LocalAggregator::merge_from(const LocalAggregator& other) {
    total_requests += other.total_requests;
    malformed_lines += other.malformed_lines;
    bytes_transferred += other.bytes_transferred;
    status_2xx += other.status_2xx;
    status_3xx += other.status_3xx;
    status_4xx += other.status_4xx;
    status_5xx += other.status_5xx;

    for (const auto& [ip, cnt] : other.ip_counts) {
        ip_counts[ip] += cnt;
    }
    for (const auto& [url, st] : other.url_stats) {
        auto& dst = url_stats[url];
        dst.count += st.count;
        dst.timed_count += st.timed_count;
        dst.total_time += st.total_time;
    }
}

void LocalAggregator::export_to_metrics(WorkerMetrics& out) const {
    out.total_requests = total_requests;
    out.malformed_lines = malformed_lines;
    out.bytes_transferred = bytes_transferred;
    out.status_2xx = status_2xx;
    out.status_3xx = status_3xx;
    out.status_4xx = status_4xx;
    out.status_5xx = status_5xx;

    // Top 10 IPs
    std::vector<std::pair<std::string, uint64_t>> ips(ip_counts.begin(), ip_counts.end());
    std::partial_sort(
        ips.begin(),
        ips.begin() + std::min<size_t>(TOP_K, ips.size()),
        ips.end(),
        [](const auto& a, const auto& b) { return a.second > b.second; }
    );

    std::memset(out.top_ips, 0, sizeof(out.top_ips));
    for (size_t i = 0; i < std::min<size_t>(TOP_K, ips.size()); ++i) {
        std::strncpy(out.top_ips[i].ip, ips[i].first.c_str(), MAX_IP_LEN - 1);
        out.top_ips[i].count = ips[i].second;
    }

    // Top 10 URLs más solicitadas y más lentas
    struct UrlRow {
        std::string url;
        uint64_t count;
        double avg_time;
        bool has_time;
    };
    std::vector<UrlRow> urls;
    urls.reserve(url_stats.size());
    for (const auto& [u, st] : url_stats) {
        double avg = (st.timed_count > 0) ? (st.total_time / static_cast<double>(st.timed_count)) : 0.0;
        urls.push_back({u, st.count, avg, st.timed_count > 0});
    }

    std::partial_sort(
        urls.begin(),
        urls.begin() + std::min<size_t>(TOP_K, urls.size()),
        urls.end(),
        [](const auto& a, const auto& b) { return a.count > b.count; }
    );
    std::memset(out.top_urls_freq, 0, sizeof(out.top_urls_freq));
    for (size_t i = 0; i < std::min<size_t>(TOP_K, urls.size()); ++i) {
        std::strncpy(out.top_urls_freq[i].url, urls[i].url.c_str(), MAX_URL_LEN - 1);
        out.top_urls_freq[i].count = urls[i].count;
        out.top_urls_freq[i].avg_time = urls[i].avg_time;
    }

    // Ordenar por mayor tiempo promedio
    std::vector<UrlRow> slow_urls;
    for (const auto& r : urls) {
        if (r.has_time) slow_urls.push_back(r);
    }
    std::partial_sort(
        slow_urls.begin(),
        slow_urls.begin() + std::min<size_t>(TOP_K, slow_urls.size()),
        slow_urls.end(),
        [](const auto& a, const auto& b) { return a.avg_time > b.avg_time; }
    );
    std::memset(out.top_urls_slow, 0, sizeof(out.top_urls_slow));
    for (size_t i = 0; i < std::min<size_t>(TOP_K, slow_urls.size()); ++i) {
        std::strncpy(out.top_urls_slow[i].url, slow_urls[i].url.c_str(), MAX_URL_LEN - 1);
        out.top_urls_slow[i].count = slow_urls[i].count;
        out.top_urls_slow[i].avg_time = slow_urls[i].avg_time;
    }
}

bool export_metrics_csv(const SharedMemoryBlock* shm, const std::string& filename) {
    if (!shm) return false;
    std::ofstream csv(filename);
    if (!csv.is_open()) return false;

    csv << "worker_idx,archivo,pid,peticiones_totales,mal_formadas,bytes,2xx,3xx,4xx,5xx,tiempo_s,rss_kb\n";
    for (int i = 0; i < shm->num_workers; ++i) {
        const auto& w = shm->workers[i];
        csv << i << ","
            << "\"" << w.filepath << "\","
            << w.pid << ","
            << w.total_requests << ","
            << w.malformed_lines << ","
            << w.bytes_transferred << ","
            << w.status_2xx << ","
            << w.status_3xx << ","
            << w.status_4xx << ","
            << w.status_5xx << ","
            << std::fixed << std::setprecision(4) << w.elapsed_seconds << ","
            << w.rss_kb << "\n";
    }
    return true;
}
