/*
 * Host bridge dispatch with capability gating and graceful degradation.
 */
#include <stdint.h>
#include <string.h>

#include "ry_bridge.h"

void ry_bridge_init(RyBridge *b, uint32_t caps,
                    int (*dispatch)(void *ctx, const RyBridgeReq *req, RyBridgeResp *resp),
                    void *ctx) {
    memset(b, 0, sizeof(*b));
    b->caps = caps & RY_CAP_ALL;
    b->dispatch = dispatch;
    b->ctx = ctx;
}

uint32_t ry_bridge_effective_caps(RyBridge *b, uint32_t requested) {
    return requested & b->caps;
}

int ry_bridge_call(RyBridge *b, const RyBridgeReq *req, RyBridgeResp *resp) {
    if (!b || !req || !resp) return RY_BR_ERR_BADREQ;
    memset(resp, 0, sizeof(*resp));
    resp->granted = b->caps;
    b->calls++;

    if (req->op == 0 || !req->cap || (req->cap & (req->cap - 1)) != 0)
        return RY_BR_ERR_BADREQ;            /* exactly one capability bit required */

    if ((req->cap & b->caps) == 0) {
        b->denied++;
        resp->result = RY_BR_ERR_UNAVAILABLE;
        return RY_BR_ERR_UNAVAILABLE;
    }
    if (!b->dispatch) {
        resp->result = RY_BR_ERR_HOST;
        return RY_BR_ERR_HOST;
    }
    int rc = b->dispatch(b->ctx, req, resp);
    resp->result = rc;
    return rc;
}

const char *ry_bridge_cap_name(uint32_t cap) {
    switch (cap) {
    case RY_CAP_NETWORK:   return "network";
    case RY_CAP_CAMERA:    return "camera";
    case RY_CAP_AUDIO_IN:  return "microphone";
    case RY_CAP_AUDIO_OUT: return "audio-output";
    case RY_CAP_VIDEO_OUT: return "video-output";
    default:               return "unknown";
    }
}

const char *ry_bridge_op_name(uint32_t op) {
    switch (op) {
    case RY_BR_SOCKET_CONNECT: return "socket.connect";
    case RY_BR_SOCKET_SEND:    return "socket.send";
    case RY_BR_SOCKET_RECV:    return "socket.recv";
    case RY_BR_SOCKET_CLOSE:   return "socket.close";
    case RY_BR_CAMERA_START:   return "camera.start";
    case RY_BR_CAMERA_FRAME:   return "camera.frame";
    case RY_BR_CAMERA_STOP:    return "camera.stop";
    case RY_BR_AUDIO_OPEN:     return "audio.open";
    case RY_BR_AUDIO_WRITE:    return "audio.write";
    case RY_BR_AUDIO_CLOSE:    return "audio.close";
    case RY_BR_VIDEO_PLAY:     return "video.play";
    case RY_BR_VIDEO_STOP:     return "video.stop";
    default:                   return "unknown";
    }
}
