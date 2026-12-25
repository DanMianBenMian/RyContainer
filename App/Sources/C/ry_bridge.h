#ifndef RY_BRIDGE_H
#define RY_BRIDGE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* RyContainer host bridge.
 *
 * Guest apps may ask for network, camera and audio/video playback. The sandboxed
 * host app owns those hardware/OS resources, so the minimal host forwards
 * capability requests across a small synchronous door:
 *
 *   guest / minimal host  ->  ry_bridge_call()  ->  Swift RyHostBridge
 *
 * Every request carries its required capability. If the host does not expose it,
 * the bridge refuses without calling the host and reports which capabilities
 * remain available so the caller can degrade gracefully (offline mode, static
 * camera placeholder, silent playback, etc.).
 */

enum {
    RY_CAP_NETWORK    = 1u << 0,   /* bridged TCP/UDP sockets via host Network.framework */
    RY_CAP_CAMERA     = 1u << 1,   /* host AVCaptureSession frame stream */
    RY_CAP_AUDIO_IN   = 1u << 2,   /* host microphone capture */
    RY_CAP_AUDIO_OUT  = 1u << 3,   /* host AVAudioEngine playback */
    RY_CAP_VIDEO_OUT  = 1u << 4,   /* host AVPlayer video playback */
    RY_CAP_ALL        = 0x1fu
};

enum {
    RY_BR_SOCKET_CONNECT = 1,
    RY_BR_SOCKET_SEND,
    RY_BR_SOCKET_RECV,
    RY_BR_SOCKET_CLOSE,
    RY_BR_CAMERA_START,
    RY_BR_CAMERA_FRAME,
    RY_BR_CAMERA_STOP,
    RY_BR_AUDIO_OPEN,
    RY_BR_AUDIO_WRITE,
    RY_BR_AUDIO_CLOSE,
    RY_BR_VIDEO_PLAY,
    RY_BR_VIDEO_STOP,
};

enum {
    RY_BR_OK = 0,
    RY_BR_ERR_UNAVAILABLE = -1,   /* capability not exposed by host */
    RY_BR_ERR_BADREQ = -2,
    RY_BR_ERR_HOST = -3,
    RY_BR_ERR_NOMEM = -4,
};

typedef struct {
    uint32_t op;          /* RY_BR_* */
    uint32_t cap;         /* required RY_CAP_* bit(s) */
    uint32_t handle;      /* host-assigned handle for stream/socket */
    uint64_t arg0;        /* op-specific: pointer/address or length */
    uint64_t arg1;        /* op-specific: length/format */
    uint32_t flags;
} RyBridgeReq;

typedef struct {
    int32_t  result;      /* RY_BR_OK or negative */
    uint32_t handle;      /* newly allocated handle, if any */
    uint64_t value;       /* bytes transferred / frame timestamp / status */
    uint32_t granted;     /* capabilities host actually supports */
} RyBridgeResp;

typedef struct {
    uint32_t caps;        /* bitmask of RY_CAP_* exposed by this host */
    int (*dispatch)(void *ctx, const RyBridgeReq *req, RyBridgeResp *resp);
    void *ctx;
    uint32_t calls;
    uint32_t denied;
} RyBridge;

void ry_bridge_init(RyBridge *b, uint32_t caps,
                    int (*dispatch)(void *ctx, const RyBridgeReq *req, RyBridgeResp *resp),
                    void *ctx);
int  ry_bridge_call(RyBridge *b, const RyBridgeReq *req, RyBridgeResp *resp);
uint32_t ry_bridge_effective_caps(RyBridge *b, uint32_t requested);
const char *ry_bridge_cap_name(uint32_t cap);
const char *ry_bridge_op_name(uint32_t op);

#ifdef __cplusplus
}
#endif
#endif
