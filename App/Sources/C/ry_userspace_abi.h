#ifndef RY_USERSPACE_ABI_H
#define RY_USERSPACE_ABI_H

/* Shared ABI between the host C engine and the freestanding arm64 Mach-O
 * guest desktop process.  Pure integer C so the same header compiles both
 * under clang --target=aarch64-apple-ios17.0 (guest) and x86_64 host. */

/* SVC numbers in x16; all other calls not listed here trap with exact PC. */
#define RY_US_SVC_EXIT       1u
#define RY_US_SVC_WRITE      0x52595901u
#define RY_US_SVC_FB         0x52595902u
#define RY_US_SVC_VFS_READ   0x52595903u
#define RY_US_SVC_VFS_WRITE  0x52595904u
#define RY_US_SVC_BRIDGE     0x52595905u

/* Guest userspace desktop extensions. */
#define RY_US_SVC_FB_RECT    0x52595910u /* x0=x x1=y x2=w x3=h x4=0xRRGGBBAA */
#define RY_US_SVC_FB_BLIT    0x52595911u /* x0=x x1=y x2=w x3=h x4=srcVA(RGBA) */
#define RY_US_SVC_INPUT      0x52595912u /* ret x0=(type<<32)|(x<<16)|y ; x1=id */
#define RY_US_SVC_LAUNCH     0x52595913u /* x0=app index */
#define RY_US_SVC_HOME       0x52595914u /* x0=0 minimize 1 kill 2 stop 3 host */
#define RY_US_SVC_YIELD      0x52595915u /* cooperative scheduler yield */
#define RY_US_SVC_TIME       0x52595916u /* ret x0 = monotonic milliseconds */

/* POSIX-like rootfs syscalls (guest EL0 -> ry_rootfs -> Documents/rootfs).
 * Paths are NUL-terminated guest buffers; negative return values are -1. */
#define RY_US_SVC_OPEN       0x52595920u /* x0=pathVA x1=len x2=flags -> x0=fd */
#define RY_US_SVC_CLOSE      0x52595921u /* x0=fd */
#define RY_US_SVC_READ       0x52595922u /* x0=fd x1=bufVA x2=len -> x0=n */
#define RY_US_SVC_FWRITE     0x52595923u /* x0=fd x1=bufVA x2=len -> x0=n */
#define RY_US_SVC_STAT       0x52595924u /* x0=pathVA x1=len x2=RyUsStat* */
#define RY_US_SVC_MKDIR      0x52595925u /* x0=pathVA x1=len */
#define RY_US_SVC_UNLINK     0x52595926u /* x0=pathVA x1=len */
#define RY_US_SVC_LIST       0x52595927u /* x0=pathVA x1=len x2=RyUsDirent* x3=cap -> x0=n */
#define RY_US_SVC_GETCWD     0x52595928u /* x0=bufVA x1=cap -> x0=len */
#define RY_US_SVC_EXEC       0x52595929u /* x0=proc slot (0=SpringBoard desktop) */
#define RY_US_SVC_MOUNTINFO  0x5259592au /* x0=bufVA x1=cap -> x0=len */
#define RY_US_SVC_CHDIR      0x5259592bu /* x0=pathVA x1=len */
#define RY_US_SVC_DEVICE     0x5259592cu /* x0=bufVA x1=cap -> x0=len (iPad10 ID) */
/* launchd bootstrap / MachServices (matches com.apple.SpringBoard.plist):
 * CHECK_IN  x0=op x1=nameVA x2=len x3=flags -> x0=port (or -1)
 * LOOK_UP   x0=op x1=nameVA x2=len          -> x0=port (or -1 if hidden)
 * PUBLISH   x0=op                           -> x0=count of newly visible ports
 * HideUntilCheckIn services only become visible after SpringBoard calls
 * checkInPorts (PUBLISH), exactly like Apple's launchd bootstrap namespace. */
#define RY_US_SVC_BOOTSTRAP  0x5259592du
#define RY_BOOTSTRAP_CHECK_IN  0u
#define RY_BOOTSTRAP_LOOK_UP   1u
#define RY_BOOTSTRAP_PUBLISH   2u
#define RY_BOOT_HIDE_UNTIL_CHECK_IN 1u
#define RY_BOOT_RESET_AT_CLOSE      2u
#define RY_US_BOOTSTRAP_MAX  64u
#define RY_US_SVC_APP_INPUT  0x5259592eu /* x0=encoded event x1=id -> forward to foreground app */

/* open() flags (identical to RY_VFS_F_*) */
#define RY_O_RDONLY  1u
#define RY_O_WRONLY  2u
#define RY_O_RDWR    3u
#define RY_O_CREAT   4u
#define RY_O_APPEND  8u
#define RY_O_TRUNC   16u

typedef struct {
    unsigned long long size;
    unsigned long long mtime;
    unsigned int is_dir;
    unsigned int mode;
} RyUsStat;

typedef struct {
    char name[128];
    unsigned int is_dir;
    unsigned int reserved;
    unsigned long long size;
} RyUsDirent;

/* Touch event types returned by RY_US_SVC_INPUT. */
#define RY_TOUCH_DOWN  1u
#define RY_TOUCH_UP    2u
#define RY_TOUCH_MOVE  3u

/* Guest virtual address layout (inside the 12 GiB sparse address space). */
#define RY_US_INIT_BASE      0x0f000000ull
#define RY_US_INIT_STACK     0x0ff00000ull
#define RY_US_DESKTOP_BASE   0x10000000ull
#define RY_US_DESKTOP_STACK  0x1f000000ull
#define RY_US_APP_BASE       0x20000000ull
#define RY_US_APP_STACK      0x2f000000ull
#define RY_US_TABLE_VA       0x50000000ull
#define RY_US_ICON_BASE      0x50100000ull
#define RY_US_ICON_SIZE      64u
#define RY_US_MAX_APPS       32u
#define RY_FB_VA             0x300000000ull

#define RY_US_TABLE_MAGIC    0x52594454u  /* 'RYDT' */
#define RY_US_FLAG_INSTALLED 1u
#define RY_US_FLAG_STOCK     2u

/* Stock iPadOS app identities (apps[i].id when RY_US_FLAG_STOCK is set). */
#define RY_STOCK_SETTINGS    1u
#define RY_STOCK_FILES       2u
#define RY_STOCK_SAFARI      3u
#define RY_STOCK_NOTES       4u
#define RY_STOCK_CALCULATOR  5u
#define RY_STOCK_CLOCK       6u
#define RY_STOCK_CALENDAR    7u
#define RY_STOCK_PHOTOS      8u
#define RY_STOCK_CAMERA      9u
#define RY_STOCK_MUSIC       10u
#define RY_STOCK_APPSTORE    11u
#define RY_STOCK_HEALTH      12u
#define RY_STOCK_SILEO       13u
#define RY_STOCK_FINDER      14u
#define RY_STOCK_TERMINAL    15u

/* Metadata table at RY_US_TABLE_VA, icons at RY_US_ICON_BASE + i*64*64*4. */
typedef struct {
    unsigned int magic;
    unsigned int count;
    unsigned int active_app;   /* 0xFFFFFFFFu when no app is running */
    unsigned int reserved[5];
    struct {
        char         name[48];
        unsigned int color;    /* 0xRRGGBBAA */
        unsigned int flags;    /* bit0 = installed */
        unsigned int id;
        unsigned int icon;     /* 1 = icon RGBA present at RY_US_ICON_BASE + i*16K */
    } apps[RY_US_MAX_APPS];
} RyUsDesktopTable;

#endif
