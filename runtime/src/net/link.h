// Play Link transports (docs/notes/31-link-multiplayer.md): a star of nodes around a host, datagrams
// of at most MAX_DATAGRAM bytes, no delivery guarantee (net::Session adds acknowledged delivery).
//
// Node ids: the host is 1, clients 2.. (as the 3DS's local wireless numbers them). The host's link
// advertises a small blob (the session, at most MAX_ADVERT bytes) that scanning clients see.
//
// Backends: link_udp.cpp (desktop: UDP on the local network, a test bed for the 3DS), link_uds.cpp
// (3DS local wireless). One per build (net::make_link).
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace net {

constexpr size_t MAX_DATAGRAM = 1400;   // below UDS_DATAFRAME_MAXSIZE (1478) and an Ethernet MTU
constexpr size_t MAX_ADVERT = 200;      // a UDS beacon's application data (0xC8)
constexpr uint16_t HOST_NODE = 1;
constexpr uint16_t ALL_NODES = 0xFFFF;

struct Found {                 // a host seen by scan()
    std::string where;         // backend address (shown in the log)
    std::vector<uint8_t> advert;
    uint32_t backend_index = 0;   // backend bookkeeping (which entry of its last scan)
};

class Link {
public:
    virtual ~Link() = default;
    virtual const char *name() const = 0;   // the connection's name in the game's protocol list
    // Host: start a network that advertises `advert` (set_advert changes it later).
    virtual bool host(const std::vector<uint8_t> &advert, int max_nodes) = 0;
    virtual void set_advert(const std::vector<uint8_t> &advert) = 0;
    // Client: look for hosts for about `ms` (blocking); join one of the last scan's.
    virtual std::vector<Found> scan(uint32_t ms) = 0;
    virtual bool join(const Found &f) = 0;
    virtual void close() = 0;   // leave / end the network
    // Datagrams: to a node (ALL_NODES: every other node; a client reaches only the host). Thread-safe
    // with respect to poll() is not required: net::Session serialises the calls.
    virtual bool send(uint16_t node, const void *data, size_t size) = 0;
    // Next received datagram (non-blocking): false if none. `node`: the sender.
    virtual bool poll(uint16_t &node, std::vector<uint8_t> &data) = 0;
    // A node the backend knows has left (UDS connection status); 0 if none. On a client: HOST_NODE when
    // its connection to the host is gone.
    virtual uint16_t lost_node() { return 0; }
};

std::unique_ptr<Link> make_link();   // the build's backend (nullptr: none available)

}  // namespace net
