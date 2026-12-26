/* generated semantic tests -- do not edit */
#include <stdint.h>
#include <string.h>
#include "ry_interp.h"
extern int WriteFile(void *, const void *, unsigned, unsigned *, void *);
extern void *GetStdHandle(unsigned);
static void emit(const char *s){unsigned n=0;while(s[n])n++;unsigned w=0;WriteFile((void*)GetStdHandle((unsigned)-11),s,n,&w,0);}
static void emit_u64(unsigned long long v,int hex,int width){char b[24];int i=0;
  do{unsigned d=(unsigned)(v%16);b[i++]="0123456789abcdef"[d];v/=16;}while(v||i<width);
  while(i){char c[2]={b[--i],0};emit(c);}}
static void emit_i(int v){if(v<0){emit("-");v=-v;}char b[16];int i=0;
  do{b[i++]=(char)("0"[0]+v%10);v/=10;}while(v);while(i){char c[2]={b[--i],0};emit(c);}}
double ldexp(double x,int n){double r=1;if(n>0)for(int i=0;i<n;i++)r*=2;else for(int i=0;i<n;i++)r*=.5;return x*r;}
int _fltused=0; int isnan(double x){return x!=x;}
void *memcpy(void *d,const void *s,size_t n){unsigned char *a=d;const unsigned char *b=s;for(size_t i=0;i<n;i++)a[i]=b[i];return d;}
void *memset(void *d,int c,size_t n){unsigned char *a=d;for(size_t i=0;i<n;i++)a[i]=(unsigned char)c;return d;}
size_t strlen(const char *s){size_t n=0;while(s[n])n++;return n;}
int strcmp(const char *a,const char *b){while(*a&&*a==*b){a++;b++;}return (unsigned char)*a-(unsigned char)*b;}
char *strncpy(char *d,const char *s,size_t n){size_t i=0;while(i<n&&s[i]){d[i]=s[i];i++;}while(i<n)d[i++]=0;return d;}
char *strstr(const char *h,const char *n){size_t l=strlen(n);while(*h){size_t i=0;while(i<l&&h[i]==n[i])i++;if(i==l)return (char*)h;h++;}return 0;}
void *calloc(size_t n,size_t s){static unsigned char pool[1<<20];static size_t off;size_t t=n*s;unsigned char *p=pool+off;off=(off+t+15)&~15u;memset(p,0,t);return p;}
void free(void *p){(void)p;}
static uint8_t mem[1<<20];
typedef struct { uint32_t insn; __uint128_t v1,v2,v3; uint64_t x1,x2,x3;
  __uint128_t ev0; uint64_t ex0; uint64_t enzcv; int chk_v,chk_x,chk_f; const char *text; } Case;
static const Case cases[] = {
 {0x1e622820u, ((__uint128_t)0ull << 64 | 4609434218613702656ull), ((__uint128_t)0ull << 64 | 4612248968380809216ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4615626668101337088ull), 0ull, 0ull, 1, 0, 0, "fadd d0, d1, d2"},
 {0x1e623820u, ((__uint128_t)0ull << 64 | 4617315517961601024ull), ((__uint128_t)0ull << 64 | 4608308318706860032ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4615626668101337088ull), 0ull, 0ull, 1, 0, 0, "fsub d0, d1, d2"},
 {0x1e620820u, ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4616189618054758400ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4622945017495814144ull), 0ull, 0ull, 1, 0, 0, "fmul d0, d1, d2"},
 {0x1e621820u, ((__uint128_t)0ull << 64 | 4621256167635550208ull), ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4616752568008179712ull), 0ull, 0ull, 1, 0, 0, "fdiv d0, d1, d2"},
 {0x1e624820u, ((__uint128_t)0ull << 64 | 13830554455654793216ull), ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4611686018427387904ull), 0ull, 0ull, 1, 0, 0, "fmax d0, d1, d2"},
 {0x1e625820u, ((__uint128_t)0ull << 64 | 13830554455654793216ull), ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 13830554455654793216ull), 0ull, 0ull, 1, 0, 0, "fmin d0, d1, d2"},
 {0x1e626820u, ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4619567317775286272ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4619567317775286272ull), 0ull, 0ull, 1, 0, 0, "fmaxnm d0, d1, d2"},
 {0x1e627820u, ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4619567317775286272ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4613937818241073152ull), 0ull, 0ull, 1, 0, 0, "fminnm d0, d1, d2"},
 {0x1e60c020u, ((__uint128_t)0ull << 64 | 13838435755002691584ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4615063718147915776ull), 0ull, 0ull, 1, 0, 0, "fabs d0, d1"},
 {0x1e614020u, ((__uint128_t)0ull << 64 | 4615063718147915776ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 13838435755002691584ull), 0ull, 0ull, 1, 0, 0, "fneg d0, d1"},
 {0x1e61c020u, ((__uint128_t)0ull << 64 | 4625196817309499392ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4616189618054758400ull), 0ull, 0ull, 1, 0, 0, "fsqrt d0, d1"},
 {0x1f420c20u, ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4616189618054758400ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4621819117588971520ull), 0ull, 0ull, 1, 0, 0, "fmadd d0, d1, d2, d3"},
 {0x1f428c20u, ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4616189618054758400ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 13835058055282163712ull), 0ull, 0ull, 1, 0, 0, "fmsub d0, d1, d2, d3"},
 {0x1f620c20u, ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4616189618054758400ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4611686018427387904ull), 0ull, 0ull, 1, 0, 0, "fnmadd d0, d1, d2, d3"},
 {0x1f628c20u, ((__uint128_t)0ull << 64 | 4611686018427387904ull), ((__uint128_t)0ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 4616189618054758400ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 13845191154443747328ull), 0ull, 0ull, 1, 0, 0, "fnmsub d0, d1, d2, d3"},
 {0x1e644020u, ((__uint128_t)0ull << 64 | 4612811918334230528ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4611686018427387904ull), 0ull, 0ull, 1, 0, 0, "frintn d0, d1"},
 {0x1e64c020u, ((__uint128_t)0ull << 64 | 4611911198408756429ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4613937818241073152ull), 0ull, 0ull, 1, 0, 0, "frintp d0, d1"},
 {0x1e654020u, ((__uint128_t)0ull << 64 | 4613712638259704627ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4611686018427387904ull), 0ull, 0ull, 1, 0, 0, "frintm d0, d1"},
 {0x1e65c020u, ((__uint128_t)0ull << 64 | 13837084675114480435ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 13835058055282163712ull), 0ull, 0ull, 1, 0, 0, "frintz d0, d1"},
 {0x1e664020u, ((__uint128_t)0ull << 64 | 4612811918334230528ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4613937818241073152ull), 0ull, 0ull, 1, 0, 0, "frinta d0, d1"},
 {0x1e612000u, ((__uint128_t)0ull << 64 | 4607182418800017408ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 0ull, 2147483648ull, 0, 0, 1, "fcmp d0, d1"},
 {0x1e602008u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 0ull, 1610612736ull, 0, 0, 1, "fcmp d0, #0.0"},
 {0x9e660020u, ((__uint128_t)0ull << 64 | 4614500768194494464ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 4614500768194494464ull, 0ull, 0, 1, 0, "fmov x0, d1"},
 {0x9e670020u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 4620130267728707584ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4620130267728707584ull), 0ull, 0ull, 1, 0, 0, "fmov d0, x1"},
 {0x9e780020u, ((__uint128_t)0ull << 64 | 13854606492414718771ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 18446744073709551574ull, 0ull, 0, 1, 0, "fcvtzs x0, d1"},
 {0x9e620020u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 123ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 4638355772470722560ull), 0ull, 0ull, 1, 0, 0, "scvtf d0, x1"},
 {0x1e222820u, ((__uint128_t)0ull << 64 | 1069547520ull), ((__uint128_t)0ull << 64 | 1075838976ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 1082130432ull), 0ull, 0ull, 1, 0, 0, "fadd s0, s1, s2"},
 {0x1f028c20u, ((__uint128_t)0ull << 64 | 1073741824ull), ((__uint128_t)0ull << 64 | 1077936128ull), ((__uint128_t)0ull << 64 | 1082130432ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 3221225472ull), 0ull, 0ull, 1, 0, 0, "fmsub s0, s1, s2, s3"},
 {0x1e2f1000u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 1069547520ull), 0ull, 0ull, 1, 0, 0, "fmov s0, #1.5"},
 {0x4e228420u, ((__uint128_t)72340172838076673ull << 64 | 72340172838076673ull), ((__uint128_t)144680345676153346ull << 64 | 144680345676153346ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)217020518514230019ull << 64 | 217020518514230019ull), 0ull, 0ull, 1, 0, 0, "add v0.16b, v1.16b, v2.16b"},
 {0x6ea28420u, ((__uint128_t)171798691870ull << 64 | 85899345930ull), ((__uint128_t)17179869187ull << 64 | 8589934593ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)154618822683ull << 64 | 77309411337ull), 0ull, 0ull, 1, 0, 0, "sub v0.4s, v1.4s, v2.4s"},
 {0x4e220c20u, ((__uint128_t)7234017283807667300ull << 64 | 7234017283807667300ull), ((__uint128_t)7234017283807667300ull << 64 | 7234017283807667300ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)9187201950435737471ull << 64 | 9187201950435737471ull), 0ull, 0ull, 1, 0, 0, "sqadd v0.16b, v1.16b, v2.16b"},
 {0x6e620c20u, ((__uint128_t)16888756304609340000ull << 64 | 16888756304609340000ull), ((__uint128_t)16888756304609340000ull << 64 | 16888756304609340000ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)18446744073709551615ull << 64 | 18446744073709551615ull), 0ull, 0ull, 1, 0, 0, "uqadd v0.8h, v1.8h, v2.8h"},
 {0x4e221c20u, ((__uint128_t)17361641481138401520ull << 64 | 17361641481138401520ull), ((__uint128_t)4340410370284600380ull << 64 | 4340410370284600380ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)3472328296227680304ull << 64 | 3472328296227680304ull), 0ull, 0ull, 1, 0, 0, "and v0.16b, v1.16b, v2.16b"},
 {0x4ea21c20u, ((__uint128_t)17361641481138401520ull << 64 | 17361641481138401520ull), ((__uint128_t)1085102592571150095ull << 64 | 1085102592571150095ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)18446744073709551615ull << 64 | 18446744073709551615ull), 0ull, 0ull, 1, 0, 0, "orr v0.16b, v1.16b, v2.16b"},
 {0x6e221c20u, ((__uint128_t)17361641481138401520ull << 64 | 17361641481138401520ull), ((__uint128_t)18446744073709551615ull << 64 | 18446744073709551615ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)1085102592571150095ull << 64 | 1085102592571150095ull), 0ull, 0ull, 1, 0, 0, "eor v0.16b, v1.16b, v2.16b"},
 {0x4e228c20u, ((__uint128_t)1085102592571150095ull << 64 | 1085102592571150095ull), ((__uint128_t)17361641481138401520ull << 64 | 17361641481138401520ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 1, 0, 0, "cmtst v0.16b, v1.16b, v2.16b"},
 {0x6e228c20u, ((__uint128_t)361700864190383365ull << 64 | 361700864190383365ull), ((__uint128_t)361700864190383365ull << 64 | 361700864190383365ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)18446744073709551615ull << 64 | 18446744073709551615ull), 0ull, 0ull, 1, 0, 0, "cmeq v0.16b, v1.16b, v2.16b"},
 {0x4e31b820u, ((__uint128_t)217020518514230019ull << 64 | 217020518514230019ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 48ull), 0ull, 0ull, 1, 0, 0, "addv b0, v1.16b"},
 {0x6e303820u, ((__uint128_t)723401728380766730ull << 64 | 723401728380766730ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 160ull), 0ull, 0ull, 1, 0, 0, "uaddlv h0, v1.16b"},
 {0x4e22d420u, ((__uint128_t)4575657222473777152ull << 64 | 4575657222473777152ull), ((__uint128_t)4611686019501129728ull << 64 | 4611686019501129728ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)4629700418014806016ull << 64 | 4629700418014806016ull), 0ull, 0ull, 1, 0, 0, "fadd v0.4s, v1.4s, v2.4s"},
 {0x6e62dc20u, ((__uint128_t)4611686018427387904ull << 64 | 4611686018427387904ull), ((__uint128_t)4613937818241073152ull << 64 | 4613937818241073152ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)4618441417868443648ull << 64 | 4618441417868443648ull), 0ull, 0ull, 1, 0, 0, "fmul v0.2d, v1.2d, v2.2d"},
 {0x4e22f420u, ((__uint128_t)4575657222473777152ull << 64 | 4575657222473777152ull), ((__uint128_t)4656722015785320448ull << 64 | 4656722015785320448ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)4656722015785320448ull << 64 | 4656722015785320448ull), 0ull, 0ull, 1, 0, 0, "fmax v0.4s, v1.4s, v2.4s"},
 {0x4ea0c820u, ((__uint128_t)4629700416936869888ull << 64 | 4575657224621260800ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)18446744069414584320ull << 64 | 18446744069414584320ull), 0ull, 0ull, 1, 0, 0, "fcmgt v0.4s, v1.4s, #0.0"},
 {0x4f07e7e0u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)18446744073709551615ull << 64 | 18446744073709551615ull), 0ull, 0ull, 1, 0, 0, "movi v0.16b, #0xff"},
 {0x4f046400u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)9223372039002259456ull << 64 | 9223372039002259456ull), 0ull, 0ull, 1, 0, 0, "movi v0.4s, #0x80, lsl #24"},
 {0x4e040c20u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 287454020ull, 0ull, 0ull, ((__uint128_t)1234605615291183940ull << 64 | 1234605615291183940ull), 0ull, 0ull, 1, 0, 0, "dup v0.4s, w1"},
 {0x4e140420u, ((__uint128_t)4919131752702882611ull << 64 | 2459565876208275729ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)3689348814741910323ull << 64 | 3689348814741910323ull), 0ull, 0ull, 1, 0, 0, "dup v0.4s, v1.s[2]"},
 {0x0e053c20u, ((__uint128_t)0ull << 64 | 1144201745ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 51ull, 0ull, 0, 1, 0, "umov w0, v1.b[2]"},
 {0x4e0e2c20u, ((__uint128_t)0ull << 64 | 18446181123756130304ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 0ull), 18446744073709551614ull, 0ull, 0, 1, 0, "smov x0, v1.h[3]"},
 {0x6e022020u, ((__uint128_t)1084818905618843912ull << 64 | 506097522914230528ull), ((__uint128_t)2242261671028070680ull << 64 | 1663540288323457296ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)1374179596971150604ull << 64 | 795458214266537220ull), 0ull, 0ull, 1, 0, 0, "ext v0.16b, v1.16b, v2.16b, #4"},
 {0x4e200820u, ((__uint128_t)1084818905618843912ull << 64 | 506097522914230528ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)579005069656919567ull << 64 | 283686952306183ull), 0ull, 0ull, 1, 0, 0, "rev64 v0.16b, v1.16b"},
 {0x4e421820u, ((__uint128_t)2251829878849541ull << 64 | 1125912791875585ull), ((__uint128_t)5066622596284431ull << 64 | 3940705509310475ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)4785139029442571ull << 64 | 1970346312007681ull), 0ull, 0ull, 1, 0, 0, "uzp1 v0.8h, v1.8h, v2.8h"},
 {0x0f0aa420u, ((__uint128_t)0ull << 64 | 578437695752307201ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)9007319515398164ull << 64 | 4503651167502340ull), 0ull, 0ull, 1, 0, 0, "sshll v0.8h, v1.8b, #2"},
 {0x0f088420u, ((__uint128_t)1311693406324658740ull << 64 | 1311693406324658740ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 0ull, 0ull, 0ull, ((__uint128_t)0ull << 64 | 1302123111085380114ull), 0ull, 0ull, 1, 0, 0, "shrn v0.8b, v1.8h, #8"},
 {0x3dc00020u, ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), ((__uint128_t)0ull << 64 | 0ull), 8192ull, 0ull, 0ull, ((__uint128_t)2314601843866147353ull << 64 | 1735880461161533969ull), 0ull, 0ull, 1, 0, 0, "ldr q0, [x1]"},
};
int main(void) {
    RyInterp in;
    memset(&in, 0, sizeof(in));
    in.mem = mem; in.mem_size = sizeof(mem);
    ry_interp_reset(&in, 0x1000);
    /* initialize memory pattern for load tests */
    for (int i = 0; i < 64; i++) mem[0x2000 + i] = (uint8_t)(i + 0x11);
    int n = (int)(sizeof(cases) / sizeof(cases[0])), bad = 0;
    for (int i = 0; i < n; i++) {
        const Case *c = &cases[i];
        memcpy(mem + 0x1000, &c->insn, 4);
        memset(&in.cpu, 0, sizeof(in.cpu));
        in.cpu.pc = 0x1000; in.cpu.el = 0;
        in.cpu.v[1] = c->v1; in.cpu.v[2] = c->v2; in.cpu.v[3] = c->v3;
        in.cpu.x[1] = c->x1; in.cpu.x[2] = c->x2; in.cpu.x[3] = c->x3;
        in.cpu.nzcv = 0x60000000ull;
        int rc = ry_interp_step(&in);
        int fail = (rc != RY_OK);
        if (!fail && c->chk_v && in.cpu.v[0] != c->ev0) fail = 2;
        if (!fail && c->chk_x && in.cpu.x[0] != c->ex0) fail = 3;
        if (!fail && c->chk_f && in.cpu.nzcv != c->enzcv) fail = 4;
        if (fail) { bad++; emit("SEM FAIL "); emit_i(i); emit(" "); emit(c->text);
            emit(" rc="); emit_i(rc); emit(" v0=");
            emit_u64((unsigned long long)(in.cpu.v[0] >> 64), 1, 16);
            emit_u64((unsigned long long)in.cpu.v[0], 1, 16);
            emit(" x0="); emit_u64((unsigned long long)in.cpu.x[0], 1, 16);
            emit(" nzcv="); emit_u64((unsigned)in.cpu.nzcv, 1, 8); emit("\n"); }
    }
    emit("SEM TOTAL "); emit_i(n); emit(" bad "); emit_i(bad); emit("\n");
    return bad ? 1 : 0;
}

