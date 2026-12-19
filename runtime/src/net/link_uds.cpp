// Play Link over the 3DS's local wireless (libctru UDS; docs/notes/31-link-multiplayer.md).
//
// The host creates a UDS network (up to 8 nodes) whose beacon carries the session advert as its
// application data; clients scan for beacons of this program's communication ID, connect, and
// exchange data frames with the host (node 1) on one data channel. UDS is started at the first use
// (the protocol page lists the connection without touching the wireless) and ended at exit.
#include <3ds.h>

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

bool uds_start() {
    if (uds_up) return true;
    const Result r = udsInit(0x3000, nullptr);
    if (R_FAILED(r)) {
        rt::log("net: udsInit failed (0x%08lx): is the wireless on?\n", static_cast<unsigned long>(r));
        return false;
    }
    uds_up = true;
    atexit([] {
        stop_worker();   // registered later than the worker's own handler, so this one runs first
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
            const Result r = udsScanBeacons(buf, bufsize, &networks, &total, WLANCOMMID, 0, nullptr, false);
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
                    if (idx == scanned_.size()) scanned_.push_back(n);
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
            free(networks);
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
                return true;
            }
        }
        rt::log("net: udsConnectNetwork failed (0x%08lx)\n", static_cast<unsigned long>(r));
        return false;
    }

    void close() override {
        if (hosting_) udsDestroyNetwork();
        if (joined_) udsDisconnectNetwork();
        if (hosting_ || joined_) udsUnbind(&bind_);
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

    uint16_t lost_node() override {
        if (!hosting_) return 0;
        if (lost_ == 0) {
            const uint64_t t = SDL_GetTicks();
            if (t - last_status_ < 250) return 0;
            last_status_ = t;
            udsConnectionStatus cs;
            if (R_FAILED(udsGetConnectionStatus(&cs))) return 0;
            lost_ = static_cast<u16>(bitmask_ & ~cs.node_bitmask);
            bitmask_ = cs.node_bitmask;
        }
        for (u16 i = 1; i < 16; i++)
            if (lost_ & (1u << i)) {
                lost_ = static_cast<u16>(lost_ & ~(1u << i));
                return static_cast<uint16_t>(i + 1);   // bit 0 is node 1 (the host)
            }
        return 0;
    }

private:
    udsBindContext bind_{};
    bool hosting_ = false, joined_ = false;
    std::vector<udsNetworkStruct> scanned_;
    u16 bitmask_ = 1, lost_ = 0;
    uint64_t last_status_ = 0;
    u8 buf_[UDS_DATAFRAME_MAXSIZE];
};

}  // namespace

std::unique_ptr<Link> make_link() { return std::make_unique<UdsLink>(); }

}  // namespace net
