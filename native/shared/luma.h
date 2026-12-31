#pragma once
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { LD_MAC = 1, LD_WINDOWS = 2, LD_PORT = 49327 };
typedef struct {
    uint64_t size;
    char version[40];
    char asset[96];
} LDUpdateInfo;
// 1 available, 0 current, -1 invalid metadata, -2 incomplete/unsigned release.
int ld_update_latest(const uint8_t*, size_t, uint32_t platform, LDUpdateInfo*);
bool ld_update_manifest(const LDUpdateInfo*, uint32_t platform, const uint8_t*, size_t,
                        const uint8_t*, size_t, uint8_t hash[32]);
bool ld_update_digest(const uint8_t*, size_t, const uint8_t hash[32]);
enum {
    LD_AUTO = 0,
    LD_AVC = 1,
    LD_HEVC = 2,
    LD_BGRA = 3,
    LD_RGB = 4,
    LD_PREDICTED = 5,
    LD_RESTORE = 6
}; // 5 and 6 are renderer-only
enum {
    LD_INFO = 1,
    LD_APPROVE = 2,
    LD_LIVE = 3,
    LD_END = 4,
    LD_READY = 5,
    LD_ENROLLED = 6,
    LD_LOCKOUT = 7,
    LD_NEW_PIN = 8,
    LD_RECONNECTING = 9,
    LD_RESUMED = 10
};
enum {
    LD_MOVE = 1,
    LD_DELTA,
    LD_BUTTON,
    LD_WHEEL,
    LD_KEY,
    LD_RESET,
    LD_IME,
    LD_SWITCH_APP,
    LD_RAW_KEY,
    LD_RAW_BUTTON,
    LD_RAW_WHEEL
}; // Last four are viewer-side commands only.
enum {
    LD_ADAPTIVE = 1,
    LD_MAP = 2,
    LD_TCP_ONLY = 4,
    LD_VIEW_ONLY = 8,
    LD_SHARP = 16,
    LD_AUDIO = 32,
    LD_CLIP = 64,
    LD_CAN_TRUST = 128,
    LD_FILES = 256,
    // Viewer-only preference. Hosts accept both transports regardless of local preferences.
    LD_UDP_ONLY = 512
};

enum { LD_ACCESS_OFF = 0, LD_ACCESS_PASSWORD = 1, LD_ACCESS_ASK = 3, LD_ACCESS_PERSONAL = 5 };
enum { LD_PIN = 0, LD_PASSWORD = 1, LD_TRUSTED = 2, LD_REQUEST = 4 };
enum {
    LD_TEXT = 1,
    LD_PNG = 2,
    LD_RICH = 3,
    LD_LOCAL_FILES = 4,
    LD_LOCAL_CUT = 5,
    LD_MAX_TEXT = 1048576,
    LD_MAX_COPY = 8388608,
    LD_MAX_AUDIO = 1000
};
typedef struct LDSession LDSession;
// Published by the host after authorization. IDs are nonzero and local to
// this session. The directory never contains device names or desktop paths.
enum {
    LD_DISPLAY_MAIN = 1,
    LD_DISPLAY_VIRTUAL = 2,
    LD_DISPLAY_NEEDS_DRIVER = 4,
    LD_DISPLAY_UNAVAILABLE = 8,
    LD_MAX_DISPLAYS = 16
};
typedef struct {
    uint32_t id, width, height, flags;
} LDDisplay;
typedef struct {
    uint32_t count, active, pending;
    LDDisplay displays[LD_MAX_DISPLAYS];
} LDDisplayList;
// Publish on initial capture, topology changes, or after handling a request
// (including refusal). Set active to the ID actually being captured.
int ld_supports_displays(LDSession*);
// Changes only on a video boundary, not when another display is plugged in.
uint32_t ld_display_revision(LDSession*);
int ld_publish_displays(LDSession*, const LDDisplayList*);
LDDisplayList ld_displays(LDSession*);
uint32_t ld_take_display(LDSession*);
int ld_select_display(LDSession*, uint32_t id);
enum {
    LD_FILES_IDLE = 0,
    LD_FILES_PREPARING,
    LD_FILES_OFFERED,
    LD_FILES_AVAILABLE,
    LD_FILES_SENDING,
    LD_FILES_RECEIVING,
    LD_FILES_SENT,
    LD_FILES_RECEIVED,
    LD_FILES_CANCELED,
    LD_FILES_FAILED,
    LD_FILES_CUT_READY,
    LD_FILES_MOVED,
    LD_FILES_KEPT,
    LD_FILES_SAVED,
    LD_FILES_SUPERSEDED
};
typedef struct {
    uint32_t state, entries;
    uint64_t total_bytes, done_bytes;
    char name[256];
} LDFileInfo;
LDFileInfo ld_file_info(LDSession*);
int ld_file_accept(LDSession*);
int ld_file_cancel(LDSession*);
int ld_file_paste(LDSession*);
int ld_file_enabled(LDSession*);
// Local UTF-8 paths, never wire data. Lists are NUL-terminated per entry.
int ld_file_root(LDSession*, const uint8_t*, size_t);
// Separate the native clipboard inbox from recoverable originals. Missing
// paths disable that use only. Neither directory is sent to the peer.
int ld_file_roots(LDSession*, const uint8_t* inbox, size_t inboxLen, const uint8_t* downloads,
                  size_t downloadsLen);
void ld_file_cache_observe(LDSession*, uint64_t stamp);
void ld_file_result_at(LDSession*, uint32_t serial, uint32_t ok, uint64_t stamp);
void ld_file_cache_resume(const uint8_t* inbox, size_t inboxLen);
int ld_file_cache_watching(void);
void ld_file_cache_idle(uint64_t stamp);
int ld_file_offer(LDSession*, const uint8_t*, size_t);
// A native selection, with both desktop endpoints opted in. A move
// receipt requires proof that the destination application moved every root.
int ld_file_copy(LDSession*, const uint8_t*, size_t, uint32_t cut);
int ld_file_moved(LDSession*, uint32_t serial);
void ld_file_changed(LDSession*);
typedef struct LDVault LDVault;
typedef struct {
    char name[104];
    uint32_t enabled, view_only;
} LDWebInfo;
int ld_web_info(const LDVault*, uint32_t index, LDWebInfo*);
int ld_web_add(LDVault*, const char* name, uint32_t view_only);
int ld_web_change(LDVault*, uint32_t index, uint32_t action);
size_t ld_web_token(const LDVault*, uint32_t index, char*, size_t cap);
size_t ld_web_fingerprint(const LDVault*, char*, size_t cap);
typedef struct LDDirectory LDDirectory;
typedef struct {
    char ip[48], label[104];
    uint32_t provider, online;
} LDPeer;
LDDirectory* ld_directory_open(void);
size_t ld_provider_local(uint32_t provider, char* ip, size_t capacity);
size_t ld_directory_read(LDDirectory*, LDPeer*, size_t);
void ld_directory_close(LDDirectory*);
typedef struct LDLan LDLan;
typedef struct {
    uint32_t ip, alias, platform, flags;
} LDNearby;
LDLan* ld_lan_open(void);
size_t ld_lan_read(LDLan*, LDNearby* out, size_t capacity);
void ld_lan_close(LDLan*);
typedef struct LDResponder LDResponder;
LDResponder* ld_responder_open(const char* local, const char* peer, uint32_t visible);
uint32_t ld_responder_poll(LDResponder*, const LDVault*, uint32_t platform, uint32_t alias, uint32_t flags,
                           uint32_t publish);
void ld_responder_close(LDResponder*);
// Poll the Luma discovery service only for devices already in the list.
// A response indicates availability. It never authenticates a session.
typedef struct LDHeartbeat LDHeartbeat;
typedef struct {
    char ip[64];
    uint32_t state, platform, flags;
} LDHeartbeatEntry;
enum { LD_UNANSWERED = 0, LD_CHECKING = 1, LD_RESPONDING = 2 };
LDHeartbeat* ld_heartbeat_open(void);
void ld_heartbeat_poll(LDHeartbeat*, LDHeartbeatEntry* entries, size_t count);
void ld_heartbeat_close(LDHeartbeat*);
typedef struct LDPresence LDPresence;
LDPresence* ld_presence_open(const LDVault*);
uint32_t ld_presence_poll(LDPresence*);
void ld_presence_close(LDPresence*);
uint32_t ld_vault_system(const LDVault*, uint32_t index);
typedef struct {
    uint32_t kind, serial;
    const uint8_t* data;
    size_t len;
    void* private_data;
} LDCopy;
int ld_file_read(LDSession*, LDCopy*);
void ld_file_result(LDSession*, uint32_t serial, uint32_t written);
typedef struct {
    uint32_t platform, max_edge, fps, mbps, codec, flags;
} LDConfig;
typedef struct {
    uint32_t kind;
    LDConfig config;
    char text[320];
} LDEvent;
typedef struct {
    uint32_t kind;
    int32_t x, y;
} LDInput;
// Local snapshot tokens and half-open pixel bounds, never supplied by a
// peer. A missing/mismatched token requires a complete texture upload.
typedef struct {
    uint64_t base, current;
    uint32_t left, top, right, bottom;
} LDUpload;
typedef struct {
    const uint8_t* data;
    size_t len;
    uint32_t width, height, codec, key;
    LDInput input;
    // Epoch at dequeue. Check again under the native target lock before injection.
    uint32_t input_revision;
    void* private_data;
    LDUpload upload;
} LDMedia;
typedef struct {
    uint32_t rtt_ms, fps, kbps, target_kbps, dropped, transport, pending, window, blocked_ms, gap_ms;
    uint32_t silence_ms, recovering, attempt, replayed, expired, modern, rejoins;
    uint32_t viewer_fps, viewer_generated, viewer_decoded, viewer_work_us;
    uint32_t path_rtt_ms;    // QUIC transport RTT, independent of the ordered media stream
    uint32_t netbird;        // 0 unavailable, 1 NetBird P2P, 2 NetBird relayed
    uint32_t rgb_fps;        // Native ordered lossless pictures only
    uint32_t first_percent;  // 1..99 while transferring a large initial image
    uint32_t detail_version; // negotiated native detail support, independent of actual RGB FPS
    uint32_t route;  // 0 original, 1 LAN, 2 direct overlay, 3 public UDP P2P, 4 TCP fallback, 5 overlay relay
    uint32_t routes; // usable paths including the original, 0 if not negotiated
    uint32_t switches, origin_rtt_us, route_rtt_us; // 0 RTT means no sample
} LDStats;
typedef struct {
    uint32_t tcp, tls, pages, verified, denied, offers, busy;
} LDWebStats;

// All strings are UTF-8. Addresses are IP literals, optionally with :port.
// The port argument is local. A client can use zero to request an
// ephemeral source without a reverse listener. Hosts require a fixed port.
// ld_stop is nonblocking. Stop both native media workers before ld_free.
size_t ld_addresses(char* buffer, size_t capacity);
uint32_t ld_pin(void);
LDSession* ld_start(uint32_t host, const char* peer, uint32_t port, const char* pin, LDConfig config);
LDSession* ld_connect(uint32_t host, const char* peer, uint32_t port, const char* credential, LDConfig config,
                      const LDVault*, uint32_t method);
LDSession* ld_connect_bound(uint32_t host, const char* peer, uint32_t port, const char* credential,
                            LDConfig config, const LDVault*, uint32_t method, const char* local);
// Same initial destination and binding as ld_connect_bound. Viewers prefer
// low-latency UDP by default. LD_UDP_ONLY and LD_TCP_ONLY are exclusive.
LDSession* ld_connect_preferred(uint32_t host, const char* peer, uint32_t port, const char* credential,
                                LDConfig config, const LDVault*, uint32_t method, const char* local);
// Publish a committed host vault without restarting native listeners. A
// return of 1 acknowledges delivery, not a successful HTTPS bind.
uint32_t ld_refresh_access(LDSession*, const LDVault*);
// Atomically reserve an idle host for replacement. 1 permanently closes
// admission on this handle: immediately stop and rebuild it. 0 changes nothing.
uint32_t ld_prepare_rebind(LDSession*);
LDVault* ld_vault_open(const uint8_t*, size_t);
LDVault* ld_vault_clone(const LDVault*);
void ld_vault_free(LDVault*);
uint32_t ld_vault_flags(const LDVault*);
size_t ld_vault_encode(const LDVault*, uint8_t*, size_t);
int ld_vault_configure(LDVault*, uint32_t flags, const char* newPassword);
size_t ld_vault_label(const LDVault*, uint32_t index, uint8_t*, size_t);
size_t ld_vault_peer(const LDVault*, uint32_t index, uint8_t*, size_t);
int ld_vault_remove(LDVault*, uint32_t index);
int ld_vault_enroll(LDSession*, LDVault*);
void ld_grant(LDSession*);
int ld_audio_send(LDSession*, uint32_t seq, const uint8_t*, size_t);
size_t ld_audio_read(LDSession*, uint32_t prime, uint32_t* seq, uint8_t*, size_t);
int ld_copy_send(LDSession*, uint32_t kind, const uint8_t*, size_t);
int ld_copy_read(LDSession*, LDCopy*);
void ld_copy_free(LDCopy*);
enum { LD_COPY_IDLE = 0, LD_COPY_SENDING = 1, LD_COPY_WRITTEN = 2, LD_COPY_UNCONFIRMED = 3 };
void ld_copy_result(LDSession*, uint32_t serial, uint32_t ok);
typedef struct {
    uint32_t sent, received;
} LDCopyCounts;
LDCopyCounts ld_copy_counts(LDSession*);
uint32_t ld_copy_status(LDSession*);
void ld_copy_preparing(LDSession*, uint32_t busy);
uint32_t ld_copy_epoch(LDSession*);
void ld_approve(LDSession* session);
int ld_poll(LDSession* session, LDEvent* event);
int ld_receive(LDSession* session, LDMedia* media, uint32_t wait_ms);
int ld_receive_video(LDSession* session, LDMedia* media, uint32_t wait_ms, uint32_t smooth);
void ld_release(LDMedia* media);
void ld_input(LDSession* session, LDInput input);
// A native clipboard sequence is local to this process, never sent over the wire.
void ld_input_at_copy(LDSession*, LDInput, uint32_t sequence);
void ld_copy_observed(LDSession*, uint32_t sequence, uint32_t offered);
void ld_copy_mirrored(LDSession*, uint32_t previous, uint32_t sequence);
// Before encoding: 0 skip this frame, 1 normal, 2 force an IDR.
uint32_t ld_wants_frame(LDSession* session);
int ld_video(LDSession* session, const uint8_t* data, size_t len, uint32_t width, uint32_t height,
             uint32_t codec, uint32_t key);
int ld_rgb(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t);
// The native encoder must be idle. On success the first following compressed
// video frame must still be an IDR, even after a transport recovery.
int ld_rgb_first(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t);
// The optional publication gate runs synchronously on the capture caller,
// only if there is a verified RGB patch. It must not reenter the RGB encoder.
int ld_rgb_ordered(LDSession*, const uint8_t*, size_t, uint32_t, uint32_t, int (*ready)(void*), void*);
void ld_still(LDSession*, const uint8_t* pixels, size_t stride, uint32_t width, uint32_t height);
void ld_request_key(LDSession* session);
// An aggregate sample per second, separated into decoded, displayed and generated.
void ld_presentation(LDSession*, uint32_t kind, uint32_t elapsed_us);
LDStats ld_stats(LDSession* session);
LDWebStats ld_web_stats(LDSession* session);
void ld_stop(LDSession* session);
void ld_free(LDSession* session);
#ifdef __cplusplus
}
#endif
