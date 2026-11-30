#include <iostream>
#include <fstream>
#include <vector>
#include <string>
#include <random>
#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>
#include <csignal>

static volatile sig_atomic_t keep_running = 1;

void handle_sigint(int) {
    keep_running = 0;
}

void print_usage(const char* prog) {
    std::cerr << "Uso: " << prog << " [-n total_lineas] [-r tasa_lps] [--rotar] <archivo_salida>\n"
              << "Ejemplo lote: " << prog << " -n 1000000 data/access.log\n"
              << "Ejemplo vivo: " << prog << " -r 500 --rotar data/access.log\n";
}

int main(int argc, char* argv[]) {
    std::signal(SIGINT, handle_sigint);
    std::signal(SIGTERM, handle_sigint);

    long long total_lines = -1;
    int rate_lps = 0;
    bool rotate = false;
    std::string filepath;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "-n" && i + 1 < argc) {
            total_lines = std::stoll(argv[++i]);
        } else if (arg == "-r" && i + 1 < argc) {
            rate_lps = std::stoi(argv[++i]);
        } else if (arg == "--rotar") {
            rotate = true;
        } else if (arg[0] != '-') {
            filepath = arg;
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (filepath.empty()) {
        print_usage(argv[0]);
        return 1;
    }

    const std::vector<std::string> ips = {
        "192.168.10.24", "10.0.0.15", "172.16.5.8", "192.168.1.101",
        "200.118.45.12", "181.54.22.90", "190.24.11.3", "10.10.2.44",
        "172.20.0.5", "192.168.50.77", "45.33.32.156", "8.8.8.8"
    };

    const std::vector<std::string> methods = {"GET", "POST", "PUT", "DELETE"};
    const std::vector<std::string> urls = {
        "/api/notas?id=42", "/api/notas?id=99", "/login", "/dashboard",
        "/api/estudiantes?semestre=5", "/static/app.js", "/api/reportes/pdf",
        "/api/cursos?cod=302", "/perfil", "/api/health", "/api/pagos?ref=1024",
        "/imagenes/logo.png"
    };
    const std::vector<int> statuses = {200, 200, 200, 201, 204, 301, 302, 400, 401, 403, 404, 500, 503};
    const std::vector<std::string> agents = {
        "Mozilla/5.0", "curl/8.5.0", "PostmanRuntime/7.36.0", "Chrome/130.0"
    };

    std::mt19937 rng(42);
    std::uniform_int_distribution<size_t> dist_ip(0, ips.size() - 1);
    std::uniform_int_distribution<size_t> dist_method(0, methods.size() - 1);
    std::uniform_int_distribution<size_t> dist_url(0, urls.size() - 1);
    std::uniform_int_distribution<size_t> dist_status(0, statuses.size() - 1);
    std::uniform_int_distribution<size_t> dist_agent(0, agents.size() - 1);
    std::uniform_int_distribution<int> dist_bytes(120, 65536);
    std::uniform_real_distribution<double> dist_time(0.002, 1.850);
    std::uniform_int_distribution<int> dist_malformed(1, 500);

    std::ofstream out(filepath, std::ios::app);
    if (!out.is_open()) {
        std::perror("Error abriendo archivo de salida");
        return 1;
    }

    long long generated = 0;
    int rotation_index = 1;
    const long long rotate_every = 5000;

    char line_buf[512];

    while (keep_running && (total_lines < 0 || generated < total_lines)) {
        auto batch_start = std::chrono::steady_clock::now();
        int batch_target = (rate_lps > 0) ? rate_lps : 10000;

        for (int b = 0; b < batch_target && keep_running && (total_lines < 0 || generated < total_lines); ++b) {
            if (dist_malformed(rng) == 1) {
                out << "LINEA_CORRUPTA_SIN_FORMATO_VALIDO " << generated << "\n";
            } else {
                const std::string& url = urls[dist_url(rng)];
                double req_time = dist_time(rng);
                if (url.find("reportes") != std::string::npos) {
                    req_time += 2.5;
                }

                int len = std::snprintf(
                    line_buf, sizeof(line_buf),
                    "%s - - [28/Nov/2026:13:45:00 -0500] \"%s %s HTTP/1.1\" %d %d \"-\" \"%s\" %.3f\n",
                    ips[dist_ip(rng)].c_str(),
                    methods[dist_method(rng)].c_str(),
                    url.c_str(),
                    statuses[dist_status(rng)],
                    dist_bytes(rng),
                    agents[dist_agent(rng)].c_str(),
                    req_time
                );
                out.write(line_buf, len);
            }

            ++generated;

            if (rotate && (generated % rotate_every == 0)) {
                out.flush();
                out.close();
                std::string rotated_name = filepath + "." + std::to_string(rotation_index++);
                std::rename(filepath.c_str(), rotated_name.c_str());
                out.open(filepath, std::ios::trunc);
                if (!out.is_open()) {
                    std::perror("Error recreando archivo tras rotación");
                    return 1;
                }
            }
        }

        if (rate_lps > 0) {
            out.flush();
            auto elapsed = std::chrono::steady_clock::now() - batch_start;
            auto sleep_time = std::chrono::seconds(1) - elapsed;
            if (sleep_time > std::chrono::milliseconds(0)) {
                std::this_thread::sleep_for(sleep_time);
            }
        }
    }

    out.flush();
    out.close();
    std::cout << "loggen finalizado. Total de líneas escritas: " << generated << "\n";
    return 0;
}
