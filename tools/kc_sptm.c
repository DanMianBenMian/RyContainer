/* Local XNU SPTM handoff boot debugger.
 * Feeds the real iBoot -> XNU 27 handoff contract:
 *   x0 = 0 (boot CPU)
 *   x1 = boot_args PA (1152 bytes, deviceTreeP / commandLine)
 *   x2 = SPTM handoff PA (magic 0xd00f000000000000, versioned table at +0x1a0)
 * so the kernel gets past the 0x3f9458c wfe spin and enters arm_init().
 */
#include <stdint.h>
#include <stddef.h>

void *memcpy(void*d,const void*s,size_t n){uint8_t*a=d;const uint8_t*b=s;for(size_t i=0;i<n;i++)a[i]=b[i];return d;}
void *memset(void*d,int c,size_t n){uint8_t*p=d;for(size_t i=0;i<n;i++)p[i]=(uint8_t)c;return d;}
int memcmp(const void*a,const void*b,size_t n){const uint8_t*x=a,*y=b;for(size_t i=0;i<n;i++)if(x[i]!=y[i])return (int)x[i]-(int)y[i];return 0;}
int strcmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return (int)(unsigned char)*a-(unsigned char)*b;}
int strncmp(const char*a,const char*b,size_t n){for(size_t i=0;i<n;i++){if(a[i]!=b[i])return (int)a[i]-(int)b[i];if(!a[i])return 0;}return 0;}
size_t strlen(const char*s){size_t n=0;while(s[n])n++;return n;}
char*strncpy(char*d,const char*s,size_t n){size_t i=0;for(;i<n&&s[i];i++)d[i]=s[i];for(;i<n;i++)d[i]=0;return d;}
char*strstr(const char*h,const char*n){if(!*n)return(char*)h;for(;*h;h++){const char*a=h,*b=n;while(*a&&*b&&*a==*b){a++;b++;}if(!*b)return(char*)h;}return 0;}
static uint8_t g_heap[64*1024*1024];static size_t ho=0;
void*calloc(size_t n,size_t s){size_t t=n*s;void*p=g_heap+ho;ho=(ho+t+15)&~15;if(ho>sizeof(g_heap))return 0;memset(p,0,t);return p;}
void*malloc(size_t n){return calloc(n,1);}void free(void*p){(void)p;}
double ldexp(double x,int n){double r=1;if(n>0)for(int i=0;i<n;i++)r*=2;else for(int i=0;i<n;i++)r*=.5;return x*r;}
int _fltused=0;int isnan(double x){return x!=x;}

typedef void* HANDLE;
extern HANDLE GetStdHandle(int);
extern int WriteFile(HANDLE,const void*,unsigned long,unsigned long*,void*);
static HANDLE g_out;
static void puts_(const char*s){unsigned long n=0;WriteFile(g_out,s,(unsigned long)strlen(s),&n,0);}
static void putc_(char c){unsigned long n=0;WriteFile(g_out,&c,1,0,0);}
static void hex64(uint64_t v){const char*H="0123456789abcdef";char b[19];b[0]='0';b[1]='x';for(int i=0;i<16;i++)b[2+i]=H[(v>>(60-4*i))&0xf];b[18]=0;puts_(b);}
static void hex32(uint32_t v){hex64(v);}
static void dec(long long v){char b[24];int i=24;b[--i]=0;unsigned long long u=(unsigned long long)v;if(!u)b[--i]='0';while(u){b[--i]='0'+u%10;u/=10;}puts_(b+i);}
static void st64(uint8_t*p,uint64_t v){for(int i=0;i<8;i++)p[i]=(uint8_t)(v>>(8*i));}
static void st32(uint8_t*p,uint32_t v){for(int i=0;i<4;i++)p[i]=(uint8_t)(v>>(8*i));}
static void st16(uint8_t*p,uint16_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}

extern uint8_t kc_start[];extern uint8_t kc_end[];
#include "../App/Sources/C/ry_interp.h"
#include "../App/Sources/C/ry_macho.h"
#include "../App/Sources/C/ry_framebuffer.h"
#include "../App/Sources/C/ry_dart.h"
#include "../App/Sources/C/ry_devices.h"
#include "../App/Sources/C/ry_sptm.h"
#include "dtree_blob.h"

static uint8_t g_ram[1536*1024*1024];
static void cstr_at(uint64_t va) {
    if (va < 0x1000 || va + 1 >= sizeof(g_ram)) { puts_("(bad)"); return; }
    const uint8_t *p = g_ram + va;
    for (int i = 0; i < 160 && p[i]; i++) putc_((char)p[i]);
}
#ifndef MAXI
#define MAXI 50000000
#endif
static int uart_lines;
static void uart_sink(char ch){if(ch=='\n'){uart_lines++;putc_('\n');}else if(ch>=32&&ch<127)putc_(ch);}

/* Physical layout inside the 1.5 GiB flat interpreter RAM. */
#define HANDOFF_PA   0x10000000ull
#define BOOTARGS_PA  0x10001000ull
#define DTREE_PA     0x10004000ull
#define APERTURE_PA  0x10030000ull
#define FRAMEMAP_PA  0x10040000ull
#define PGTABLE_PA   0x10050000ull
#define FRAMETYPE_PA 0x10060000ull
#define AVAIL_START  0x11000000ull
#define RAM_END      0x60000000ull
#define KERN_VA_BASE 0x400000ull

static void setup_handoff(void) {
    uint8_t *h = g_ram + HANDOFF_PA;
    memset(h, 0, 0x4000);
    /* SPTM handoff magic; wrong value -> wfe spin at 0x3f9458c. */
    st64(h + 0x00, 0xd00f000000000000ull);
    st64(h + 0x18, AVAIL_START);              /* avail_start -> early allocator */
    st64(h + 0x350, 0x10ull);                 /* ARM_LARGE_MEMORY build flag */

    uint8_t *t = h + 0x1a0;                   /* versioned table copied by 0x3f967ac */
    st32(t + 0x000, 1);                       /* version 1: minimal field set */
    st64(t + 0x008, APERTURE_PA);             /* -> u32 region count */
    st64(t + 0x010, APERTURE_PA + 0x10);      /* -> region entries */
    st64(t + 0x018, KERN_VA_BASE);            /* framemap low */
    st64(t + 0x020, RAM_END);                 /* framemap high */
    st64(t + 0x028, FRAMEMAP_PA);             /* framemap base (VA here = PA) */
    st64(t + 0x038, PGTABLE_PA);              /* page table root */
    st64(t + 0x048, FRAMETYPE_PA);            /* frame type descriptors */

    /* Physical aperture: one linear region covering all RAM. */
    uint8_t *ap = g_ram + APERTURE_PA;
    st32(ap + 0, 1);
    st64(ap + 0x10, KERN_VA_BASE);            /* base PA */
    st64(ap + 0x18, KERN_VA_BASE);            /* delta to VA (identity) */
    st32(ap + 0x20, (uint32_t)((RAM_END - KERN_VA_BASE) >> 14)); /* 16K pages */

    /* Flat frame map + frame type descriptors: all zero (untyped). */
    memset(g_ram + FRAMEMAP_PA, 0, 0x10000);
    memset(g_ram + FRAMETYPE_PA, 0, 0x10000);
    memset(g_ram + PGTABLE_PA, 0, 0x10000);

    /* boot_args (1152 bytes). */
    uint8_t *ba = g_ram + BOOTARGS_PA;
    memset(ba, 0, 0x480);
    st16(ba + 0x00, 1);                       /* revision */
    st16(ba + 0x02, 2);                       /* version */
    st64(ba + 0x08, KERN_VA_BASE);            /* virtBase */
    st64(ba + 0x10, KERN_VA_BASE);            /* physBase */
    st64(ba + 0x18, RAM_END - KERN_VA_BASE);  /* memSize */
    st64(ba + 0x20, AVAIL_START);             /* topOfKernelData */
    st32(ba + 0x58, 0);                       /* machineType */
    st64(ba + 0x60, DTREE_PA);                /* deviceTreeP (VA) */
    st32(ba + 0x68, (uint32_t)sizeof(g_dtree_blob));
#ifndef CMD_VARIANT
#define CMD_VARIANT 0
#endif
#if CMD_VARIANT == 0
    const char *cmd = "-v debug=0x8 serial=3 cluster_power=0 wdt=-1";
#elif CMD_VARIANT == 1
    const char *cmd = "-v debug=0x8 cluster_power=0 wdt=-1";
#elif CMD_VARIANT == 2
    const char *cmd = "-v debug=0x8 serial=0 cluster_power=0 wdt=-1";
#elif CMD_VARIANT == 3
    const char *cmd = "-v";
#else
    const char *cmd = "";
#endif
    size_t cl = strlen(cmd);
    memcpy(ba + 0x6c, cmd, cl);
    ba[0x6c + cl] = 0;
    st64(ba + 0x478, RAM_END - KERN_VA_BASE); /* memSizeActual */

    /* Real Apple DeviceTree from the 27b2 IPSW. */
    memcpy(g_ram + DTREE_PA, g_dtree_blob, sizeof(g_dtree_blob));
}

int main(void){
    g_out=GetStdHandle(-11);
    uint64_t klen=(uint64_t)(kc_end-kc_start),entry=0;MachoInfo info;
    puts_("=== kernel SPTM boot ===\nkc=");dec(klen);putc_('\n');
    int rc=macho_load_kernel(kc_start,klen,g_ram,sizeof(g_ram),0,&entry,&info);
    puts_("load rc=");dec(rc);puts_(" segs=");dec(info.segments);puts_(" fileset=");dec(info.fileset);putc_('\n');
    if(rc)return 1;
    setup_handoff();

    RyInterp in;memset(&in,0,sizeof(in));
    in.mem=g_ram;in.mem_size=sizeof(g_ram);
    ry_interp_reset(&in,entry);
    in.cpu.el=1;in.uart_byte=uart_sink;in.pc_sample_every=262144;
    in.cpu.x[0]=0;
    in.cpu.x[1]=BOOTARGS_PA;
    in.cpu.x[2]=HANDOFF_PA;
    ry_sptm_install(&in, 0x10070000ull);
    puts_("entry=");hex64(entry);puts_(" x1=");hex64(BOOTARGS_PA);puts_(" x2=");hex64(HANDOFF_PA);putc_('\n');

    uint64_t lastpc=0; int same=0;
    int run=0;
#ifdef WATCH_VA
    uint32_t *wp = (uint32_t *)(g_ram + WATCH_VA);
    uint32_t orig = *wp;
    uint64_t ring[24]; int rpos = 0, rcnt = 0;
    puts_("watch va=");hex64(WATCH_VA);puts_(" orig=");hex32(orig);putc_('\n');
#endif
#ifdef WATCH_SP
    uint64_t prev_sp = in.cpu.sp;
    int sp_reports = 0;
    puts_("watch sp init=");hex64(prev_sp);putc_('\n');
#endif
#ifdef WATCH_CONSOPS
    uint32_t last_cons = 0;
    uint64_t cring[32]; int cpos = 0, ccnt = 0;
    puts_("watch cons_ops_index\n");
#endif
#ifdef STACK_SNAP
    uint64_t next_snap = 250000;
#endif
#ifdef TRACE_ASSERT
    int assert_reports = 0, cons_reports = 0;
    uint64_t aring[24]; int apos = 0, acnt = 0;
#endif
    while(in.insns<MAXI){
        if(in.cpu.pc==lastpc){ if(++same==20000){ puts_("\nSPIN at pc=");hex64(in.cpu.pc);
            puts_(" insns=");dec(in.insns);putc_('\n'); break; } }
        else { same=0; lastpc=in.cpu.pc; }
#ifdef STACK_SNAP
        if (in.insns >= next_snap) {
            puts_("\n-- SNAP insns=");dec(in.insns);puts_(" pc=");hex64(in.cpu.pc);
            puts_(" sp=");hex64(in.cpu.sp);puts_(" lr=");hex64(in.cpu.x[30]);putc_('\n');
            for (int k = 0; k < 12; k++) {
                uint64_t a = in.cpu.sp + k * 8;
                if (a + 8 > sizeof(g_ram)) break;
                uint64_t v = 0; const uint8_t *p = g_ram + a;
                for (int j = 0; j < 8; j++) v |= (uint64_t)p[j] << (8 * j);
                puts_("   [sp+");dec(k * 8);puts_("]=");hex64(v);putc_('\n');
            }
            puts_("  frame chain:\n");
            uint64_t fp = in.cpu.x[29];
            for (int k = 0; k < 16 && fp >= 0x1000 && fp + 16 <= sizeof(g_ram); k++) {
                uint64_t v[2];
                for (int j = 0; j < 2; j++) {
                    v[j] = 0; const uint8_t *p = g_ram + fp + j * 8;
                    for (int b = 0; b < 8; b++) v[j] |= (uint64_t)p[b] << (8 * b);
                }
                puts_("   fp=");hex64(fp);puts_(" lr=");hex64(v[1]);putc_('\n');
                fp = v[0];
            }
            next_snap += 250000;
        }
#endif
#ifdef WATCH_CONSOPS
        cring[cpos] = in.cpu.pc; cpos = (cpos + 1) % 32; if (ccnt < 32) ccnt++;
        uint32_t now_cons = *(uint32_t*)(g_ram + 0xfc8a10);
        if (now_cons != last_cons) {
            puts_("  cons_ops=");hex32(last_cons);puts_(" -> ");hex32(now_cons);
            puts_(" at insns=");dec(in.insns);puts_(" pc=");hex64(in.cpu.pc);
            puts_(" x0=");hex64(in.cpu.x[0]);puts_(" x1=");hex64(in.cpu.x[1]);putc_('\n');
            puts_("  recent:\n");
            for (int i = 0; i < ccnt; i++) {
                puts_("   ");hex64(cring[(cpos - ccnt + i + 32) % 32]);putc_('\n');
            }
            last_cons = now_cons;
        }
#endif
#ifdef TRACE_ASSERT
        aring[apos] = in.cpu.pc; apos = (apos + 1) % 24; if (acnt < 24) acnt++;
        if (cons_reports < 3 && (in.cpu.pc == 0x387a324ull || in.cpu.pc == 0x387a3e4ull ||
                                 in.cpu.pc == 0x387a488ull)) {
            puts_("\n[cons_ops] insns=");dec(in.insns);
            puts_(" x8=");hex64(in.cpu.x[8]);
            puts_(" [0xfc8a10]=");hex64(*(uint64_t*)(g_ram + 0xfc8a10));
            puts_(" [sp]=");hex64(*(uint64_t*)(g_ram + in.cpu.sp));
            puts_(" [sp+8]=");hex64(*(uint64_t*)(g_ram + in.cpu.sp + 8));
            puts_(" [sp+16]=");hex64(*(uint64_t*)(g_ram + in.cpu.sp + 16));
            puts_("  file=");cstr_at(*(uint64_t*)(g_ram + in.cpu.sp + 8));
            puts_("\n  cons_ops[0]=");hex64(*(uint64_t*)(g_ram + 0xfc89f0));
            puts_(" [1]=");hex64(*(uint64_t*)(g_ram + 0xfc8a00));
            puts_(" [0xfc8a08]=");hex64(*(uint64_t*)(g_ram + 0xfc8a08));putc_('\n');
            cons_reports++;
        }
        if (assert_reports < 12 && (in.cpu.pc == 0x3f70644ull || in.cpu.pc == 0x3f70680ull ||
            in.cpu.pc == 0x374bd24ull)) {
            puts_("\n[assert] insns=");dec(in.insns);puts_(" pc=");hex64(in.cpu.pc);
            puts_(" x0=");hex64(in.cpu.x[0]);puts_(" x1=");hex64(in.cpu.x[1]);
            puts_(" x2=");hex64(in.cpu.x[2]);puts_(" x3=");hex64(in.cpu.x[3]);putc_('\n');
            puts_("  fmt=");cstr_at(in.cpu.x[0]);
            puts_("\n  a1=");cstr_at(in.cpu.x[1]);
            puts_("\n  a2=");cstr_at(in.cpu.x[2]);putc_('\n');
            if (assert_reports == 0) {
                puts_("  [0xfc8a80]=");hex64(*(uint64_t*)(g_ram + 0xfc8a80));
                puts_(" [0xfc8a90]=");hex64(*(uint64_t*)(g_ram + 0xfc8a90));
                puts_(" [0x42eec30]=");hex64(*(uint64_t*)(g_ram + 0x42eec30));
                puts_(" aprr_jit=");hex64(*(uint64_t*)(g_ram + 0x10031f8));putc_('\n');
                puts_("  recent:\n");
                for (int k = 0; k < acnt; k++) {
                    puts_("   ");hex64(aring[(apos - acnt + k + 24) % 24]);putc_('\n');
                }
                uint64_t fp = in.cpu.x[29];
                puts_("  frames:\n");
                for (int k = 0; k < 12 && fp >= 0x1000 && fp + 16 <= sizeof(g_ram); k++) {
                    uint64_t v[2];
                    for (int j = 0; j < 2; j++) {
                        v[j] = 0; const uint8_t *p = g_ram + fp + j * 8;
                        for (int b = 0; b < 8; b++) v[j] |= (uint64_t)p[b] << (8 * b);
                    }
                    puts_("   fp=");hex64(fp);puts_(" lr=");hex64(v[1]);putc_('\n');
                    fp = v[0];
                }
            }
            assert_reports++;
        }
#endif
#ifdef WATCH_SP
        if (in.cpu.sp != prev_sp && sp_reports < 20 &&
            (in.cpu.sp < 0x4300000ull || in.cpu.sp > 0x4320000ull)) {
            puts_("  SP CHANGE at ");dec(in.insns);puts_(" pc=");hex64(in.cpu.pc);
            puts_(" ");hex64(prev_sp);puts_(" -> ");hex64(in.cpu.sp);putc_('\n');
            sp_reports++;
        }
        prev_sp = in.cpu.sp;
#endif
#ifdef WATCH_VA
        ring[rpos] = in.cpu.pc; rpos = (rpos + 1) % 24; if (rcnt < 24) rcnt++;
        if (*wp != orig) {
            puts_("\n!!! WATCH CHANGED at insns=");dec(in.insns);
            puts_(" now=");hex32(*wp);puts_(" pc=");hex64(in.cpu.pc);putc_('\n');
            puts_("  x0=");hex64(in.cpu.x[0]);puts_(" x1=");hex64(in.cpu.x[1]);
            puts_(" x2=");hex64(in.cpu.x[2]);puts_(" x3=");hex64(in.cpu.x[3]);
            puts_(" x4=");hex64(in.cpu.x[4]);puts_(" x5=");hex64(in.cpu.x[5]);putc_('\n');
            puts_("  sp=");hex64(in.cpu.sp);puts_(" x29=");hex64(in.cpu.x[29]);
            puts_(" x30=");hex64(in.cpu.x[30]);putc_('\n');
            puts_("  recent pcs:\n");
            for (int i = 0; i < rcnt; i++) {
                puts_("   ");hex64(ring[(rpos - rcnt + i + 24) % 24]);putc_('\n');
            }
            break;
        }
#endif
        run=ry_interp_step(&in);
        if(run)break;
    }
    puts_("\n=== result ===\nrc=");dec(run);puts_(" insns=");dec(in.insns);putc_('\n');
    puts_("unsupported pc=");hex64(in.unsupported_pc);puts_(" insn=");hex32(in.unsupported_insn);putc_('\n');
    puts_("final pc=");hex64(in.cpu.pc);puts_(" uart_lines=");dec(uart_lines);putc_('\n');
    puts_("sctlr_el1=");hex64(in.cpu.sctlr_el1);puts_(" vbar_el1=");hex64(in.cpu.vbar_el1);
    puts_(" sp=");hex64(in.cpu.sp);putc_('\n');
    puts_("x0=");hex64(in.cpu.x[0]);puts_(" x1=");hex64(in.cpu.x[1]);puts_(" x2=");hex64(in.cpu.x[2]);
    puts_(" x8=");hex64(in.cpu.x[8]);puts_(" x16=");hex64(in.cpu.x[16]);putc_('\n');
    puts_("copied version=");hex32(*(uint32_t*)(g_ram + 0x1065538));putc_('\n');
    puts_("copied regions=");hex64(*(uint64_t*)(g_ram + 0x1065538 + 0x08));putc_('\n');
    puts_("\n=== REGS ===\n");
    for(int k=0;k<31;k++){puts_("  x");dec(k);puts_("=");hex64(in.cpu.x[k]);putc_('\n');}
    return 0;
}
