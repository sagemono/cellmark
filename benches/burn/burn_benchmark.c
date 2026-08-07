#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <altivec.h>

#include <sys/spu_image.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>
#include <sys/ppu_thread.h>
#include <sys/timer.h>
#include <sys/time_util.h>

#include "stress_common.h"
#include "burn_benchmark.h"
#define ERR_BUFFER_ALLOC    1
#define ERR_IMG_IMPORT      2
#define ERR_GRP_CREATE      3
#define ERR_THR_INIT        4
#define ERR_GRP_START       5
#define ERR_TH1_CREATE      6

#define BURN_PEAK_SPE_GFLOPS    153.6f   // 6 x 25.6 SP-FMA
#define BURN_PEAK_XDR_GBPS      22.9f    // dma bench, 89% of pin rate
#define BURN_PEAK_EIB_GBPS      92.0f    // 2 of config-14's 3 pairs (4 EIB role SPEs)
#define BURN_PEAK_PPE_GFLOPS    23.5f    // vmx_fma, 20 chains
#define BURN_PEAK_PPE_ST_GBPS   5.0f     // L2-miss store path: the 2MB ring misses L2 every line by design (castouts ARE the XDR pressure)
#define BURN_PEAK_PPE_FPU       5.4f     // fp_scalar, 12 chains

#define VMX_BURST_ITERS         100000u
#define VMX_FLOPS_PER_BURST     ((uint64_t)VMX_BURST_ITERS * 160ULL)  // 20 madd x 8 flops per iter

#define EMA_ALPHA               0.15f

static const uint8_t g_burn_partner[BURN_NUM_SPES] = { 5, 4, 3, 2, 1, 0 };

extern const char _binary_spu_burn_elf_start[];

static uint64_t g_tb_freq     = 0;
static int      g_initialized = 0;

static sys_spu_image_t g_spu_img;
static int             g_image_loaded = 0;

static sys_spu_thread_group_t g_group;
static sys_spu_thread_t       g_threads[BURN_NUM_SPES];
static int                    g_group_active = 0;

static burn_params_t   g_params[BURN_NUM_SPES] __attribute__((aligned(128)));
static burn_progress_t g_progress[BURN_NUM_SPES] __attribute__((aligned(128)));
static uint32_t        g_stop_flag[32] __attribute__((aligned(128)));

static void    *g_dma_buffer    = NULL;
static uint32_t g_dma_buffer_sz = 0;
static uint8_t *g_atomic_line   = NULL;

static burn_results_summary_t g_summary;

static uint64_t g_last_flops  = 0;
static uint64_t g_last_xdr    = 0;
static uint64_t g_last_eib    = 0;
static uint64_t g_last_atomic = 0;
static uint64_t g_last_th1    = 0;
static uint64_t g_burn_start_tb = 0;
static uint64_t g_last_tick_tb  = 0;

//th1 
static volatile uint32_t g_th1_run   = 0;
static volatile uint32_t g_th1_alive = 0;
static volatile uint64_t g_th1_flops = 0;
static sys_ppu_thread_t  g_th1_thread;
static int               g_th1_created = 0;

#define TH1_BURST_ITERS  (64u * 1024u)

static double __attribute__((noinline)) th1_fpu_burst(uint32_t iters)
{
    volatile double mul_v = 0.9999, add_v = 1.0e-9;
    double mul = mul_v, add = add_v;
    double a0 = 1.01, a1 = 1.02, a2 = 1.03, a3 = 1.04;
    double a4 = 1.05, a5 = 1.06, a6 = 1.07, a7 = 1.08;
    double a8 = 1.09, a9 = 1.10, aa = 1.11, ab = 1.12;
    uint32_t i;
    for (i = 0; i < iters; i++) {
        a0 = a0 * mul + add; a1 = a1 * mul + add; a2 = a2 * mul + add;
        a3 = a3 * mul + add; a4 = a4 * mul + add; a5 = a5 * mul + add;
        a6 = a6 * mul + add; a7 = a7 * mul + add; a8 = a8 * mul + add;
        a9 = a9 * mul + add; aa = aa * mul + add; ab = ab * mul + add;
    }
    a0 += a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + aa + ab;
    __asm__ volatile ("" : "+f"(a0));
    return a0;
}

static void th1_entry(uint64_t arg)
{
    (void)arg;
    g_th1_alive = 1;
    for (;;) {
        if (g_th1_run == 2u) break;
        if (!g_th1_run) { sys_timer_usleep(20000); continue; }
        (void)th1_fpu_burst(TH1_BURST_ITERS);
        g_th1_flops += (uint64_t)TH1_BURST_ITERS * 24ULL;  // 12 fmadd = 24 flops per iter
    }
    g_th1_alive = 0;
    sys_ppu_thread_exit(0);
}

void burn_benchmark_init(uint64_t timebase_freq, void *dma_buffer, uint32_t dma_buffer_size)
{
    g_tb_freq     = timebase_freq;
    g_dma_buffer  = dma_buffer;
    g_dma_buffer_sz = (dma_buffer_size >= BURN_DMA_BUFFER_BYTES) ? BURN_DMA_BUFFER_BYTES : dma_buffer_size;

    if (!g_dma_buffer || g_dma_buffer_sz < BURN_DMA_BUFFER_BYTES) {
        printf("[burn] init: need %u MB DMA buffer (got %p, %u bytes) - burn disabled\n", (unsigned)(BURN_DMA_BUFFER_BYTES >> 20), g_dma_buffer, (unsigned)dma_buffer_size);
        g_initialized = 0;
        return;
    }
    g_atomic_line = memalign(128, 128);
    if (!g_atomic_line) { g_initialized = 0; return; }
    memset(g_atomic_line, 0, 128);

    g_initialized = 1;
    memset(&g_summary, 0, sizeof(g_summary));
    printf("[burn] init OK (inferno: 6 SPE compute+DMA+atomic, PPE TH0 VMX+store, TH1 FPU)\n");
}

const burn_results_summary_t *burn_get_results(void)
{
    return &g_summary;
}

static void record_failure(int step, int code)
{
    g_summary.last_err_step = step;
    g_summary.last_err_code = code;
    printf("[burn] FAIL step=%d code=0x%08x\n", step, (unsigned)code);
}

void burn_start(void)
{
    int      ret, i;

    if (!g_initialized || g_group_active) return;

    if (!g_image_loaded) {
        ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_burn_elf_start, SYS_SPU_IMAGE_PROTECT);
        if (ret != CELL_OK) {
            ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_burn_elf_start, SYS_SPU_IMAGE_DIRECT);
            if (ret != CELL_OK) { record_failure(ERR_IMG_IMPORT, ret); return; }
        }       g_image_loaded = 1;
    }

    if (!g_th1_created) {
        ret = sys_ppu_thread_create(&g_th1_thread, th1_entry, 0, 100, 65536, SYS_PPU_THREAD_CREATE_JOINABLE, "burn_th1");
        if (ret != CELL_OK) { record_failure(ERR_TH1_CREATE, ret); return; }
        g_th1_created = 1;
    }

    memset(g_progress, 0, sizeof(g_progress));
    memset(g_stop_flag, 0, sizeof(g_stop_flag));
    memset(&g_summary, 0, sizeof(g_summary));
    g_last_flops = g_last_xdr = g_last_eib = g_last_atomic = 0;
    g_last_th1 = g_th1_flops;
    *(volatile uint32_t *)g_atomic_line = 0;

    memset(g_params, 0, sizeof(g_params));
    for (i = 0; i < (int)BURN_NUM_SPES; i++) {
        g_params[i].spe_index    = (uint32_t)i;
        g_params[i].partner_idx  = (uint32_t)g_burn_partner[i];
        // SPEs 2,3 (config-14 pair 2-3) take the XDR role
        // the remaining two pairs 0-5 and 1-4 carry the EIB traffic
        g_params[i].role         = (i == 2 || i == 3) ? BURN_ROLE_XDR : BURN_ROLE_EIB;
        g_params[i].ea_stop_flag = (uint64_t)(uintptr_t)g_stop_flag;
        g_params[i].ea_progress  = (uint64_t)(uintptr_t)&g_progress[i];
        g_params[i].ea_dma_buffer= (uint64_t)(uintptr_t)g_dma_buffer + (uint64_t)i * BURN_SPE_XDR_WINDOW;
        g_params[i].ea_atomic    = (uint64_t)(uintptr_t)g_atomic_line;
    }

    {
        sys_spu_thread_group_attribute_t group_attr;
        sys_spu_thread_attribute_t       thread_attr;
        sys_spu_thread_argument_t        thread_args;

        sys_spu_thread_group_attribute_initialize(group_attr);
        sys_spu_thread_group_attribute_name(group_attr, "burn");
        ret = sys_spu_thread_group_create(&g_group, BURN_NUM_SPES, 100, &group_attr);
        if (ret != CELL_OK) { record_failure(ERR_GRP_CREATE, ret); return; }

        for (i = 0; i < (int)BURN_NUM_SPES; i++) {
            sys_spu_thread_attribute_initialize(thread_attr);
            sys_spu_thread_attribute_name(thread_attr, "burn_spe");

            memset(&thread_args, 0, sizeof(thread_args));
            thread_args.arg1 = (uint64_t)(uintptr_t)&g_params[i];

            ret = sys_spu_thread_initialize(&g_threads[i], g_group, i, &g_spu_img, &thread_attr, &thread_args);
            if (ret != CELL_OK) {
                record_failure(ERR_THR_INIT, ret);
                sys_spu_thread_group_destroy(g_group);
                return;
            }
        }

        ret = sys_spu_thread_group_start(g_group);
        if (ret != CELL_OK) {
            record_failure(ERR_GRP_START, ret);
            sys_spu_thread_group_destroy(g_group);
            return;
        }
    }

    g_th1_run = 1;
    g_group_active = 1;
    g_summary.running = 1;
    SYS_TIMEBASE_GET(g_burn_start_tb);
    g_last_tick_tb = g_burn_start_tb;
    printf("[burn] inferno running: 6 SPEs + both PPE threads\n");
}

void burn_stop(void)
{
    int cause, status;

    if (!g_group_active) return;

    g_th1_run = 0;
    g_stop_flag[0] = 1u;

    sys_spu_thread_group_terminate(g_group, 0);
    sys_spu_thread_group_join(g_group, &cause, &status);
    sys_spu_thread_group_destroy(g_group);

    g_group_active = 0;
    g_summary.running = 0;
    printf("[burn] stopped\n");
}

//th0
static void __attribute__((noinline)) vmx_burst(void)
{
    vector float mul = { 0.9999f, 0.9999f, 0.9999f, 0.9999f };
    vector float add = { 1.0e-7f, 2.0e-7f, 3.0e-7f, 4.0e-7f };
    vector float a0 = mul, a1 = add, a2 = mul, a3 = add, a4 = mul;
    vector float a5 = add, a6 = mul, a7 = add, a8 = mul, a9 = add;
    vector float aa = mul, ab = add, ac = mul, ad = add, ae = mul;
    vector float af = add, b0 = mul, b1 = add, b2 = mul, b3 = add;
    uint32_t i;

    for (i = 0; i < VMX_BURST_ITERS; i++) {
        a0 = vec_madd(a0, mul, add); a1 = vec_madd(a1, mul, add);
        a2 = vec_madd(a2, mul, add); a3 = vec_madd(a3, mul, add);
        a4 = vec_madd(a4, mul, add); a5 = vec_madd(a5, mul, add);
        a6 = vec_madd(a6, mul, add); a7 = vec_madd(a7, mul, add);
        a8 = vec_madd(a8, mul, add); a9 = vec_madd(a9, mul, add);
        aa = vec_madd(aa, mul, add); ab = vec_madd(ab, mul, add);
        ac = vec_madd(ac, mul, add); ad = vec_madd(ad, mul, add);
        ae = vec_madd(ae, mul, add); af = vec_madd(af, mul, add);
        b0 = vec_madd(b0, mul, add); b1 = vec_madd(b1, mul, add);
        b2 = vec_madd(b2, mul, add); b3 = vec_madd(b3, mul, add);
    }
    a0 = vec_add(vec_add(vec_add(a0, a1), vec_add(a2, a3)), vec_add(vec_add(a4, a5), vec_add(a6, a7)));
    a0 = vec_add(a0, vec_add(vec_add(a8, a9), vec_add(aa, ab)));
    a0 = vec_add(a0, vec_add(vec_add(ac, ad), vec_add(ae, af)));
    a0 = vec_add(a0, vec_add(vec_add(b0, b1), vec_add(b2, b3)));
    __asm__ volatile ("" : "+v"(a0));
}

static uint32_t g_st_off = 0;

static uint64_t __attribute__((noinline)) store_burst(void)
{
    uint8_t  *base = (uint8_t *)g_dma_buffer + BURN_PPE_ST_OFFSET;
    uintptr_t p    = (uintptr_t)(base + g_st_off);
    uint32_t  bytes = 256u * 1024u;
    uintptr_t end  = p + bytes;
    vector float vz = { 0.f, 0.f, 0.f, 0.f };

    for (; p < end; p += 128) {
        __asm__ __volatile__ ("dcbz 0,%0" : : "b"(p) : "memory");
        vec_st(vz, 0,  (float *)p);
        vec_st(vz, 16, (float *)p);
        vec_st(vz, 32, (float *)p);
        vec_st(vz, 48, (float *)p);
        vec_st(vz, 64, (float *)p);
        vec_st(vz, 80, (float *)p);
        vec_st(vz, 96, (float *)p);
        vec_st(vz, 112,(float *)p);
    }
    g_st_off = (g_st_off + bytes) & (BURN_PPE_ST_BYTES - 1u);
    return (uint64_t)bytes * 2u;   // dcbz line + stvx overwrite
}

#define BURN_EMA(field, v) \
    do { if (g_summary.field == 0.0f) g_summary.field = (v); \
         else g_summary.field = (1.0f - EMA_ALPHA) * g_summary.field + EMA_ALPHA * (v); } while (0)

void burn_tick(uint64_t tb_freq)
{
    uint64_t t_pre, t_mid, t_post;
    uint64_t flops_now = 0, xdr_now = 0, eib_now = 0, atomic_now = 0;
    uint64_t st_bytes;
    int      i;

    if (!g_group_active) return;

    for (i = 0; i < (int)BURN_NUM_SPES; i++) {
        flops_now  += g_progress[i].flops;
        xdr_now    += g_progress[i].xdr_bytes;
        eib_now    += g_progress[i].eib_bytes;
        atomic_now += g_progress[i].atomic_ok;
    }

    SYS_TIMEBASE_GET(t_pre);
    vmx_burst();
    SYS_TIMEBASE_GET(t_mid);
    st_bytes = store_burst();
    SYS_TIMEBASE_GET(t_post);

    {
        double dt_tick  = (double)(t_post - g_last_tick_tb) / (double)tb_freq;
        double dt_vmx   = (double)(t_mid - t_pre) / (double)tb_freq;
        double dt_store = (double)(t_post - t_mid) / (double)tb_freq;
        if (dt_tick < 1.0e-4 || dt_vmx < 1.0e-5 || dt_store < 1.0e-6) {
            g_last_tick_tb = t_post;
            return;
        }

        {
            uint64_t d_flops  = flops_now  - g_last_flops;
            uint64_t d_xdr    = xdr_now    - g_last_xdr;
            uint64_t d_eib    = eib_now    - g_last_eib;
            uint64_t d_atomic = atomic_now - g_last_atomic;
            uint64_t th1_now  = g_th1_flops;
            uint64_t d_th1    = th1_now    - g_last_th1;
            g_last_flops = flops_now;  g_last_xdr = xdr_now;
            g_last_eib = eib_now;      g_last_atomic = atomic_now;
            g_last_th1 = th1_now;

            BURN_EMA(spe_compute_gflops, (float)((double)d_flops  / (dt_tick * 1.0e9)));
            BURN_EMA(xdr_gbps,           (float)((double)d_xdr    / (dt_tick * 1.0e9)));
            BURN_EMA(eib_gbps,           (float)((double)d_eib    / (dt_tick * 1.0e9)));
            BURN_EMA(atomic_mops,        (float)((double)d_atomic / (dt_tick * 1.0e6)));
            BURN_EMA(ppe_vmx_gflops,     (float)((double)VMX_FLOPS_PER_BURST / (dt_vmx * 1.0e9)));
            BURN_EMA(ppe_st_gbps,        (float)((double)st_bytes / (dt_store * 1.0e9)));
            BURN_EMA(ppe_fpu_gflops,     (float)((double)d_th1    / (dt_tick * 1.0e9)));
        }

        g_summary.spe_compute_util = g_summary.spe_compute_gflops / BURN_PEAK_SPE_GFLOPS;
        g_summary.xdr_util         = g_summary.xdr_gbps           / BURN_PEAK_XDR_GBPS;
        g_summary.eib_util         = g_summary.eib_gbps           / BURN_PEAK_EIB_GBPS;
        g_summary.ppe_vmx_util     = g_summary.ppe_vmx_gflops     / BURN_PEAK_PPE_GFLOPS;
        g_summary.ppe_st_util      = g_summary.ppe_st_gbps        / BURN_PEAK_PPE_ST_GBPS;
        g_summary.ppe_fpu_util     = g_summary.ppe_fpu_gflops     / BURN_PEAK_PPE_FPU;

        {
            float u[6];
            double prod = 1.0;
            u[0] = g_summary.spe_compute_util; u[1] = g_summary.xdr_util;
            u[2] = g_summary.eib_util;         u[3] = g_summary.ppe_vmx_util;
            u[4] = g_summary.ppe_st_util;      u[5] = g_summary.ppe_fpu_util;
            for (i = 0; i < 6; i++) {
                float c = u[i];
                if (c > 1.5f) c = 1.5f;
                if (c < 1.0e-4f) c = 1.0e-4f;
                prod *= (double)c;
            }
            g_summary.saturation_score = (float)(pow(prod, 1.0 / 6.0) * 100.0);
        }

        g_summary.elapsed_sec = (double)(t_post - g_burn_start_tb) / (double)g_tb_freq;
        g_last_tick_tb = t_post;
    }
}
