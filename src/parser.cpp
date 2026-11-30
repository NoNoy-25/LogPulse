#include "logpulse.hpp"
#include <charconv>
#include <cstdlib>
#include <cstring>

static inline std::string_view trim_sv(std::string_view sv) {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

ParsedEntry parse_log_line(std::string_view line) {
    ParsedEntry entry;
    line = trim_sv(line);
    if (line.empty()) return entry;

    // 1. Extraer IP (primer token hasta el espacio)
    size_t sp1 = line.find(' ');
    if (sp1 == std::string_view::npos || sp1 == 0) return entry;
    entry.ip = line.substr(0, sp1);

    // 2. Buscar inicio y fin de fecha entre corchetes [...]
    size_t br_open = line.find('[', sp1);
    if (br_open == std::string_view::npos) return entry;
    size_t br_close = line.find(']', br_open);
    if (br_close == std::string_view::npos) return entry;

    // 3. Buscar petición entre comillas "METODO URL PROTO"
    size_t q1 = line.find('"', br_close);
    if (q1 == std::string_view::npos) return entry;
    size_t q2 = line.find('"', q1 + 1);
    if (q2 == std::string_view::npos) return entry;

    std::string_view req = line.substr(q1 + 1, q2 - q1 - 1);
    size_t req_sp1 = req.find(' ');
    if (req_sp1 == std::string_view::npos) return entry;
    entry.method = req.substr(0, req_sp1);

    std::string_view rest_req = req.substr(req_sp1 + 1);
    size_t req_sp2 = rest_req.find(' ');
    std::string_view raw_url = (req_sp2 == std::string_view::npos) ? rest_req : rest_req.substr(0, req_sp2);
    if (raw_url.empty()) return entry;

    // Eliminar cadena de consulta (?...) para el ranking
    size_t qmark = raw_url.find('?');
    entry.url = (qmark == std::string_view::npos) ? raw_url : raw_url.substr(0, qmark);

    // 4. Extraer código de estado y bytes después de q2
    std::string_view after_req = trim_sv(line.substr(q2 + 1));
    size_t st_sp = after_req.find(' ');
    if (st_sp == std::string_view::npos) return entry;

    std::string_view status_sv = after_req.substr(0, st_sp);
    int status_val = 0;
    auto res_st = std::from_chars(status_sv.data(), status_sv.data() + status_sv.size(), status_val);
    if (res_st.ec != std::errc() || status_val < 100 || status_val > 599) return entry;
    entry.status = status_val;

    std::string_view after_status = trim_sv(after_req.substr(st_sp + 1));
    size_t bytes_sp = after_status.find(' ');
    std::string_view bytes_sv = (bytes_sp == std::string_view::npos) ? after_status : after_status.substr(0, bytes_sp);

    if (bytes_sv != "-") {
        uint64_t bytes_val = 0;
        auto res_b = std::from_chars(bytes_sv.data(), bytes_sv.data() + bytes_sv.size(), bytes_val);
        if (res_b.ec != std::errc()) return entry;
        entry.bytes = bytes_val;
    }

    // 5. Tiempo de respuesta opcional al final de la línea (tras la última comilla de User-Agent)
    size_t last_quote = line.rfind('"');
    if (last_quote != std::string_view::npos && last_quote > q2 && last_quote + 1 < line.size()) {
        std::string_view tail = trim_sv(line.substr(last_quote + 1));
        if (!tail.empty() && tail != "-") {
            char num_buf[64];
            if (tail.size() < sizeof(num_buf)) {
                std::memcpy(num_buf, tail.data(), tail.size());
                num_buf[tail.size()] = '\0';
                char* endptr = nullptr;
                double rt = std::strtod(num_buf, &endptr);
                if (endptr != num_buf && rt >= 0.0) {
                    entry.has_response_time = true;
                    entry.response_time = rt;
                }
            }
        }
    }

    entry.valid = true;
    return entry;
}
