// Play Link over the 3DS's local wireless (libctru UDS; docs/notes/31-link-multiplayer.md).
//
// The host creates a UDS network (up to 8 nodes) whose beacon carries the session advert as its
// application data; clients scan for beacons of this program's communication ID, connect, and
// exchange data frames with the host (node 1) on one data channel. UDS is started at the first use
// (the protocol page lists the connection without touching the wireless) and ended at exit.
//
// Losing the network (the wireless switched off, the host gone, sleep): both sides poll
// udsGetConnectionStatus; the session layer then drops the node at once instead of after its timeout.
// Sleep is not allowed while a network is up (the lid closed keeps the session; the system's sleep
// turns the wireless off). The HOME Menu keeps the network: the worker thread keeps the peers alive.
#include <3ds.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include <SDL3/SDL.h>

#include "link.h"
#include "session.h"
#include "runtime.h"

namespace net {
namespace {

constexpr u32 WLANCOMMID = 0x4D523937;   // "MR97": this program's local-wireless id
constexpr u8 DATA_CHANNEL = 1;
const char PASSPHRASE[] = "Moto Racer recomp Play Link 1";

bool uds_up = false;

// udsConnectionStatus.status (as 3dbrew / Citra's NWM_UDS name them)
constexpr u32 ST_NOT_CONNECTED = 3, ST_HOST = 6, ST_CLIENT = 9;
constexpr uint64_t STATUS_MS = 250;

bool uds_start() {
    if (uds_up) return true;
    const Result r = udsInit(0x3000, nullptr);
    if (R_FAILED(r)) {
        rt::log("net: udsInit failed (0x%08lx): is the wireless on?\n", static_cast<unsigned long>(r));
        return false;
    }
    uds_up = true;
    atexit([] {
        stop_worker();     // registered later than the worker's own handler, so this one runs first
        close_session();   // the peers hear LEAVE now instead of timing out
        udsExit();
        uds_up = false;
    });
    return true;
}

class UdsLink final : public Link {
public:
    ~UdsLink() override { close(); }
    const char *name() const override { return "Local wireless"; }

    bool host(const std::vector<uint8_t> &advert, int max_nodes) override {
        close();
        if (!uds_start()) return false;
        udsNetworkStruct net;
        udsGenerateDefaultNetworkStruct(&net, WLANCOMMID, 0, static_cast<u8>(max_nodes < 2 ? 2 : max_nodes > 8 ? 8 : max_nodes));
        Result r = udsCreateNetwork(&net, PASSPHRASE, sizeof PASSPHRASE, &bind_, DATA_CHANNEL, UDS_DEFAULT_RECVBUFSIZE);
        if (R_FAILED(r)) {
            rt::log("net: udsCreateNetwork failed (0x%08lx)\n", static_cast<unsigned long>(r));
            return false;
        }
        hosting_ = true;
        bitmask_ = 1;
        lost_ = 0;
        down_ = false;
        last_status_ = SDL_GetTicks();
        aptSetSleepAllowed(false);
        set_advert(advert);
        rt::log("net: local wireless network up (%d nodes)\n", max_nodes);
        return true;
    }

    void set_advert(const std::vector<uint8_t> &advert) override {
        if (!hosting_) return;
        const Result r = udsSetApplicationData(advert.data(), advert.size() > MAX_ADVERT ? MAX_ADVERT : advert.size());
        if (R_FAILED(r)) rt::log("net: udsSetApplicationData failed (0x%08lx)\n", static_cast<unsigned long>(r));
    }

    std::vector<Found> scan(uint32_t ms) override {
        std::vector<Found> out;
        if (hosting_ || joined_ || !uds_start()) return out;
        const size_t bufsize = 0x4000;
        void *buf = malloc(bufsize);
        if (!buf) return out;
        const uint64_t end = SDL_GetTicks() + ms;
        do {
            udsNetworkScanInfo *networks = nullptr;
            size_t total = 0;
            memset(buf, 0, bufsize);
            const uint64_t t0 = SDL_GetTicks();
            if (!first_scan_) first_scan_ = t0;
            const Result r = udsScanBeacons(buf, bufsize, &networks, &total, WLANCOMMID, 0, nullptr, false);
            // how long a scan blocks (first ones only) and when each host is first seen: the Games list's delay
            if (++scan_calls_ <= 3)
                rt::log_queued("net: udsScanBeacons took %lu ms (%zu found)\n", static_cast<unsigned long>(SDL_GetTicks() - t0), total);
            if (R_SUCCEEDED(r)) {
                for (size_t i = 0; i < total; i++) {
                    const udsNetworkStruct &n = networks[i].network;
                    // hosts keep their index across scans (the session layer remembers them a while)
                    size_t idx = 0;
                    while (idx < scanned_.size() && memcmp(scanned_[idx].host_macaddress, n.host_macaddress, 6)) idx++;
                    bool dup = false;
                    for (auto &f : out) dup |= f.backend_index == idx;
                    if (dup) continue;
                    u8 appdata[0xC8];
                    size_t actual = 0;
                    if (R_FAILED(udsGetNetworkStructApplicationData(&n, appdata, sizeof appdata, &actual)) || !actual) continue;
                    if (idx == scanned_.size()) {
                        scanned_.push_back(n);
                        rt::log_queued("net: first beacon from %02x:%02x:%02x:%02x:%02x:%02x (scan call %lu, %lu ms since the first)\n",
                                       n.host_macaddress[0], n.host_macaddress[1], n.host_macaddress[2], n.host_macaddress[3],
                                       n.host_macaddress[4], n.host_macaddress[5], static_cast<unsigned long>(scan_calls_),
                                       static_cast<unsigned long>(t0 - first_scan_));
                    }
                    else scanned_[idx] = n;   // the latest beacon (players, channel)
                    Found f;
                    char where[32];
                    snprintf(where, sizeof where, "%02x:%02x:%02x:%02x:%02x:%02x", n.host_macaddress[0], n.host_macaddress[1],
                             n.host_macaddress[2], n.host_macaddress[3], n.host_macaddress[4], n.host_macaddress[5]);
                    f.where = where;
                    f.advert.assign(appdata, appdata + actual);
                    f.backend_index = static_cast<uint32_t>(idx);
                    out.push_back(f);
                }
            }
            else {
                static int logged = 0;
                if (logged++ < 4) rt::log_queued("net: udsScanBeacons failed (0x%08lx)\n", static_cast<unsigned long>(r));
            }
            free(networks);
            // a scan takes a while on the console; an emulator answers at once: not a busy loop
            const uint64_t t = SDL_GetTicks();
            if (t < end) SDL_Delay(static_cast<uint32_t>(std::min<uint64_t>(100, end - t)));
        } while (SDL_GetTicks() < end);
        free(buf);
        return out;
    }

    bool join(const Found &f) override {
        if (f.backend_index >= scanned_.size() || !uds_start()) return false;
        Result r = 0;
        for (int tries = 0; tries < 5; tries++) {
            r = udsConnectNetwork(&scanned_[f.backend_index], PASSPHRASE, sizeof PASSPHRASE, &bind_,
                                  UDS_BROADCAST_NETWORKNODEID, UDSCONTYPE_Client, DATA_CHANNEL, UDS_DEFAULT_RECVBUFSIZE);
            if (R_SUCCEEDED(r)) {
                joined_ = true;
                lost_ = 0;
                last_status_ = SDL_GetTicks();
                aptSetSleepAllowed(false);
                return true;
            }
            SDL_Delay(100);
        }
        rt::log("net: udsConnectNetwork failed (0x%08lx)\n", static_cast<unsigned long>(r));
        return false;
    }

    void close() override {
        if (hosting_) udsDestroyNetwork();
        if (joined_) udsDisconnectNetwork();
        if (hosting_ || joined_) {
            udsUnbind(&bind_);
            aptSetSleepAllowed(true);
        }
        hosting_ = joined_ = false;
    }

    bool send(uint16_t node, const void *data, size_t size) override {
        if (!hosting_ && !joined_) return false;
        const u16 dst = node == ALL_NODES ? UDS_BROADCAST_NETWORKNODEID : node;
        const Result r = udsSendTo(dst, DATA_CHANNEL, UDS_SENDFLAG_Default, data, size);
        if (UDS_CHECK_SENDTO_FATALERROR(r)) {
            static int logged = 0;
            if (logged++ < 8) rt::log_queued("net: udsSendTo failed (0x%08lx)\n", static_cast<unsigned long>(r));
            return false;
        }
        return true;
    }

    bool poll(uint16_t &node, std::vector<uint8_t> &data) override {
        if (!hosting_ && !joined_) return false;
        size_t actual = 0;
        u16 src = 0;
        const Result r = udsPullPacket(&bind_, buf_, sizeof buf_, &actual, &src);
        if (R_FAILED(r) || !actual) return false;
        node = src;
        data.assign(buf_, buf_ + actual);
        return true;
    }

    // Host: a client that left; client: HOST_NODE once the connection is gone. Also either side's network
    // ending (the wireless switched off): the host then loses every client.
    uint16_t lost_node() override {
        if (!hosting_ && !joined_) return 0;
        if (lost_ == 0 && !down_) {
            const uint64_t t = SDL_GetTicks();
            if (t - last_status_ < STATUS_MS) return 0;
            last_status_ = t;
            udsConnectionStatus cs;
            const Result r = udsGetConnectionStatus(&cs);
            const bool up = R_SUCCEEDED(r) && cs.status == (hosting_ ? ST_HOST : ST_CLIENT);
            if (!up && R_SUCCEEDED(r) && cs.status != ST_NOT_CONNECTED && joined_) return 0;   // in between: ask again
            if (!up) {
                rt::log_queued("net: local wireless network gone (status %lu, 0x%08lx)\n",
                               R_SUCCEEDED(r) ? static_cast<unsigned long>(cs.status) : 0ul, static_cast<unsigned long>(r));
                if (joined_) return HOST_NODE;
                lost_ = static_cast<u16>(bitmask_ & ~1u);
                bitmask_ = 1;
                down_ = true;   // once: the session goes on with the host alone
            } else {
                lost_ = static_cast<u16>(bitmask_ & ~cs.node_bitmask);
                bitmask_ = cs.node_bitmask;
            }
        }
        if (joined_) return 0;
        for (u16 i = 1; i < 16; i++)
            if (lost_ & (1u << i)) {
                lost_ = static_cast<u16>(lost_ & ~(1u << i));
                return static_cast<uint16_t>(i + 1);   // bit 0 is node 1 (the host)
            }
        return 0;
    }

private:
    udsBindContext bind_{};
    bool hosting_ = false, joined_ = false, down_ = false;
    std::vector<udsNetworkStruct> scanned_;
    u16 bitmask_ = 1, lost_ = 0;
    uint64_t last_status_ = 0, first_scan_ = 0;
    unsigned long scan_calls_ = 0;
    u8 buf_[UDS_DATAFRAME_MAXSIZE];
};

}  // namespace

std::unique_ptr<Link> make_link() { return std::make_unique<UdsLink>(); }

}  // namespace net
