/* Local regression for RyContainer GuestData VFS + host bridge. */
#include <stdint.h>
#include <stddef.h>

void *memcpy(void*d,const void*s,size_t n){uint8_t*a=d;const uint8_t*b=s;for(size_t i=0;i<n;i++)a[i]=b[i];return d;}
void *memset(void*d,int c,size_t n){uint8_t*p=d;for(size_t i=0;i<n;i++)p[i]=(uint8_t)c;return d;}
int memcmp(const void*a,const void*b,size_t n){const uint8_t*x=a,*y=b;for(size_t i=0;i<n;i++)if(x[i]!=y[i])return (int)x[i]-(int)y[i];return 0;}
int strcmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return (int)(unsigned char)*a-(unsigned char)*b;}
int strncmp(const char*a,const char*b,size_t n){for(size_t i=0;i<n;i++){if(a[i]!=b[i])return (int)(unsigned char)a[i]-(unsigned char)b[i];if(!a[i])return 0;}return 0;}
size_t strlen(const char*s){size_t n=0;while(s[n])n++;return n;}
char*strchr(const char*s,int c){while(*s){if(*s==(char)c)return(char*)s;s++;}return c==0?(char*)s:0;}
void __chkstk(void){}
int snprintf(char*out,size_t cap,const char*fmt,...){
    /* only "%s/%s" and "%s/%s/%s" are used by ry_vfs.c */
    (void)fmt;
    out[0]=0;
    return (int)cap;
}

typedef void* HANDLE;
extern HANDLE GetStdHandle(int);
extern int WriteFile(HANDLE,const void*,unsigned long,unsigned long*,void*);
static HANDLE g_out;
static void puts_(const char*s){unsigned long n=0;WriteFile(g_out,s,(unsigned long)strlen(s),&n,0);}
static void putc_(char c){unsigned long n=0;WriteFile(g_out,&c,1,&n,0);}
static void dec(long long v){char b[24];int i=24;b[--i]=0;unsigned long long u=(unsigned long long)v;if(!u)b[--i]='0';while(u){b[--i]='0'+u%10;u/=10;}puts_(b+i);}

#include "../App/Sources/C/ry_vfs.h"
#include "../App/Sources/C/ry_bridge.h"

static int fails;
static void check(int cond, const char *name) {
    puts_(cond ? "PASS " : "FAIL "); puts_(name); putc_('\n');
    if (!cond) fails++;
}

static int mock_dispatch(void *ctx, const RyBridgeReq *req, RyBridgeResp *resp) {
    (void)ctx;
    if (req->op == RY_BR_SOCKET_CONNECT) { resp->handle = 7; return RY_BR_OK; }
    if (req->op == RY_BR_SOCKET_SEND) { resp->value = req->arg1; return RY_BR_OK; }
    if (req->op == RY_BR_VIDEO_PLAY) { resp->handle = 9; return RY_BR_OK; }
    return RY_BR_ERR_HOST;
}

int main(void) {
    g_out = GetStdHandle(-11);
    puts_("=== RyContainer VFS + Bridge regression ===\n");

    char safe[256];
    check(ry_vfs_normalize("/a//b/c", safe, sizeof(safe)) == RY_VFS_OK && strcmp(safe, "a/b/c") == 0,
          "normalize collapse slashes");
    check(ry_vfs_normalize("../secret", safe, sizeof(safe)) == RY_VFS_ERR_PATH, "reject .. escape");
    check(ry_vfs_normalize("App/../x", safe, sizeof(safe)) == RY_VFS_ERR_PATH, "reject embedded ..");
    check(ry_vfs_normalize("App/com.demo/a.txt", safe, sizeof(safe)) == RY_VFS_OK &&
          strcmp(safe, "App/com.demo/a.txt") == 0, "accept normal path");

    RyVfsHost host;
    ry_vfs_mem_init(&host);
    RyVfs v;
    ry_vfs_init(&v, &host, "Documents/GuestData");
    check(ry_vfs_mount(&v) == RY_VFS_OK, "mount creates System/App/Library");
    RyVfsEntry list[32];
    int n = ry_vfs_list(&v, "", list, 32);
    check(n == 3, "root has 3 directories");
    check(ry_vfs_app_ensure(&v, "com.demo.app1") == RY_VFS_OK, "ensure app data sandbox");

    const char *msg = "guest-app-state-v1";
    check(ry_vfs_write_file(&v, "App/com.demo.app1/Documents/state.dat", msg, strlen(msg)) == RY_VFS_OK,
          "write app state");
    char buf[64]; uint64_t got = 0;
    check(ry_vfs_read_file(&v, "App/com.demo.app1/Documents/state.dat", buf, sizeof(buf), &got) == RY_VFS_OK &&
          got == strlen(msg) && memcmp(buf, msg, got) == 0, "read back app state");
    RyVfsStat st;
    check(ry_vfs_stat(&v, "App/com.demo.app1/Documents/state.dat", &st) == RY_VFS_OK && st.size == strlen(msg),
          "stat app state");

    check(ry_vfs_app_remove(&v, "com.demo.app1") == RY_VFS_OK, "remove app data");
    check(ry_vfs_stat(&v, "App/com.demo.app1/Documents/state.dat", &st) == RY_VFS_ERR_NOENT,
          "app state gone after remove");
    ry_vfs_shutdown(&v);
    ry_vfs_mem_shutdown(&host);

    RyBridge b;
    ry_bridge_init(&b, RY_CAP_NETWORK | RY_CAP_VIDEO_OUT, mock_dispatch, 0);
    RyBridgeReq req; RyBridgeResp resp;
    memset(&req, 0, sizeof(req));
    req.op = RY_BR_SOCKET_CONNECT; req.cap = RY_CAP_NETWORK; req.arg0 = 0x1000;
    check(ry_bridge_call(&b, &req, &resp) == RY_BR_OK && resp.handle == 7, "network bridge connect");
    req.op = RY_BR_CAMERA_START; req.cap = RY_CAP_CAMERA;
    check(ry_bridge_call(&b, &req, &resp) == RY_BR_ERR_UNAVAILABLE &&
          (resp.granted & RY_CAP_CAMERA) == 0, "camera degrades cleanly");
    req.op = RY_BR_VIDEO_PLAY; req.cap = RY_CAP_VIDEO_OUT;
    check(ry_bridge_call(&b, &req, &resp) == RY_BR_OK && resp.handle == 9, "video playback bridge");
    check(b.calls == 3 && b.denied == 1, "bridge counters");
    check(ry_bridge_effective_caps(&b, RY_CAP_ALL) == (RY_CAP_NETWORK | RY_CAP_VIDEO_OUT),
          "effective caps mask");
    check(strcmp(ry_bridge_cap_name(RY_CAP_CAMERA), "camera") == 0, "cap name");
    check(strcmp(ry_bridge_op_name(RY_BR_SOCKET_SEND), "socket.send") == 0, "op name");

    puts_("\n=== RESULT failures="); dec(fails); putc_('\n');
    return fails ? 1 : 0;
}
