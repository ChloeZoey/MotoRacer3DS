// A stand-in for libctru's <3ds.h>: what link_uds.cpp and session.cpp use, with the UDS calls
// implemented by mock_uds.cpp (local wireless simulated over UDP on 127.0.0.1). The structs and
// constants are copied from libctru's services/uds.h so the code under test compiles unchanged.
#pragma once
#include <cstddef>
#include <cstdint>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef s32 Result; typedef u32 Handle;
#define R_SUCCEEDED(res) ((res) >= 0)
#define R_FAILED(res) ((res) < 0)
#define BIT(n) (1U << (n))

#define UDS_MAXNODES 16
#define UDS_BROADCAST_NETWORKNODEID 0xFFFF
#define UDS_HOST_NETWORKNODEID 0x1
#define UDS_DEFAULT_RECVBUFSIZE 0x2E30
#define UDS_DATAFRAME_MAXSIZE 0x5C6
#define UDS_CHECK_SENDTO_FATALERROR(x) (R_FAILED(x) && x != (Result)0xC86113F0)

typedef struct { u64 uds_friendcodeseed; u8 usercfg[0x18]; u16 NetworkNodeID; u16 pad_x22; u32 word_x24; } udsNodeInfo;
typedef struct {
    u32 status; u32 unk_x4; u16 cur_NetworkNodeID; u16 unk_xa; u32 unk_xc[0x20 >> 2];
    u8 total_nodes; u8 max_nodes; u16 node_bitmask;
} udsConnectionStatus;
typedef struct {
    u8 host_macaddress[6]; u8 channel; u8 pad_x7; u8 initialized_flag; u8 unk_x9[3]; u8 oui_value[3]; u8 oui_type;
    u32 wlancommID; u8 id8; u8 unk_x15; u16 attributes; u32 networkID; u8 total_nodes; u8 max_nodes; u8 unk_x1e;
    u8 unk_x1f; u8 unk_x20[0x1f]; u8 appdata_size; u8 appdata[0xc8];
} udsNetworkStruct;
typedef struct { u32 BindNodeID; Handle event; bool spectator; } udsBindContext;
typedef struct { u32 size; u8 unk_x4; u8 channel; u8 unk_x6; u8 unk_x7; u8 mac_address[6]; u8 unk_xe[6]; u32 unk_x14; u32 val_x1c; } nwmBeaconDataReplyEntry;
typedef struct { nwmBeaconDataReplyEntry datareply_entry; udsNetworkStruct network; udsNodeInfo nodes[UDS_MAXNODES]; } udsNetworkScanInfo;
enum { UDS_SENDFLAG_Default = BIT(0), UDS_SENDFLAG_Broadcast = BIT(1) };
typedef enum { UDSCONTYPE_Client = 0x1, UDSCONTYPE_Spectator = 0x2 } udsConnectionType;

Result udsInit(size_t sharedmem_size, const char *username);
void udsExit(void);
void udsGenerateDefaultNetworkStruct(udsNetworkStruct *network, u32 wlancommID, u8 id8, u8 max_nodes);
Result udsScanBeacons(void *outbuf, size_t maxsize, udsNetworkScanInfo **networks, size_t *total_networks, u32 wlancommID, u8 id8, const u8 *host_macaddress, bool connected);
Result udsSetApplicationData(const void *buf, size_t size);
Result udsGetNetworkStructApplicationData(const udsNetworkStruct *network, void *buf, size_t size, size_t *actual_size);
Result udsUnbind(udsBindContext *bindcontext);
Result udsPullPacket(const udsBindContext *bindcontext, void *buf, size_t size, size_t *actual_size, u16 *src_NetworkNodeID);
Result udsSendTo(u16 dst_NetworkNodeID, u8 data_channel, u8 flags, const void *buf, size_t size);
Result udsCreateNetwork(const udsNetworkStruct *network, const void *passphrase, size_t passphrase_size, udsBindContext *context, u8 data_channel, u32 recv_buffer_size);
Result udsConnectNetwork(const udsNetworkStruct *network, const void *passphrase, size_t passphrase_size, udsBindContext *context, u16 recv_NetworkNodeID, udsConnectionType connection_type, u8 data_channel, u32 recv_buffer_size);
Result udsDestroyNetwork(void);
Result udsDisconnectNetwork(void);
Result udsGetConnectionStatus(udsConnectionStatus *output);

// APT / threads (std::thread underneath)
void aptSetSleepAllowed(bool allowed);
Result APT_CheckNew3DS(bool *out);
typedef struct MockThread *Thread;
typedef void (*ThreadFunc)(void *);
Thread threadCreate(ThreadFunc entrypoint, void *arg, size_t stack_size, int prio, int core_id, bool detached);
Result threadJoin(Thread thread, u64 timeout_ns);
void threadFree(Thread thread);
