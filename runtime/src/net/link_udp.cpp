// Play Link over UDP (desktop, POSIX; docs/notes/31-link-multiplayer.md): the local network, and the
// test bed for the 3DS's local wireless (two instances on one machine find each other on 127.0.0.1).
//
// The host listens on one port (MOTORACER_NET_PORT, default 47625) and answers discovery datagrams
// with its advert; clients send discovery to the broadcast address, to 127.0.0.1 and to every
// address in MOTORACER_NET_HOSTS (host[:port],... for networks without broadcast), then talk to the
// host they chose from a port of their own. Datagrams: 'D' discovery, 'I' advert, others are the
// session layer's (starting with 'L').
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <SDL3/SDL.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>

#include "link.h"
#include "runtime.h"

namespace net {
namespace {

constexpr uint8_t DISCOVER = 'D', ADVERT = 'I';

uint16_t port() {
    const char *e = getenv("MOTORACER_NET_PORT");
    const int p = e ? atoi(e) : 0;
    return static_cast<uint16_t>(p > 0 && p < 65536 ? p : 47625);
}

std::string addr_str(const sockaddr_in &a) {
    char b[64];
    inet_ntop(AF_INET, &a.sin_addr, b, sizeof b);
    return std::string(b) + ":" + std::to_string(ntohs(a.sin_port));
}

bool same(const sockaddr_in &a, const sockaddr_in &b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}

class UdpLink final : public Link {
public:
    ~UdpLink() override { close(); }
    const char *name() const override { return "Local network"; }

    bool host(const std::vector<uint8_t> &advert, int) override {
        close();
        if (!open_socket(port())) return false;
        hosting_ = true;
        advert_ = advert;
        next_node_ = 2;
        rt::log("net: udp host on port %u\n", port());
        return true;
    }
    void set_advert(const std::vector<uint8_t> &advert) override { advert_ = advert; }

    std::vector<Found> scan(uint32_t ms) override {
        std::vector<Found> out;
        if (hosting_) return out;
        if (fd_ < 0 && !open_socket(0)) return out;
        std::vector<sockaddr_in> targets;
        auto add = [&](const char *host, uint16_t p) {
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_DGRAM;
            if (getaddrinfo(host, nullptr, &hints, &res) || !res) return;
            sockaddr_in a = *reinterpret_cast<sockaddr_in *>(res->ai_addr);
            a.sin_port = htons(p);
            targets.push_back(a);
            freeaddrinfo(res);
        };
        add("255.255.255.255", port());
        add("127.0.0.1", port());
        if (const char *e = getenv("MOTORACER_NET_HOSTS")) {
            std::string s = e;
            size_t i = 0;
            while (i <= s.size()) {
                size_t j = s.find(',', i);
                if (j == std::string::npos) j = s.size();
                std::string h = s.substr(i, j - i);
                uint16_t p = port();
                if (size_t c = h.rfind(':'); c != std::string::npos) {
                    p = static_cast<uint16_t>(atoi(h.c_str() + c + 1));
                    h.resize(c);
                }
                if (!h.empty()) add(h.c_str(), p);
                i = j + 1;
            }
        }
        const uint8_t d[2] = {DISCOVER, 1};
        for (auto &t : targets) sendto(fd_, d, sizeof d, 0, reinterpret_cast<sockaddr *>(&t), sizeof t);
        const uint64_t end = SDL_GetTicks() + ms;
        uint8_t buf[2048];
        while (SDL_GetTicks() < end) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = recvfrom(fd_, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &fl);
            if (n <= 0) { SDL_Delay(5); continue; }
            if (buf[0] != ADVERT) continue;
            // hosts keep their index across scans (the session layer remembers them for a while)
            size_t idx = 0;
            while (idx < scanned_.size() && !same(scanned_[idx], from)) idx++;
            if (idx == scanned_.size()) scanned_.push_back(from);
            bool dup = false;
            for (auto &f : out) dup |= f.backend_index == idx;
            if (dup) continue;
            Found f;
            f.where = addr_str(from);
            f.advert.assign(buf + 1, buf + n);
            f.backend_index = static_cast<uint32_t>(idx);
            out.push_back(f);
        }
        return out;
    }

    bool join(const Found &f) override {
        if (f.backend_index >= scanned_.size()) return false;
        if (fd_ < 0 && !open_socket(0)) return false;
        host_addr_ = scanned_[f.backend_index];
        joined_ = true;
        return true;
    }

    void close() override {
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
        hosting_ = joined_ = false;
        nodes_.clear();
        addrs_.clear();
    }

    bool send(uint16_t node, const void *data, size_t size) override {
        if (fd_ < 0) return false;
        if (!hosting_) {
            if (!joined_ || (node != HOST_NODE && node != ALL_NODES)) return false;
            return sendto(fd_, data, size, 0, reinterpret_cast<const sockaddr *>(&host_addr_), sizeof host_addr_) >= 0;
        }
        if (node == ALL_NODES) {
            for (auto &[n, a] : addrs_) sendto(fd_, data, size, 0, reinterpret_cast<const sockaddr *>(&a), sizeof a);
            return true;
        }
        auto it = addrs_.find(node);
        if (it == addrs_.end()) return false;
        return sendto(fd_, data, size, 0, reinterpret_cast<const sockaddr *>(&it->second), sizeof it->second) >= 0;
    }

    bool poll(uint16_t &node, std::vector<uint8_t> &data) override {
        if (fd_ < 0) return false;
        uint8_t buf[2048];
        for (;;) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = recvfrom(fd_, buf, sizeof buf, 0, reinterpret_cast<sockaddr *>(&from), &fl);
            if (n <= 0) return false;
            if (hosting_) {
                if (buf[0] == DISCOVER) {   // answer with the advert
                    std::vector<uint8_t> a(1, ADVERT);
                    a.insert(a.end(), advert_.begin(), advert_.end());
                    sendto(fd_, a.data(), a.size(), 0, reinterpret_cast<sockaddr *>(&from), fl);
                    continue;
                }
                const uint64_t key = (static_cast<uint64_t>(from.sin_addr.s_addr) << 16) | from.sin_port;
                auto it = nodes_.find(key);
                if (it == nodes_.end()) {
                    if (next_node_ == ALL_NODES) continue;
                    it = nodes_.emplace(key, next_node_).first;
                    addrs_[next_node_++] = from;
                }
                node = it->second;
            } else {
                if (!joined_ || !same(from, host_addr_) || buf[0] == ADVERT) continue;
                node = HOST_NODE;
            }
            data.assign(buf, buf + n);
            return true;
        }
    }

private:
    bool open_socket(uint16_t p) {
        fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;
        int one = 1;
        setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
        if (p) setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(p);
        if (bind(fd_, reinterpret_cast<sockaddr *>(&a), sizeof a) < 0) {
            rt::log("net: udp: cannot bind port %u (%s)\n", p, strerror(errno));
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL) | O_NONBLOCK);
        return true;
    }

    int fd_ = -1;
    bool hosting_ = false, joined_ = false;
    std::vector<uint8_t> advert_;
    std::vector<sockaddr_in> scanned_;
    sockaddr_in host_addr_{};
    std::map<uint64_t, uint16_t> nodes_;
    std::map<uint16_t, sockaddr_in> addrs_;
    uint16_t next_node_ = 2;
};

}  // namespace

std::unique_ptr<Link> make_link() { return std::make_unique<UdpLink>(); }

}  // namespace net
