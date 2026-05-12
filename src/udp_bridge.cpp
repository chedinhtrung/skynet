#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr uint16_t kAppPort = 9001;
constexpr uint16_t kDronePort = 9002;
constexpr size_t kMaxPacketSize = 2048;

std::mutex g_log_mutex;

std::string now_string() {
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    const std::time_t t = clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&t, &tm);

    char buf[64];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    return std::string(buf);
}

void log_line(const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    std::cout << "[" << now_string() << "] " << msg << std::endl;
}

std::string endpoint_to_str(const sockaddr_in& addr) {
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &addr.sin_addr, ip, sizeof(ip));
    return std::string(ip) + ":" + std::to_string(ntohs(addr.sin_port));
}

bool make_bound_socket(uint16_t port, int& out_fd) {
    out_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (out_fd < 0) {
        log_line("socket() failed on port " + std::to_string(port) + ": " + std::strerror(errno));
        return false;
    }

    const int yes = 1;
    if (setsockopt(out_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes)) < 0) {
        log_line("setsockopt(SO_REUSEADDR) failed on port " + std::to_string(port) + ": " + std::strerror(errno));
        ::close(out_fd);
        return false;
    }

    sockaddr_in bind_addr{};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(port);

    if (bind(out_fd, reinterpret_cast<sockaddr*>(&bind_addr), sizeof(bind_addr)) < 0) {
        log_line("bind failed on " + endpoint_to_str(bind_addr) + " " + std::strerror(errno));
        ::close(out_fd);
        return false;
    }

    log_line("BOUND" + endpoint_to_str(bind_addr));
    return true;
}

struct PeerState {
    sockaddr_in addr{};
    bool valid = false;
};

void relay_loop(const char* direction_name,
                int recv_fd,
                PeerState& src_peer,
                std::mutex& src_mutex,
                int send_fd,
                PeerState& dst_peer,
                std::mutex& dst_mutex,
                const char* drop_reason) {
    std::vector<char> buffer(kMaxPacketSize);
    uint64_t packet_count = 0;
    uint64_t byte_count = 0;

    while (true) {
        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const ssize_t received = recvfrom(
            recv_fd, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&from), &from_len);

        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            log_line(std::string(direction_name) + " recvfrom error: " + std::strerror(errno));
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(src_mutex);
            const bool changed = !src_peer.valid || src_peer.addr.sin_addr.s_addr != from.sin_addr.s_addr ||
                                 src_peer.addr.sin_port != from.sin_port;
            if (changed) {
                const std::string old_peer = src_peer.valid ? endpoint_to_str(src_peer.addr) : "none";
                src_peer.addr = from;
                src_peer.valid = true;
                log_line(std::string(direction_name) + " peer update: " + old_peer + " -> " + endpoint_to_str(from));
            }
        }

        sockaddr_in dest{};
        bool can_send = false;
        {
            std::lock_guard<std::mutex> lock(dst_mutex);
            if (dst_peer.valid) {
                dest = dst_peer.addr;
                can_send = true;
            }
        }

        if (!can_send) {
            log_line(std::string("DROP ") + direction_name + " reason=" + drop_reason +
                     " bytes=" + std::to_string(received));
            continue;
        }

        const ssize_t sent = sendto(send_fd,
                                    buffer.data(),
                                    static_cast<size_t>(received),
                                    0,
                                    reinterpret_cast<sockaddr*>(&dest),
                                    sizeof(dest));

        if (sent < 0) {
            log_line(std::string(direction_name) + " sendto error: " + std::strerror(errno));
            continue;
        }

        packet_count += 1;
        byte_count += static_cast<uint64_t>(sent);
        if ((packet_count % 100) == 0) {
            log_line(std::string(direction_name) + " packets=" + std::to_string(packet_count) +
                     " bytes=" + std::to_string(byte_count));
        }
    }
}

} 

int main() {
    int app_fd = -1;
    int drone_fd = -1;

    if (!make_bound_socket(kAppPort, app_fd) || !make_bound_socket(kDronePort, drone_fd)) {
        return 1;
    }

    PeerState app_peer;
    PeerState drone_peer;
    std::mutex app_peer_mutex;
    std::mutex drone_peer_mutex;

    std::thread app_to_drone([&]() {
        relay_loop("APP->DRONE",
                   app_fd,
                   app_peer,
                   app_peer_mutex,
                   drone_fd,
                   drone_peer,
                   drone_peer_mutex,
                   "no_drone_peer");
    });

    std::thread drone_to_app([&]() {
        relay_loop("DRONE->APP",
                   drone_fd,
                   drone_peer,
                   drone_peer_mutex,
                   app_fd,
                   app_peer,
                   app_peer_mutex,
                   "no_app_peer");
    });

    app_to_drone.join();
    drone_to_app.join();

    ::close(app_fd);
    ::close(drone_fd);
    return 0;
}
