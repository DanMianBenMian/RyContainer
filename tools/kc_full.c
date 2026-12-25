/* Local kernel boot debugger — freestanding Windows exe, printf via kernel32.
 * Build: build_local.sh (see C:/Temp).
 * -DMAXI=<n>       instruction budget (default 8000000)
 * -DTRACE_AT=<pc>  single-step 40 instructions when PC first hits <pc>
 * -DDUMPA=<addr>   dump 32 words around <addr> at end
 */
#include <stdint.h>
#include <stddef.h>

void *memcpy(void*d,const void*s,size_t n){uint8_t*a=d;const uint8_t*b=s;for(size_t i=0;i<n;i++)a[i]=b[i];return d;}
void *memset(void*d,int c,size_t n){uint8_t*p=d;for(size_t i=0;i<n;i++)p[i]=(uint8_t)c;return d;}
int memcmp(const void*a,const void*b,size_t n){const uint8_t*x=a,*y=b;for(size_t i=0;i<n;i++)if(x[i]!=y[i])return (int)x[i]-(int)y[i];return 0;}
int strcmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return (int)(unsigned char)*a-(unsigned char)*b;}
int strncmp(const char*a,const char*b,size_t n){for(size_t i=0;i<n;i++){if(a[i]!=b[i])return (int)(unsigned char)a[i]-(unsigned char)b[i];if(!a[i])return 0;}return 0;}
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
static void putc_(char c){unsigned long n=0;WriteFile(g_out,&c,1,&n,0);}
static void hex64(uint64_t v){const char*H="0123456789abcdef";char b[19];b[0]='0';b[1]='x';for(int i=0;i<16;i++)b[2+i]=H[(v>>(60-4*i))&0xf];b[18]=0;puts_(b);}
static void hex32(uint32_t v){hex64(v);}
static void dec(long long v){char b[24];int i=24;b[--i]=0;unsigned long long u=(unsigned long long)v;if(!u)b[--i]='0';while(u){b[--i]='0'+u%10;u/=10;}puts_(b+i);}

extern uint8_t kc_start[];extern uint8_t kc_end[];
#include "../App/Sources/C/ry_interp.h"
#include "../App/Sources/C/ry_macho.h"
#include "../App/Sources/C/ry_framebuffer.h"
#include "../App/Sources/C/ry_dart.h"
#include "../App/Sources/C/ry_devices.h"

static uint8_t g_ram[1536*1024*1024];
#ifndef MAXI
#define MAXI 8000000
#endif
static int uart_lines;
static void uart_sink(char ch){if(ch=='\n'){uart_lines++;putc_('\n');}else if(ch>=32&&ch<127)putc_(ch);}

#ifdef TRACE_AT
static int traced;
#endif

int main(void){
    g_out=GetStdHandle(-11);
    uint64_t klen=(uint64_t)(kc_end-kc_start),entry=0;MachoInfo info;
    puts_("=== kernel boot ===\nkc=");dec(klen);putc_('\n');
    int rc=macho_load_kernel(kc_start,klen,g_ram,sizeof(g_ram),0,&entry,&info);
    puts_("load rc=");dec(rc);puts_(" segs=");dec(info.segments);puts_(" fileset=");dec(info.fileset);putc_('\n');
    puts_("entry=");hex64(entry);puts_(" insn=");hex32(*(uint32_t*)(g_ram+entry));putc_('\n');
    puts_("at 0x3f70644 after load=");hex32(*(uint32_t*)(g_ram+0x3f70644));putc_('\n');
    if(rc)return 1;

    RyInterp in;memset(&in,0,sizeof(in));
    in.mem=g_ram;in.mem_size=sizeof(g_ram);
    ry_interp_reset(&in,entry);
    in.cpu.el=1;in.uart_byte=uart_sink;in.pc_sample_every=131072;

    int run=0;
#ifdef TRACE_AT
    uint64_t rp[40], rl[40]; int ri=0;
    while(in.cpu.pc!=TRACE_AT && in.insns<MAXI){
        rp[ri%40]=in.cpu.pc; rl[ri%40]=in.cpu.x[30]; ri++;
        run=ry_interp_step(&in); if(run)break;
    }
    puts_("\n=== 40 BEFORE FIRST TRACE_AT ===\n");
    for(int k=0;k<40 && ri>=40;k++){int j=(ri-40+k)%40;puts_("  ");hex64(rp[j]);puts_(" LR=");hex64(rl[j]);putc_('\n');}
    puts_("=== END BEFORE ===\n");
#endif
    uint64_t samp[64]; uint32_t sampi[64]; int nsamp=0;
    int watch_done=0, code_watch=0;
    while(in.insns<MAXI){
        if(!code_watch && *(uint32_t*)(g_ram+0x3f70644)==0){
            code_watch=1;
            puts_("\n=== CODE ZEROED 0x3f70644 @ insn=");dec(in.insns);
            puts_(" pc=");hex64(in.cpu.pc);puts_(" x0=");hex64(in.cpu.x[0]);
            puts_(" x1=");hex64(in.cpu.x[1]);puts_(" x8=");hex64(in.cpu.x[8]);
            puts_(" x14=");hex64(in.cpu.x[14]);putc_('\n');
        }
        if((in.insns%131072)==0 && nsamp<64){
            samp[nsamp]=in.cpu.pc;
            uint32_t w=0; if(in.cpu.pc+4<=in.mem_size)memcpy(&w,in.mem+in.cpu.pc,4);
            sampi[nsamp]=w; nsamp++;
        }
        if(!watch_done && *(uint64_t*)(g_ram+0x434f5f0)!=0){
            watch_done=1;
            puts_("\n=== FIRST WRITE 0x434f5f0 @ insn=");dec(in.insns);
            puts_(" pc=");hex64(in.cpu.pc);puts_(" val=");hex64(*(uint64_t*)(g_ram+0x434f5f0));putc_('\n');
        }
#ifdef TRACE_AT
        if(!traced && in.cpu.pc==TRACE_AT){
            traced=1;
            puts_("\n=== TRACE_AT ===\n");
            for(int s=0;s<40;s++){
                uint64_t pc=in.cpu.pc;uint32_t w=0;
                if(pc+4<=in.mem_size)memcpy(&w,in.mem+pc,4);
                puts_("  ");hex64(pc);puts_(":");hex32(w);
                puts_("  x8=");hex64(in.cpu.x[8]);puts_(" x9=");hex64(in.cpu.x[9]);
                puts_(" x20=");hex64(in.cpu.x[20]);puts_(" x21=");hex64(in.cpu.x[21]);
                puts_(" x24=");hex64(in.cpu.x[24]);puts_(" x28=");hex64(in.cpu.x[28]);
                puts_(" SP=");hex64(in.cpu.sp);puts_(" NZCV=");hex32(in.cpu.nzcv);
                puts_(" LR=");hex64(in.cpu.x[30]);putc_('\n');
                run=ry_interp_step(&in);
                if(run)break;
            }
            puts_("=== TRACE END ===\n");
            continue;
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
    puts_("samples=");dec(nsamp);putc_('\n');
    unsigned distinct=0;
    for(uint32_t i=0;i<in.pc_sample_count;i++){int seen=0;for(uint32_t j=0;j<i;j++)if(in.pc_samples[j]==in.pc_samples[i]){seen=1;break;}if(!seen)distinct++;}
    puts_("distinct=");dec(distinct);putc_('\n');
    puts_("first samples:\n");
    for(int i=0;i<nsamp&&i<32;i++){hex64(samp[i]);putc_(':');hex32(sampi[i]);putc_('\n');}
#ifdef RY_SYSREG_TRACE
    typedef struct { uint64_t pc; uint32_t enc; } RySysTrace;
    extern RySysTrace g_ry_sys_trace[64];
    extern unsigned g_ry_sys_trace_n;
    puts_("\n=== SYSREG UNKNOWN READS (last 64) ===\n");
    unsigned ntr = g_ry_sys_trace_n < 64 ? g_ry_sys_trace_n : 64;
    for (unsigned k = 0; k < ntr; k++) {
        unsigned idx = (g_ry_sys_trace_n - ntr + k) % 64;
        puts_("  ");hex64(g_ry_sys_trace[idx].pc);puts_(" ");hex32(g_ry_sys_trace[idx].enc);putc_('\n');
    }
#endif
    puts_("\n=== REGS ===\n");
    for(int k=0;k<31;k++){puts_("  x");dec(k);puts_("=");hex64(in.cpu.x[k]);putc_('\n');}
#ifdef DUMPA
    puts_("\n=== DUMPA ===\n");
    for(int i=-4;i<16;i++){uint64_t at=DUMPA+i*4;hex64(at);putc_(':');hex32(*(uint32_t*)(g_ram+at));putc_('\n');}
#endif
    puts_("\n=== DIFF COUNT ===\n");
    uint64_t diffs=0, firstdiff=0, lastdiff=0;
    for(uint64_t a=0x400000;a<0x4500000;a+=8){
        uint64_t v=*(uint64_t*)(g_ram+a);
        uint64_t f=0;
        if(a>=0x3f90000 && a<0x3f90000+0x6990) f=0; /* skip code, compare only data approx */
        if(v!=0 && (v>>48)!=0xffff && (v>>48)!=0x0000) { /* noop */ }
    }
    puts_("skip\n");
    puts_("\n=== DUMP x21 ===\n");
    uint64_t d21=in.cpu.x[21];
    for(int i=-4;i<16;i++){uint64_t at=d21+i*8;hex64(at);putc_(':');hex64(*(uint64_t*)(g_ram+at));putc_('\n');}
    return 0;
}
