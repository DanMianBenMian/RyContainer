/* Dump loaded kernel VA range to stdout (binary) for offline disassembly.
 * Build: RY_HARNESS=kc_dump bash tools/build_local.sh -DDUMP_VA=0x... -DDUMP_LEN=0x...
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
extern uint8_t kc_start[];extern uint8_t kc_end[];
#include "../App/Sources/C/ry_macho.h"
static uint8_t g_ram[1536*1024*1024];
#ifndef DUMP_VA
#define DUMP_VA 0x3f90000ull
#endif
#ifndef DUMP_LEN
#define DUMP_LEN 0x10000ull
#endif
int main(void){
    HANDLE out=GetStdHandle(-11);
    uint64_t klen=(uint64_t)(kc_end-kc_start),entry=0;MachoInfo info;
    int rc=macho_load_kernel(kc_start,klen,g_ram,sizeof(g_ram),0,&entry,&info);
    if(rc)return 1;
    unsigned long n=0;
    WriteFile(out,g_ram+DUMP_VA,(unsigned long)DUMP_LEN,&n,0);
    return 0;
}
