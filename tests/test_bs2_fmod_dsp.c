#define _GNU_SOURCE
#define RECOMP_GENERATED_CODE
#define RECOMP_X87_WINDOW
#define VOID_GUEST_BASE 0x300000000000ull
#include "host.h"
#include <assert.h>
#include <sys/mman.h>
#include <time.h>
static int test_fail_alloc;
static void *test_malloc(size_t n) { return test_fail_alloc ? NULL : malloc(n); }
#define malloc test_malloc
#include "bioshock_fmod_dsp.c"
#undef malloc

uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp, g_mxcsr;
uint32_t g_flag_k, g_flag_a, g_flag_b, g_flag_cf, g_cur_func, g_backedges, g_fs_base;
uint64_t g_mm[8], g_fp_round_mask = ~0ull, g_fp_store_mask = ~0ull;
double g_st_win[RECOMP_X87_SLOTS];
int64_t g_st_i64_win[RECOMP_X87_SLOTS];
int g_fp_sp = 128, g_fp_top, void_fpu_cmp = 1;
uint16_t g_fpu_cw = 0x27f, g_fpu_sw, g_fpu_tw = 0xffff;
unsigned g_fpu_top_bias;
void (*recomp_yield_hook)(void), (*recomp_spin_hook)(void);
static unsigned log_mismatches, rejected, accepted[3];
static int test_corrupt_integer;
static uint32_t test_corrupt_address, test_deny_address;
static unsigned test_stat_logs, test_zero_logs, test_reason_logs[4][DSP_REASONS];
static uint64_t test_logged_accepted[4], test_logged_rejected[4];
void void_log(const char *format, ...) {
    char text[1024]; va_list ap; va_start(ap, format);
    vsnprintf(text, sizeof text, format, ap); va_end(ap);
    if(strstr(text,"accepted=")) {
        unsigned va,reason;unsigned long long calls,bad,accept,reject,count;
        assert(sscanf(text,"[native-ports] FMOD %X calls=%llu mismatches=%llu accepted=%llu rejected=%llu reason=%u reason_rejected=%llu",
                      &va,&calls,&bad,&accept,&reject,&reason,&count)==7);
        unsigned id=va==0x10fa6f7c?0:va==0x10fe896d?1:va==0x10fe8eaa?2:3;
        assert(va==fmod_va[id] && reason<DSP_REASONS && calls==accept);
        ++test_stat_logs;++test_reason_logs[id][reason];
        test_logged_accepted[id]=accept;test_logged_rejected[id]=reject;
        if(!accept && !reject)++test_zero_logs;
    }
    if (strstr(text, "mismatch at=")) { ++log_mismatches; fprintf(stderr, "%s\n", text); }
}
void void_lift_trap(uint32_t a, const char *why) { fprintf(stderr, "trap %08X %s\n", a, why); abort(); }
int void_vm_readable(uint32_t a, uint32_t n) {
    return a && (uint64_t)a+n<=0x100000000ull &&
           (!test_deny_address || test_deny_address<a || test_deny_address>=(uint64_t)a+n);
}
int void_vm_writable(uint32_t a, uint32_t n) { return void_vm_readable(a, n); }
void sub_10FA6EB2(void) { abort(); } /* Parameter recalculation is tested as fallback only. */
void sub_10945A00(void) { abort(); }
void sub_10FA6E8E(void) { abort(); }
void sub_10FED2C8(void) { abort(); } /* MP3 leaf: tests/test_bs2_fmod_mp3.c */
void sub_11118F50(void) { uint32_t dst=ARG(0); memmove(GPTR(dst), GPTR(ARG(1)), ARG(2)); g_eax=dst; g_esp += 4u; }
void sub_11118F56(void) { memset(GPTR(ARG(0)), ARG(1), ARG(2)); g_esp += 4u; }
recomp_func_t recomp_lookup(uint32_t a) { if (a == 0x10014fb0u) return sub_11118F50; abort(); }
recomp_func_t void_resolve_site(recomp_icache_t *site, uint32_t a) {
    site->key=~a; site->fn=recomp_lookup(a); return site->fn;
}
void recomp_dispatch(uint32_t a) { recomp_lookup(a)(); }
#include "lifted.inc"

enum { LO=0x100000, HI=0x490000, IN=0x110000, OUT=0x120000,
       MONO=0x130000, HIST=0x140000, BUTTER=0x141000, RINGS=0x200000, SP=0x480000 };
static uint32_t S=LO;
#include "constructor.inc"
static uint32_t rng = 0x53142u;
static uint32_t next(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
static float value(void) { return ((int32_t)next() / 2147483648.0f) * 0.7f; }
static unsigned trial_no;
static uint16_t test_cw;
static float sample(void) {
    if (trial_no % 13u == 0) {
        uint32_t bits[] = { 0, 0x80000000u, 1, 0x80000001u, 0x7f800000u,
                           0xff800000u, 0x7fc12345u, 0x7f812345u, 0x00800000u };
        if (!(next() & 3u)) { float x; uint32_t u = bits[next() % 9]; memcpy(&x, &u, 4); return x; }
    }
    return value();
}
static void reset_regs(unsigned id, uint32_t ch, uint32_t n, unsigned mask, int in_place) {
    g_esp=SP; g_ecx=S; g_eax=0xfeedface; g_edx=0x12345678;
    g_ebx=0xb1b1b1b1; g_esi=0xb2b2b2b2; g_edi=0xb3b3b3b3; g_ebp=0xb4b4b4b4;
    g_flag_k=FK_NONE; g_flag_a=g_flag_b=g_flag_cf=0;
    void_fpu_cmp=1;
    g_mxcsr=0x1f80; g_fpu_cw=0x27f; g_fp_top=0; g_fp_sp=128;
    g_fpu_tw=0xffff; g_fpu_top_bias=0; g_fpu_sw=0;
    memset(g_st_win, 0, sizeof g_st_win);
    if(trial_no%11u==0) fp_push(1.25);
    g_fpu_cw=test_cw ? test_cw : trial_no & 1u ? 0x37f : 0x27f;
    g_fpu_sw |= 0x200u; void_fpu_cmp=0x10200;
    MEM32(SP)=0x12345678;
    if (id == 1) { MEM32(SP+4)=n; MEM32(SP+8)=ch; MEM32(SP+12)=IN; MEM32(SP+16)=0; }
    else {
        MEM32(SP+4)=IN; MEM32(SP+8)=in_place ? IN : OUT;
        MEM32(SP+12)=id == 2 ? ch : n; MEM32(SP+16)=id == 2 ? n : ch;
        MEM32(SP+20)=0; dsp_put(SP+24, trial_no % 7u ? value() : 0.0f); MEM32(SP+28)=mask;
    }
}
static void setup(unsigned id, unsigned ch, uint32_t n, unsigned mask, int inplace) {
    memset(GPTR(LO), 0x53, HI-LO);
    for (unsigned j=0; j<0x600; j+=4) dsp_put(S+j, value());
    for (unsigned j=0; j<0x10000; j+=4) { dsp_put(IN+j, sample()); dsp_put(OUT+j, sample()); dsp_put(MONO+j, sample()); }
    MEM32(S+4)=MONO;
    dsp_put(0x116e0b88, trial_no & 1 ? 1e-20f : -1e-20f);
    MEM32(0x114463a4)=0x10014fb0u;
    if (id==0) {
        MEM16(S+0x24)=(uint16_t)mask;
        dsp_put(S+0x12c, 500.0f); dsp_put(S+0x130, 500.0f);
        dsp_put(S+0x134, 1.0f); dsp_put(S+0x138, 1.0f);
        dsp_put(S+0x23c, 1.0f+fabsf(value()));
        for (unsigned j=0x240; j<=0x250; j+=4) dsp_put(S+j, value()*0.5f);
    } else if (id==2) {
        MEM32(S+0x1f4)=HIST; MEM32(S+0x1f8)=BUTTER;
        MEM32(S+0x2d0)=next()%9u;
        for (unsigned j=0; j<12; ++j) {
            uint32_t buf=RINGS+j*0x10000u, m=(1u << (next()%10u))-1u;
            for (unsigned k=0; k<=m; ++k) dsp_put(buf+k*4u, sample());
            if (j<8) {
                MEM32(S+0x2d4+j*4)=buf; MEM32(S+0x39c+j*4)=m;
                MEM32(S+0x314+j*4)=next(); MEM32(S+0x334+j*4)=trial_no%2 ? MEM32(S+0x314+j*4) : next();
                MEM32(S+0x354+j*4)=next(); MEM32(S+0x3bc+j*4)=next() & m;
                if (trial_no%2) dsp_put(S+0x23c+j*4,dsp_f(S+0x1fc+j*4));
                if (trial_no%2) dsp_put(S+0xd4+j*4,dsp_f(S+0x4c+j*4));
            } else if (j==8) { MEM32(S+0x43c)=buf; MEM32(S+0x4c0)=m; MEM32(S+0x4c4)=next(); }
            else if (j==9) { MEM32(S+0x510)=buf; MEM32(S+0x550)=m; }
            else { MEM32(S+0x574+(j-10)*4)=buf; MEM32(S+0x594+(j-10)*4)=m; }
        }
        for (unsigned j=0; j<9; ++j) {
            MEM32(S+0x468+j*4)=next();
            MEM32(S+0x48c+j*4)=trial_no%2 ? MEM32(S+0x468+j*4) : next();
        }
        for (unsigned j=0; j<32; j+=4) dsp_put(HIST+j,sample());
        for (unsigned j=0; j<96; j+=4) dsp_put(BUTTER+j,sample());
        const unsigned ramps[][2]={{0x10,0x20},{0x27c,0x28c},{0x290,0x2b4},{0x294,0x2a4},{0x2b8,0x2c8}};
        for (unsigned j=0;j<5;++j) if (trial_no%2) dsp_put(S+ramps[j][1],dsp_f(S+ramps[j][0]));
        dsp_put(S+0x40,trial_no%3 ? 0.0f : 1.0f);
    }
    reset_regs(id,ch,n,mask,inplace);
}
static void configure_ramps(unsigned pattern) {
    MEM32(S+0x2d0)=8;
    for(unsigned j=0;j<8;++j) {
        MEM32(S+0x334+j*4)=MEM32(S+0x314+j*4)+(!!(pattern&1u));
        dsp_put(S+0x23c+j*4,dsp_f(S+0x1fc+j*4)+((pattern&2u)?0.125f:0.0f));
        dsp_put(S+0xd4+j*4,dsp_f(S+0x4c+j*4)+((pattern&4u)?0.125f:0.0f));
    }
    for(unsigned j=0;j<9;++j) MEM32(S+0x48c+j*4)=MEM32(S+0x468+j*4)+(!!(pattern&1u));
    const unsigned pair[][2]={{0x10,0x20},{0x27c,0x28c},{0x290,0x2b4},{0x294,0x2a4},{0x2b8,0x2c8}};
    for(unsigned j=0;j<5;++j)dsp_put(S+pair[j][1],dsp_f(S+pair[j][0]));
}
static void constructor_setup(unsigned alignment,unsigned ch,uint32_t n,unsigned pattern,int inplace) {
    S=constructor_layouts[alignment][0];
    setup(2,ch,n,(1u<<ch)-1u,inplace);
    configure_ramps(pattern);
    uint32_t h=constructor_layouts[alignment][1],b=constructor_layouts[alignment][2];
    /* Preserve randomized history; the pointer bytes themselves came from Unicorn. */
    memcpy(GPTR(h),GPTR(HIST),32);memcpy(GPTR(b),GPTR(BUTTER),96);
    MEM32(S+0x1f4)=h;MEM32(S+0x1f8)=b;
}
static uint64_t ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (uint64_t)t.tv_sec*1000000000ull+t.tv_nsec; }
static void original(unsigned id) {
    if(id==0) lifted_10FA6F7C(); else if(id==1) lifted_10FE896D(); else lifted_10FE8EAA();
}
static void production(unsigned id) {
    if(id==0) sub_10FA6F7C(); else if(id==1) sub_10FE896D(); else sub_10FE8EAA();
}
static int test_float_word(unsigned id,uint32_t a) {
    if(a>=S && a<S+0x600u) {
        unsigned x=a-S;
        if(id==0) return x>=0x13cu && x<0x23cu;
        if(id==1) return 0;
        /* Independently use the pointer-selected array bounds in the fixture. */
        uint32_t h=MEM32(S+0x1f4),b=MEM32(S+0x1f8);
        if(h>=S && h+32u<=S+0x5ac && a>=h && a<h+32u) return 1;
        if(b>=S && b+96u<=S+0x5ac && a>=b && a<b+96u) return 1;
        return (x>=0x18u && x<=0x28u) || x==0x44u || x==0x48u ||
               (x>=0x74u && x<0xf4u) || (x>=0x21cu && x<0x27cu) ||
               (x>=0x284u && x<=0x28cu) || (x>=0x29cu && x<=0x2a4u) ||
               (x>=0x2acu && x<=0x2b4u) || (x>=0x2c0u && x<=0x2c8u);
    }
    return 1;
}
static int equal_word(unsigned id,uint32_t address,uint32_t a,uint32_t b) {
    return a==b || (test_float_word(id,address) &&
           (a&0x7fffffffu)>0x7f800000u && (b&0x7fffffffu)>0x7f800000u);
}
typedef struct {
    uint32_t eax,k,a,b,cf,esp,ebx,esi,edi,ebp,mx;
    int cmp,fp_sp,fp_top; uint16_t cw,sw,tw;unsigned top_bias;
} test_exit;
static test_exit get_exit(void) {
    return (test_exit){g_eax,g_flag_k,g_flag_a,g_flag_b,g_flag_cf,g_esp,g_ebx,g_esi,g_edi,g_ebp,g_mxcsr,
                       void_fpu_cmp,g_fp_sp,g_fp_top,g_fpu_cw,g_fpu_sw,g_fpu_tw,g_fpu_top_bias};
}
static void check_exit(const test_exit *w,unsigned id,unsigned ch,unsigned n,const char *path) {
    test_exit g=get_exit();
    if(g.eax!=w->eax || g.k!=w->k || g.a!=w->a || g.b!=w->b || g.cf!=w->cf ||
       g.cmp!=w->cmp || (g.sw&0x200u)!=(w->sw&0x200u)) {
        fprintf(stderr,"exit %s id=%u ch=%u n=%u eax=%08X/%08X flags=%u,%08X,%08X,%u/%u,%08X,%08X,%u C1=%X/%X cmp=%X/%X\n",
                path,id,ch,n,g.eax,w->eax,g.k,g.a,g.b,g.cf,w->k,w->a,w->b,w->cf,g.sw&0x200u,w->sw&0x200u,g.cmp,w->cmp);
        exit(7);
    }
    assert(g.esp==w->esp && g.ebx==w->ebx && g.esi==w->esi && g.edi==w->edi && g.ebp==w->ebp);
    assert(g.mx==w->mx && g.cw==w->cw && g.fp_top==w->fp_top && g.fp_sp==w->fp_sp);
    assert(g.tw==w->tw && g.top_bias==w->top_bias);
}
static void expect_rejection(unsigned id,unsigned reason) {
    uint64_t was=fmod_rejected[id],cause=fmod_reasons[id][reason];
    test_exit before=get_exit();
    assert(!void_bs2_fmod_leaf(fmod_va[id]));
    check_exit(&before,id,0,0,"guard unchanged");
    assert(fmod_rejected[id]==was+1 && fmod_reasons[id][reason]==cause+1);
}
/* Raw lifted pushes/pops leave stale payloads in empty slots; the rewritten
 * release lift does not retain them. FLDENV could re-tag those slots, so count
 * the limitation rather than silently claiming full equivalence. Existing
 * memory/ABI checks remain unchanged. In the rewritten context retain the
 * strict full-slot comparison. Raw live NaNs use the same payload/sign rule as
 * equal_word; integer shadows and all non-NaN payload bits remain exact. */
static int test_x87_same(const dsp_diag *d, unsigned *empty_changed) {
#ifdef FMOD_TEST_X87_LOCALS
    (void)empty_changed;
    return dsp_x87_same(d);
#else
    return test_raw_x87_same(d,empty_changed);
#endif
}
static void diagnostics_probe(void) {
    /* Rebase exactly as a different guest thread can: all logical values and
     * shadows reload at a different window base. Changes to any architectural
     * component, including an empty slot payload, must remain detectable. */
    dsp_diag x;
    g_fp_sp=128; g_fp_top=2; g_fpu_top_bias=2; g_fpu_tw=0xfff0;
    for (unsigned i=0;i<8;++i) { g_st[i]=i+0.25; g_st_i64[i]=i+100; }
    dsp_diag_before(&x);
    g_fp_sp=126; memcpy(g_st,x.st,sizeof x.st); memcpy(g_st_i64,x.shadow,sizeof x.shadow);
    assert(dsp_x87_same(&x));
#ifndef FMOD_TEST_X87_LOCALS
    unsigned empty=0;
    assert(test_raw_x87_same(&x,&empty) && !empty);
    ++g_st_i64[0]; assert(!test_raw_x87_same(&x,&empty)); --g_st_i64[0];
    g_st[0]+=1; assert(!test_raw_x87_same(&x,&empty)); g_st[0]=x.st[0];
    g_st[7]+=1; assert(test_raw_x87_same(&x,&empty) && empty); g_st[7]=x.st[7];
    empty=0; ++g_st_i64[7]; assert(test_raw_x87_same(&x,&empty) && empty); --g_st_i64[7];
    g_fpu_tw^=3; assert(!test_raw_x87_same(&x,&empty)); g_fpu_tw=x.tags;
    ++g_fp_top; assert(!test_raw_x87_same(&x,&empty)); --g_fp_top;
    ++g_fpu_top_bias; assert(!test_raw_x87_same(&x,&empty)); --g_fpu_top_bias;
    dsp_diag n=x; uint64_t nan1=UINT64_C(0x7ff8000000000001), nan2=UINT64_C(0xfff8000000000002);
    memcpy(&n.st[0],&nan1,8); memcpy(&g_st[0],&nan2,8);
    assert(test_raw_x87_same(&n,&empty));
    g_st[0]=x.st[0]; assert(!test_raw_x87_same(&n,&empty));
    puts("PASS raw x87 policy: live values/shadows, TOP, depth and tags checked; empty differences counted; NaN payloads tolerated");
#endif
    g_st[0]+=1; assert(!dsp_x87_same(&x)); g_st[0]=x.st[0];
    g_st[7]+=1; assert(!dsp_x87_same(&x)); g_st[7]=x.st[7];
    ++g_st_i64[7]; assert(!dsp_x87_same(&x)); g_st_i64[7]=x.shadow[7];
    g_fpu_tw^=3; assert(!dsp_x87_same(&x)); g_fpu_tw=x.tags;
    ++g_fp_top; assert(!dsp_x87_same(&x)); --g_fp_top;
    ++g_fpu_top_bias; assert(!dsp_x87_same(&x)); --g_fpu_top_bias;
    assert(dsp_x87_same(&x));
    puts("PASS x87: rebased window equal; TOP, depth, tags, values and empty payload/shadow differences detected");
    assert(!void_bs2_fmod_leaf(0)); /* Load mode 2, log zero rows even for uncalled leaves. */
    assert(test_zero_logs==4);
    for(unsigned id=0;id<3;++id) {
        setup(id,2,8,3,0);production(id);
        assert(fmod_calls[id]==1 && !fmod_rejected[id]);
        assert(test_logged_accepted[id]==1 && test_reason_logs[id][DSP_OK]==2);
        setup(id,2,8,3,0);g_esp=0;expect_rejection(id,DSP_STACK);
        setup(id,2,8,3,0);g_fpu_cw=0xc7f;expect_rejection(id,DSP_CONTROL);
        setup(id,2,8,3,0);MEM32(SP+(id==0?16u:id==1?8u:12u))=17;expect_rejection(id,DSP_ARGS);
        setup(id,2,8,3,0);test_deny_address=S;expect_rejection(id,DSP_RANGE);test_deny_address=0;
        setup(id,2,8,3,0);g_fp_sp=8;expect_rejection(id,DSP_X87);
        setup(id,2,8,3,0);test_fail_alloc=1;expect_rejection(id,DSP_ALLOC);test_fail_alloc=0;
        assert(test_logged_rejected[id]==6);
        uint64_t calls=fmod_calls[id],rejects=fmod_rejected[id];
        unsigned logs=test_stat_logs;
        setup(id,2,8,3,0);fmod_inner=1;assert(!void_bs2_fmod_leaf(fmod_va[id]));fmod_inner=0;
        assert(fmod_calls[id]==calls && fmod_rejected[id]==rejects && test_stat_logs==logs);
        setup(id,2,8,3,0);fmod_mode=1;test_fail_alloc=1;
        assert(void_bs2_fmod_leaf(fmod_va[id]));test_fail_alloc=0;fmod_mode=2;
        assert(fmod_calls[id]==calls && fmod_rejected[id]==rejects && test_stat_logs==logs);
    }
    setup(0,2,8,3,0);dsp_put(S+0x130,600);expect_rejection(0,DSP_PARAMS);
    setup(2,2,8,3,0);MEM32(S+0x2d0)=9;expect_rejection(2,DSP_PARAMS);
    constructor_setup(0,2,8,0,0);MEM32(S+0x1f4)+=4;expect_rejection(2,DSP_SCRATCH);
    constructor_setup(0,2,8,0,0);MEM32(S+0x4c0)=5;expect_rejection(2,DSP_RINGS);
    /* A repeated reason logs at total rejection 4096, then stays bounded. */
    setup(1,2,8,3,0);g_esp=0;unsigned logs=test_stat_logs;
    for(unsigned i=6;i<4096;++i)assert(!void_bs2_fmod_leaf(fmod_va[1]));
    assert(test_stat_logs==logs+1 && test_logged_rejected[1]==4096);
    for(unsigned i=0;i<32;++i)assert(!void_bs2_fmod_leaf(fmod_va[1]));
    assert(test_stat_logs==logs+1);
    puts("PASS probe diagnostics: zero rows, each leaf accepted/rejected, all 9 codes, recursion excluded, mode 1 allocation/stat-free, bounded logs");
}
static void inline_nan_probe(void) {
    for(unsigned a=0;a<16;a+=4)for(unsigned which=0;which<6;++which) {
        trial_no=16;constructor_setup(a,2,17,0,0);
        uint32_t h=MEM32(S+0x1f4),b=MEM32(S+0x1f8);
        for(unsigned j=0;j<32;j+=4)MEM32(h+j)=0x7fc12345;
        for(unsigned j=0;j<96;j+=4)MEM32(b+j)=0x7fc12345;
        /* At residue 12, b-4 is an existing FLOAT damping cell, not a gap. */
        uint32_t address[]={h,b,h-4,h+32,a==12?S+0x1d0:b-4,b+96};
        test_corrupt_address=address[which];
        /* Neighbors are not floating output cells; pointers remain unmodified. */
        if(which>=2)MEM32(test_corrupt_address)=0x7fc12345;
        uint64_t bad=fmod_bad[2];production(2);
        assert(fmod_bad[2]==bad+(which>=2));
    }
    test_corrupt_address=0;
    puts("PASS probe inline-nan: history/butterfly payload differences allowed, four integer neighbors/gaps compared strictly at every supported alignment");
}
static void probe(const char *name) {
    trial_no=16;
    if(!strcmp(name,"diagnostics")) {diagnostics_probe();return;}
    if(!strcmp(name,"inline-nan")) {inline_nan_probe();return;}
    if(!strcmp(name,"inline-layout")) {
        for(unsigned a=0;a<16;a+=4) {
            constructor_setup(a,2,17,0,0);
            assert(void_bs2_fmod_leaf(0x10fe8eaa));
        }
        puts("PASS probe inline-layout: real constructor layouts accepted");return;
    }
    unsigned id=!strcmp(name,"filter-c1")?0:!strcmp(name,"reverb-c1")||!strcmp(name,"slots")||!strcmp(name,"nan-integer")?2:1;
    unsigned n=id==1?1:4,ch=2;
    setup(id,ch,n,3,0);
    if(!strcmp(name,"slots")) {
        fp_push(2.0);fp_push(3.0);
        assert(!void_bs2_fmod_leaf(0x10fe8eaa));
        for(unsigned leaf=0;leaf<3;++leaf) {
            setup(leaf,2,8,3,0);
            unsigned va=leaf==0?0x10fa6f7c:leaf==1?0x10fe896d:0x10fe8eaa;
            g_fpu_tw &= ~(3u << (2u*((lift32_top()-1u)&7u)));
            assert(!void_bs2_fmod_leaf(va));
            setup(leaf,2,8,3,0);g_fp_sp=8;
            assert(!void_bs2_fmod_leaf(va));
        }
        puts("PASS probe slots: live values, physical tag holes and window edges fall back");return;
    }
    if(!strcmp(name,"nan-integer")) {
        MEM32(S)=0x7fc00000u; test_corrupt_integer=1;
        production(id);
        assert(fmod_bad[2]==1 && MEM32(S)==0x7fc00001u);
        puts("PASS probe nan-integer: verification rejects integer NaN payload mismatch");return;
    }
    uint8_t *saved=malloc(HI-LO);assert(saved);memcpy(saved,GPTR(LO),HI-LO);
    fmod_inner=1;original(id);fmod_inner=0;test_exit want=get_exit();
    reset_regs(id,ch,n,3,0);memcpy(GPTR(LO),saved,HI-LO);production(id);free(saved);
    if(strstr(name,"c1")) {
        assert(!(g_fpu_sw&0x200u));
        assert(void_fpu_cmp==want.cmp);
    } else check_exit(&want,id,ch,n,"probe production");
    printf("PASS probe %s\n",name);
}
static void boundary_cases(unsigned mode) {
    enum { B_IN=0x1000000, B_OUT=0x1100000, B_MONO=0x1200000, B_HI=0x1280000 };
    size_t normal=HI-LO,big=B_HI-B_IN;
    void *p=mmap(GPTR(B_IN),big,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);assert(p==GPTR(B_IN));
    uint8_t *saved=malloc(normal+big),*expected=malloc(normal+big);assert(saved&&expected);
    for(unsigned leaf=0;leaf<5;++leaf)for(unsigned cw=0;cw<2;++cw) {
        unsigned id=leaf<3?leaf:2;
        trial_no=16+cw;
        if(leaf>=3)constructor_setup(leaf==3?0:12,2,65536,0,0);
        else setup(id,2,65536,3,0);
        if(id==1)MEM32(SP+12)=B_IN;
        else {MEM32(SP+4)=B_IN;MEM32(SP+8)=B_OUT;}
        MEM32(S+4)=B_MONO;
        if(id==2)configure_ramps(0);
        for(uint32_t a=B_IN;a<B_HI;a+=4)dsp_put(a,((a/4u)%31u-15.0f)*0.001f);
        memcpy(saved,GPTR(LO),normal);memcpy(saved+normal,GPTR(B_IN),big);
        float bias=dsp_f(0x116e0b88);
        fmod_inner=1;original(id);fmod_inner=0;test_exit want=get_exit();
        memcpy(expected,GPTR(LO),normal);memcpy(expected+normal,GPTR(B_IN),big);
        uint32_t want_bias=MEM32(0x116e0b88);
        reset_regs(id,2,65536,3,0);memcpy(GPTR(LO),saved,normal);memcpy(GPTR(B_IN),saved+normal,big);dsp_put(0x116e0b88,bias);
        uint64_t calls=fmod_calls[id];
        production(id);check_exit(&want,id,2,65536,"boundary production");
        if(mode==2 && leaf>=3)assert(fmod_calls[id]==calls+1);
        for(uint32_t a=LO;a<HI;a+=4) {
            if(a>=SP-0x1000 && a<SP+64)continue;
            uint32_t w;memcpy(&w,expected+a-LO,4);assert(equal_word(id,a,w,MEM32(a)));
        }
        for(uint32_t a=B_IN;a<B_HI;a+=4) {
            uint32_t w;memcpy(&w,expected+normal+a-B_IN,4);assert(equal_word(id,a,w,MEM32(a)));
        }
        assert(equal_word(id,0x116e0b88,want_bias,MEM32(0x116e0b88)));
    }
    free(saved);free(expected);munmap(GPTR(B_IN),big);
    S=LO;
    printf("PASS boundary mode=%u: 10 production-seam vectors, 65536 frames, CW 0x27f/0x37f, external + inline\n",mode);
}
static void inline_case(unsigned mode,unsigned alignment,unsigned ch,unsigned pattern,unsigned cw,
                        uint8_t *before,uint8_t *expected) {
    const unsigned counts[]={1,4,17,1024};
    uint32_t n=counts[(pattern+ch+cw)%4];
    int inplace=(pattern+cw)&1u;
    trial_no=16+alignment*64u+ch*8u+pattern;
    test_cw=cw?0x37f:0x27f;constructor_setup(alignment,ch,n,pattern,inplace);
    memcpy(before,GPTR(LO),HI-LO);float bias=dsp_f(0x116e0b88);
    fmod_inner=1;original(2);fmod_inner=0;
    test_exit want=get_exit();memcpy(expected,GPTR(LO),HI-LO);
    for(unsigned pass=0;pass<2;++pass) {
        reset_regs(2,ch,n,(1u<<ch)-1u,inplace);memcpy(GPTR(LO),before,HI-LO);dsp_put(0x116e0b88,bias);
        uint64_t calls=fmod_calls[2];
        if(!pass) {
            int took=void_bs2_fmod_leaf(0x10fe8eaa);
            assert(took==(mode && !(S&3u)));
            if(!took)production(2);
        } else production(2);
        check_exit(&want,2,ch,n,pass?"inline production":"inline helper");
        if(mode==2 && !(S&3u))assert(fmod_calls[2]==calls+1);
        for(uint32_t a=LO;a<HI;a+=4) {
            if(a>=SP-0x1000 && a<SP+64)continue;
            if(S&3u) { /* Exact bytes for unsupported unaligned states via lifted fallback. */
                assert(!memcmp(expected+a-LO,GPTR(a),4));continue;
            }
            uint32_t w;memcpy(&w,expected+a-LO,4);
            if(!equal_word(2,a,w,MEM32(a))) {
                fprintf(stderr,"inline mismatch align=%u ch=%u pattern=%u cw=%X path=%u at=%08X lifted=%08X native=%08X\n",
                        alignment,ch,pattern,test_cw,pass,a,w,MEM32(a));exit(8);
            }
        }
    }
}
static void inline_cases(unsigned mode,uint8_t *before,uint8_t *expected) {
    for(unsigned a=0;a<16;++a) {
        if(a&3u)inline_case(mode,a,2,0,0,before,expected);
        else for(unsigned ch=1;ch<=8;++ch)for(unsigned pattern=0;pattern<8;++pattern)for(unsigned cw=0;cw<2;++cw)
            inline_case(mode,a,ch,pattern,cw,before,expected);
    }
    /* Reject every near miss and partial overlap without touching guest state.
     * The whole state still owns these bytes, so rings/IO cannot alias scratch. */
    for(unsigned a=0;a<16;a+=4)for(unsigned bad=0;bad<14;++bad) {
        trial_no=16;constructor_setup(a,2,17,0,0);
        uint32_t h=MEM32(S+0x1f4),b=MEM32(S+0x1f8);
        switch(bad) {
            case 0:MEM32(S+0x1f4)=h+4;break;
            case 1:MEM32(S+0x1f4)=h-4;break;
            case 2:MEM32(S+0x1f8)=b+16;break;
            case 3:MEM32(S+0x1f8)=b-16;break;
            case 4:MEM32(S+0x1f4)=S;break;
            case 5:MEM32(S+0x1f8)=S+0x1f4;break;
            case 6:MEM32(S+0x1f4)=S+0x5ac-16;break;
            case 7:MEM32(S+0x1f8)=S-16;break;
            case 8:MEM32(S+0x1f4)=UINT32_MAX-15;break;
            case 9:MEM32(S+0x1f4)=b;break;
            case 10:MEM32(S+0x1f8)=h;break;
            case 11:MEM32(S+0x2d4)=h;break;
            case 12:MEM32(SP+8)=b;break;
            case 13:MEM32(S+4)=h;break;
        }
        memcpy(before,GPTR(LO),HI-LO);test_exit want=get_exit();
        assert(!void_bs2_fmod_leaf(0x10fe8eaa));
        assert(!memcmp(before,GPTR(LO),HI-LO));check_exit(&want,2,2,17,"invalid inline guard");
    }
    S=LO;test_cw=0;
    printf("PASS inline mode=%u: 512 accepted-layout +12 unaligned fallback comparisons, 56 malformed layout/alias rejections; all constructor residues, ch1..8, ramps, CWs, in-place\n",mode);
}
int main(int argc,char **argv) {
    assert(argc==3 || argc==4); setenv("BIOSHOCK_FMOD_NATIVE",argv[1],1);
    unsigned trials=(unsigned)atoi(argv[2]),mode=(unsigned)atoi(argv[1]);
    void *p=mmap(GPTR(LO),HI-LO,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
    if(p!=GPTR(LO)) { perror("guest mmap"); return 3; }
    const uint32_t pages[]={0x1147e000,0x11481000,0x1154a000,0x1154d000,0x116e0000,0x11446000};
    for(unsigned j=0;j<sizeof pages/sizeof *pages;++j) {
        p=mmap(GPTR(pages[j]),4096,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
        assert(p==GPTR(pages[j]));
    }
#include "constants.inc"
    if(argc==4) {probe(argv[3]);return 0;}
    uint8_t *before=malloc(HI-LO),*expected=malloc(HI-LO); assert(before&&expected);
    uint64_t times[3][2]={{0}};
    unsigned empty_slot_trials=0;
    const unsigned counts[]={0,1,2,3,4,5,7,8,16,31,32,63,64,127,256,1024};
    for(unsigned id=0;id<3;++id) for(trial_no=0;trial_no<trials+(id==2?128u:0u);++trial_no) {
        if(getenv("FMOD_TEST_TRACE")) fprintf(stderr,"case id=%u trial=%u\n",id,trial_no);
        unsigned extra=trial_no>=trials?trial_no-trials:0;
        int directed=trial_no>=trials;
        test_cw=directed ? ((extra/8u)&1u ? 0x37f : 0x27f) : 0;
        unsigned ch=directed ? 1+extra/16u : id==2 ? 1+trial_no%8 : 1+trial_no%16;
        uint32_t n=directed ? 17u : counts[(trial_no/16)%16];
        unsigned mask=trial_no%3 ? (1u<<ch)-1u : next()&0xffffu;
        int inplace=id!=1 && trial_no%3==0;
        setup(id,ch,n,mask,inplace);
        if(directed)configure_ramps(extra&7u);
        dsp_diag before_x87; dsp_diag_before(&before_x87);
        memcpy(before,GPTR(LO),HI-LO); float bias=dsp_f(0x116e0b88);
        fmod_inner=1; uint64_t start=ns(); original(id); times[id][0]+=ns()-start; fmod_inner=0;
        assert(g_esp==SP+(id==0?24u:id==1?20u:32u));
        memcpy(expected,GPTR(LO),HI-LO); uint32_t expected_bias=MEM32(0x116e0b88); test_exit want_exit=get_exit();
        dsp_diag want_x87; dsp_diag_before(&want_x87);
        unsigned empty_changed=0;
#ifndef FMOD_TEST_X87_LOCALS
        test_raw_empty_observed=0;
#endif
        for(unsigned pass=0;pass<2;++pass) {
            memcpy(GPTR(LO),before,HI-LO);reset_regs(id,ch,n,mask,inplace);
            memcpy(g_st,before_x87.st,sizeof before_x87.st);
            memcpy(g_st_i64,before_x87.shadow,sizeof before_x87.shadow);
            memcpy(GPTR(SP),before+SP-LO,32);dsp_put(0x116e0b88,bias);
            unsigned va=id==0?0x10fa6f7c:id==1?0x10fe896d:0x10fe8eaa;
            if(!pass) {
                int took=void_bs2_fmod_leaf(va);
                if(took) ++accepted[id]; else {++rejected;production(id);}
            } else {start=ns();production(id);times[id][1]+=ns()-start;}
            unsigned differences=0;
            int different=memcmp(expected,GPTR(LO),SP-0x1000u-LO) ||
                          memcmp(expected+SP+64u-LO,GPTR(SP+64u),HI-SP-64u);
            for(uint32_t a=LO;different && a<HI;a+=4) {
                if(a>=SP-0x1000u && a<SP+64u) continue;
                uint32_t w;memcpy(&w,expected+a-LO,4);uint32_t g=MEM32(a);
                if(!equal_word(id,a,w,g)) {
                    if(differences<20) fprintf(stderr,"id=%u trial=%u ch=%u n=%u path=%u at=%08X lifted=%08X native=%08X\n",id,trial_no,ch,n,pass,a,w,g);
                    ++differences;
                }
            }
            if(differences)return 5;
            assert(equal_word(id,0x116e0b88u,expected_bias,MEM32(0x116e0b88)));
            check_exit(&want_exit,id,ch,n,pass?"production":"helper");
            if (!test_x87_same(&want_x87,&empty_changed)) {
                fprintf(stderr, "x87 mismatch mode=%u id=%u trial=%u pass=%u sp=%d top=%u/%u depth=%d/%d tags=%04x/%04x\n",
                        mode,id,trial_no,pass,g_fp_sp,lift32_top(),want_x87.top,g_fp_top,want_x87.depth,g_fpu_tw,want_x87.tags);
                for (unsigned i=0;i<8;++i) if (memcmp(&g_st[i],&want_x87.st[i],8) || g_st_i64[i]!=want_x87.shadow[i])
                    fprintf(stderr," ST%u=%a/%a shadow=%lld/%lld\n",i,g_st[i],want_x87.st[i],(long long)g_st_i64[i],(long long)want_x87.shadow[i]);
                abort();
            }
            if(trial_no%11u==0)assert(g_st[0]==1.25);
        }
#ifndef FMOD_TEST_X87_LOCALS
        empty_changed |= test_raw_empty_observed;
#endif
        empty_slot_trials += !!empty_changed;
    }
    printf("mode=%u empty-slot-payload-or-shadow-different trials=%u (either path)\n",mode,empty_slot_trials);
    test_cw=0;
    inline_cases(mode,before,expected);
    boundary_cases(mode);
    /* Unsupported layouts/control/parameter updates must be side-effect free. */
    for(unsigned id=0;id<3;++id) {
        setup(id,2,8,3,0); unsigned va=id==0?0x10fa6f7c:id==1?0x10fe896d:0x10fe8eaa;
        if(id==0) dsp_put(S+0x130, 600.0f);
        else if(id==1) MEM32(S+4)=IN+4;
        else MEM32(S+0x2d4)=MEM32(S+0x43c);
        memcpy(before,GPTR(LO),HI-LO); assert(!void_bs2_fmod_leaf(va)); assert(!memcmp(before,GPTR(LO),HI-LO));
        for(unsigned bad=0;bad<6;++bad) {
            setup(id,2,8,3,0);
            if(bad==0) MEM32(SP+(id==0?16u:id==1?8u:12u))=17u; /* unsupported channel count */
            if(bad==1) MEM32(SP+(id==0?12u:id==1?4u:16u))=65537u;
            if(bad==2) MEM32(SP+(id==1?12u:4u))=UINT32_MAX-3u; /* wrapping input */
            if(bad==3) {
                if(id==0) dsp_put(S+0x23c,0.0f);
                else if(id==1) MEM32(S+4)=SP;
                else MEM32(S+0x4c0)=5u; /* non-power-of-two ring */
            }
            if(bad==4) {
                if(id==0) dsp_put(S+0x12c,dsp_f(0x1154a630));
                else if(id==1) MEM32(S+4)=MONO+1u;
                else MEM32(S+0x3bc)=MEM32(S+0x39c)+1u;
            }
            if(bad==5) {
                if(id==0) dsp_put(S+0x12c,0.0f);
                else if(id==1) MEM32(SP+8)=0;
                else MEM32(SP+8)=IN+4u; /* partial in/out alias */
            }
            memcpy(before,GPTR(LO),HI-LO);
            assert(!void_bs2_fmod_leaf(va)); assert(!memcmp(before,GPTR(LO),HI-LO));
        }
        setup(id,2,8,3,0); g_fpu_cw=0xc7f;
        memcpy(before,GPTR(LO),HI-LO); assert(!void_bs2_fmod_leaf(va)); assert(!memcmp(before,GPTR(LO),HI-LO));
    }
    assert(!log_mismatches && !fmod_bad[0] && !fmod_bad[1] && !fmod_bad[2]);
    if(mode && trials>=256) for(unsigned id=0;id<3;++id) assert(accepted[id]>trials*85u/100u);
    for(unsigned id=0;id<3;++id) printf("mode=%u id=%u trials=%u accepted=%u lifted_ms=%.3f production_ms=%.3f verify_calls=%llu mismatches=%llu\n",mode,id,trials,accepted[id],times[id][0]/1e6,times[id][1]/1e6,(unsigned long long)fmod_calls[id],(unsigned long long)fmod_bad[id]);
    printf("PASS FMOD: %u random/edge trials, %u guarded fallbacks; mono..16ch, masks, 0/1/1024 frames, ring wrap, signed zero/denorm/Inf/NaN, in-place, ABI, modes, fallback\n",trials*3+128u+10u+524u,rejected);
    puts("PASS independent ramps: all 8 delay/gain/damping combinations per channel 1..8 and CW 0x27f/0x37f; helper AND production exits/memory checked");
    free(before); free(expected);
    return 0;
}
