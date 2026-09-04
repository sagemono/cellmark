#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>

#include <sys/time_util.h>
#include <cell/pad.h>

#include "autobench.h"
#include "bench.h"
#include "cellmark.h"
#include "cellmark_engine.h"
#include "cellmark_version.h"
#include "render.h"
#include "stress_common.h"
#include "spu.h"

#include "ppe_benchmarks.h"
#include "dma_benchmark.h"
#include "eib_benchmark.h"
#include "atomic_benchmark.h"
#include "mbox_benchmark.h"
#include "branch_benchmark.h"
#include "pi_benchmark.h"
#include "fft_benchmark.h"
#include "nbody_benchmark.h"
#include "mandelbrot_benchmark.h"
#include "mandelbrot_rsx_benchmark.h"
#include "burn_benchmark.h"
#include "kleinian_benchmark.h"

extern uint32_t screen_width, screen_height;

extern spe_results_t spe_results[];
extern int           num_spes_active;

typedef struct {
    const char *suite;    
    const char *name;     
    const char *module_id;
    int         variant;  
    float       settle_s;
    float       measure_s;
    uint32_t    measure_frames;
} ab_step_t;

static const ab_step_t g_steps[] = {
    { "cell", "cell.sp",       "cell_compute", COMPUTE_SP_FMA,     2.0f, 6.0f },
    { "cell", "cell.dp",       "cell_compute", COMPUTE_DP_FMA,     2.0f, 6.0f },
    { "cell", "cell.int",      "cell_compute", COMPUTE_INT_MUL,    2.0f, 6.0f },
    { "cell", "cell.recip",    "cell_compute", COMPUTE_RECIP,      2.0f, 6.0f },
    { "cell", "cell.shuf",     "cell_compute", COMPUTE_SHUFFLE,    2.0f, 6.0f },
    { "cell", "cell.byte",     "cell_compute", COMPUTE_BYTE,       2.0f, 6.0f },
    { "cell", "cell.sfx",      "cell_compute", COMPUTE_SFX,        2.0f, 6.0f },
    { "cell", "cell.dual",     "cell_compute", COMPUTE_DUAL_ISSUE, 2.0f, 6.0f },
    { "workload", "wl.pi",     "workload", WORKLOAD_PI,    1.6f, 6.4f },
    { "workload", "wl.fft",    "workload", WORKLOAD_FFT,   1.0f, 5.0f },
    { "workload", "wl.nbody",  "workload", WORKLOAD_NBODY, 1.0f, 5.0f },
    { "mandelbrot", "mandelbrot", "mandelbrot", -1, 2.0f, 6.0f },
    { "kleinian",   "kleinian",   "kleinian",   -1, 2.0f, 8.0f },
    { "kbench", "kbench.fast",    "kleinian", 0, 2.0f, 90.0f, 180u },
    { "kbench", "kbench.default", "kleinian", 1, 2.0f, 90.0f,  90u },
    { "kbench", "kbench.quality", "kleinian", 2, 2.0f, 90.0f,  60u },
    { "kpre", "kpre.fast.on",    "kleinian", 10, 2.0f, 90.0f, 180u },
    { "kpre", "kpre.quality.on", "kleinian", 12, 2.0f, 90.0f,  60u },
    { "rsxmandel", "rsxm.branch", "mandelbrot_rsx", 0, 3.0f, 150.0f, 120u },
    { "rsxmandel", "rsxm.fixed",  "mandelbrot_rsx", 1, 3.0f, 150.0f, 120u },
    { "ppe", "ppe.vmx_fma",   "ppe", PPE_BENCH_VMX_FMA,   2.0f, 12.0f },
    { "ppe", "ppe.fp_scalar", "ppe", PPE_BENCH_FP_SCALAR, 1.5f, 5.0f },
    { "ppe", "ppe.fxu",       "ppe", PPE_BENCH_FXU,       1.5f, 5.0f },
    { "ppe", "ppe.smt",       "ppe", PPE_BENCH_SMT,       1.5f, 8.0f },
    { "ppe", "ppe.l1_bw",     "ppe", PPE_BENCH_L1_BW,     2.0f, 12.0f },
    { "ppe", "ppe.l2_bw",     "ppe", PPE_BENCH_L2_BW,     1.5f, 12.0f },
    { "ppe", "ppe.l1_lat",    "ppe", PPE_BENCH_L1_LAT,    1.5f, 5.0f },
    { "ppe", "ppe.l2_lat",    "ppe", PPE_BENCH_L2_LAT,    1.5f, 5.0f },
    { "ppe", "ppe.store",     "ppe", PPE_BENCH_STORE,     1.5f, 8.0f },
    { "ppe", "ppe.pgsz",      "ppe", PPE_BENCH_PGSZ,      1.5f, 8.0f },
    { "fabric", "fabric.pairs",    "fabric", EIB_BENCH_PAIRS,    2.0f, 6.0f },
    { "fabric", "fabric.saturate", "fabric", EIB_BENCH_SATURATE, 2.0f, 15.0f },
    { "fabric", "fabric.hotspot", "fabric", EIB_BENCH_HOTSPOT, 2.0f, 6.0f },
    { "fabric", "fabric.atomic",  "fabric", EIB_BENCH_ATOMIC,  2.0f, 6.0f },
    { "fabric", "fabric.mbox",    "fabric", EIB_BENCH_MBOX,    2.0f, 6.0f },
    { "fabric", "fabric.branch",  "fabric", EIB_BENCH_BRANCH,  2.0f, 5.0f },
    { "fabric", "fabric.ifetch",  "fabric", EIB_BENCH_IFETCH,  2.0f, 8.0f },
    { "dma", "dma.get", "dma", DMA_BENCH_GET, 2.0f, 6.0f },
    { "dma", "dma.put", "dma", DMA_BENCH_PUT, 2.0f, 6.0f },
    { "dma", "dma.saturate", "dma", DMA_BENCH_SATURATE, 2.0f, 20.0f },
    { "dma", "dma.wset", "dma", DMA_BENCH_WSET, 2.0f, 20.0f },
    { "dma", "dma.pgsz", "dma", DMA_BENCH_PGSZ, 2.0f, 20.0f },
    { "dma", "dma.stride", "dma", DMA_BENCH_STRIDE, 2.0f, 25.0f },
    { "burn", "burn", "burn", -1, 5.0f, 25.0f },
    { "score", "score.pi",     "workload",   WORKLOAD_PI,    1.6f, 6.4f },
    { "score", "score.fft",    "workload",   WORKLOAD_FFT,   1.0f, 8.0f },
    { "score", "score.nbody",  "workload",   WORKLOAD_NBODY, 1.0f, 5.0f },
    { "score", "score.mandel", "mandelbrot", -1,             2.0f, 12.0f },
    { "score", "score.klein",  "kleinian",   1,              2.0f, 15.0f },
};
#define AB_STEP_COUNT ((int)(sizeof(g_steps) / sizeof(g_steps[0])))

#define AB_PHASE_SETTLE  0
#define AB_PHASE_MEASURE 1

static int      g_enabled   = 0;
static int      g_step      = -1;
static int      g_phase     = AB_PHASE_SETTLE;
static uint64_t g_phase_tb  = 0;
static char     g_filter[256];

static uint64_t g_c_flops   = 0;
static uint32_t g_c_digits  = 0;
static uint32_t g_c_ffts    = 0;
static uint32_t g_c_pairs   = 0;
static uint32_t g_c_frames  = 0;
static double   g_klein_win_fps = 0.0;

static FILE       *g_ab_log = NULL;
static const char *g_ab_log_path = NULL;

static void ab_out(const char *fmt, ...)
{
    char    buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

    printf("%s", buf);
    if (g_ab_log) {
        fputs(buf, g_ab_log);
        fflush(g_ab_log);
    }
}

static uint64_t sum_spe_flops(void)
{
    uint64_t t = 0;
    int i;
    for (i = 0; i < num_spes_active; i++)
        t += spe_results[i].total_flops;
    return t;
}

static int step_enabled(const ab_step_t *s)
{
    if (g_filter[0] == '\0') return 1;
    return strstr(g_filter, s->suite) != NULL;
}

static void apply_variant(const ab_step_t *s)
{
    const bench_module_t *m;

    if (strcmp(s->module_id, "cell_compute") == 0) {
        m = cellmark_engine_current_module();
        if (m && m->stop) m->stop();
        current_compute = s->variant;
        current_mode    = compute_index_to_mode((uint32_t)s->variant);
        if (m && m->start) m->start();
    } else if (strcmp(s->module_id, "workload") == 0) {
        current_workload = s->variant;
    } else if (strcmp(s->module_id, "ppe") == 0) {
        current_ppe_bench = s->variant;
    } else if (strcmp(s->module_id, "fabric") == 0) {
        current_eib_bench = s->variant;
    } else if (strcmp(s->module_id, "dma") == 0) {
        current_dma_bench = s->variant;
    } else if (strcmp(s->module_id, "kleinian") == 0 && s->variant >= 0) {
        kleinian_set_prepass(s->variant >= 10);
        kleinian_set_quality((uint32_t)(s->variant % 10));
    } else if (strcmp(s->module_id, "mandelbrot_rsx") == 0 && s->variant >= 0) {
        mandelbrot_rsx_set_shader((uint32_t)s->variant);
    }
}

static uint32_t render_frame_count(const ab_step_t *s)
{
    if (strcmp(s->module_id, "kleinian") == 0)
        return kleinian_get_summary()->frames_rendered;
    if (strcmp(s->module_id, "mandelbrot_rsx") == 0)
        return mandelbrot_rsx_get_summary()->frames_rendered;
    return 0u;
}

static void begin_step(int idx)
{
    const ab_step_t *s = &g_steps[idx];
    static const char *cur_module = NULL;

    if (cur_module == NULL || strcmp(cur_module, s->module_id) != 0) {
        cellmark_engine_select(s->module_id);
        cur_module = s->module_id;
    }
    apply_variant(s);

    if (strcmp(s->module_id, "mandelbrot") == 0)
        mandelbrot_set_autopilot(1);
    else if (strcmp(s->module_id, "kleinian") == 0)
        kleinian_set_autopilot(1);
    else if (strcmp(s->module_id, "mandelbrot_rsx") == 0)
        mandelbrot_rsx_set_autopilot(1);

    g_phase = AB_PHASE_SETTLE;
    SYS_TIMEBASE_GET(g_phase_tb);
    ab_out("AUTOBENCH begin id=%s\n", s->name);
}

static void begin_measure(void)
{
    g_c_flops  = sum_spe_flops();
    g_c_digits = pi_get_results()->total_digits_run;
    g_c_ffts   = fft_get_results()->total_ffts_run;
    g_c_pairs  = nbody_get_results()->total_pairs_run;
    if (strcmp(g_steps[g_step].module_id, "mandelbrot") == 0)
        g_c_frames = mandelbrot_get_summary()->frames_rendered;
    else if (strcmp(g_steps[g_step].module_id, "kleinian") == 0 ||
             strcmp(g_steps[g_step].module_id, "mandelbrot_rsx") == 0) {
        if (g_steps[g_step].measure_frames) {
            if (strcmp(g_steps[g_step].module_id, "kleinian") == 0)
                kleinian_set_autopilot(1);
            else
                mandelbrot_rsx_set_autopilot(1);
        }
        g_c_frames = render_frame_count(&g_steps[g_step]);
    }
    g_phase = AB_PHASE_MEASURE;
    SYS_TIMEBASE_GET(g_phase_tb);
}


#define SCORE_REF_PI       321.2
#define SCORE_REF_FFT      725.74e6
#define SCORE_REF_NBODY    3978.0
#define SCORE_REF_MANDEL   2448.9
#define SCORE_REF_KLEIN    8.02

static void report_score(void)
{
    double s_pi  = (double)pi_get_results()->digits_per_sec      / SCORE_REF_PI;
    double s_fft = (double)fft_get_results()->points_per_sec     / SCORE_REF_FFT;
    double s_nb  = (double)nbody_get_results()->mpairs_per_sec   / SCORE_REF_NBODY;
    double s_mb  = (double)mandelbrot_get_summary()->miters_per_sec / SCORE_REF_MANDEL;
    double s_kl  = g_klein_win_fps / SCORE_REF_KLEIN;
    double prod  = s_pi * s_fft * s_nb * s_mb * s_kl;

    if (prod <= 0.0) {
        ab_out("AUTOBENCH result id=score CELLMARK=0 (a discipline reported zero)\n");
        return;
    }
    ab_out("AUTOBENCH result id=score CELLMARK=%.0f pi=%.0f fft=%.0f nbody=%.0f mandel=%.0f klein=%.0f\n", pow(prod, 1.0 / 5.0) * 1000.0, s_pi * 1000.0, s_fft * 1000.0, s_nb * 1000.0, s_mb * 1000.0, s_kl * 1000.0);
}

static void report_step(double dt)
{
    const ab_step_t *s = &g_steps[g_step];
    const char *id = s->name;

    if (strcmp(s->module_id, "cell_compute") == 0) {
        double gops = (double)(sum_spe_flops() - g_c_flops) / (dt * 1e9);
        ab_out("AUTOBENCH result id=%s gops=%.2f spes=%d\n", id, gops, num_spes_active);
    } else if (strcmp(s->module_id, "workload") == 0) {
        if (s->variant == WORKLOAD_PI) {
            const pi_results_summary_t *r = pi_get_results();
            double dps = (double)(r->total_digits_run - g_c_digits) / dt;
            ab_out("AUTOBENCH result id=%s digits_per_sec=%.2f ema=%.2f batch_ms=%.1f digits=%s\n", id, dps, r->digits_per_sec, r->ms_per_batch, r->last_digits_ascii);
        } else if (s->variant == WORKLOAD_FFT) {
            const fft_results_summary_t *r = fft_get_results();
            double fps = (double)(r->total_ffts_run - g_c_ffts) / dt;
            ab_out("AUTOBENCH result id=%s mpoints_per_sec=%.2f ema=%.2f selftest=%s err=%.2e\n", id, fps * (double)FFT_N / 1e6, r->points_per_sec / 1e6f, r->self_test_ok ? "PASS" : "FAIL", (double)r->self_test_max_err);
        } else {
            const nbody_results_summary_t *r = nbody_get_results();
            ab_out("AUTOBENCH result id=%s mpairs_per_sec=%.1f batch_ms=%.1f checksum=%.6e\n", id, r->mpairs_per_sec, r->ms_per_batch, (double)r->last_checksum);
        }
    } else if (strcmp(s->module_id, "mandelbrot") == 0) {
        const mandel_summary_t *r = mandelbrot_get_summary();
        double fps = (double)(r->frames_rendered - g_c_frames) / dt;
        ab_out("AUTOBENCH result id=%s fps=%.2f ms=%.2f miters=%.1f mpix=%.1f max_iter=%u\n", id, fps, r->ms_per_frame, r->miters_per_sec, r->mpix_per_sec, (unsigned)r->max_iter);
    } else if (strcmp(s->module_id, "kleinian") == 0) {
        const klein_summary_t *r = kleinian_get_summary();
        uint32_t frames = r->frames_rendered - g_c_frames;
        double fps = (double)frames / dt;
        g_klein_win_fps = fps;
        ab_out("AUTOBENCH result id=%s fps=%.2f ms=%.2f msteps=%.1f mde=%.1f res=%ux%u steps=%u\n", id, fps, r->ms_per_frame, r->msteps_per_sec, r->mde_per_sec, (unsigned)r->render_w, (unsigned)r->render_h, (unsigned)r->max_steps);
        if (s->measure_frames)
            ab_out("AUTOBENCH info id=%s frames=%u wall_ms=%.0f shade_pct=%.0f dma_pct=%.0f\n", id, (unsigned)frames, dt * 1000.0, (double)r->shade_pct, (double)r->dma_pct);
    } else if (strcmp(s->module_id, "mandelbrot_rsx") == 0) {
        const mandel_rsx_summary_t *r = mandelbrot_rsx_get_summary();
        uint32_t frames = r->frames_rendered - g_c_frames;
        uint32_t iters  = r->max_iter < 255u ? r->max_iter : 255u;
        double fps = (double)frames / dt;

        double miters_full = fps * (double)screen_width * (double)screen_height * (double)iters / 1e6;
        ab_out("AUTOBENCH result id=%s fps=%.2f ms=%.2f miters_full=%.0f iter=%u res=%ux%u\n", id, fps, r->ms_per_frame, miters_full, (unsigned)iters, (unsigned)screen_width, (unsigned)screen_height);
        if (s->measure_frames)
            ab_out("AUTOBENCH info id=%s frames=%u wall_ms=%.0f\n", id, (unsigned)frames, dt * 1000.0);
    } else if (strcmp(s->module_id, "ppe") == 0) {
        const ppe_results_t *r = ppe_get_results();
        switch (s->variant) {
        case PPE_BENCH_VMX_FMA:
            ab_out("AUTOBENCH result id=%s gflops=%.2f c12=%.2f c16=%.2f c24=%.2f\n", id, r->vmx_gflops, r->vmx_gflops_c12, r->vmx_gflops_c16, r->vmx_gflops_c24);
            break;
        case PPE_BENCH_SMT:
            ab_out("AUTOBENCH result id=%s same_aggr=%.2f same_x=%.2f cross_fp=%.2f cross_fxu=%.2f cross_x=%.2f runs=%u\n", id, r->smt_same_aggr_gflops, r->smt_same_scaling, r->smt_cross_fp_gflops, r->smt_cross_fxu_gops, r->smt_cross_scaling, (unsigned)r->smt_runs);
            break;
        case PPE_BENCH_FP_SCALAR: ab_out("AUTOBENCH result id=%s gflops=%.2f\n", id, r->fp_scalar_gflops); break;
        case PPE_BENCH_FXU:       ab_out("AUTOBENCH result id=%s gops=%.2f\n", id, r->fxu_gops); break;
        case PPE_BENCH_L1_BW:     ab_out("AUTOBENCH result id=%s gbps=%.2f fxu_gbps=%.2f\n", id, r->l1_gbps, r->l1_fxu_gbps); break;
        case PPE_BENCH_L2_BW:     ab_out("AUTOBENCH result id=%s gbps=%.2f fxu_gbps=%.2f\n", id, r->l2_gbps, r->l2_fxu_gbps); break;
        case PPE_BENCH_L1_LAT:    ab_out("AUTOBENCH result id=%s ns=%.2f\n", id, r->l1_lat_ns); break;
        case PPE_BENCH_L2_LAT:    ab_out("AUTOBENCH result id=%s ns=%.2f\n", id, r->l2_lat_ns); break;
        case PPE_BENCH_STORE:
            ab_out("AUTOBENCH result id=%s vmx28k=%.2f vmx400k=%.2f fxu400k=%.2f dcbz=%.2f cold28k=%.2f\n", id, r->st28k_vmx_gbps, r->st400k_vmx_gbps, r->st400k_fxu_gbps, r->st_dcbz_gbps, r->st28k_cold_vmx_gbps);
            break;
        case PPE_BENCH_PGSZ:
            ab_out("AUTOBENCH result id=%s lat64k=%.1f lat1m=%.1f bw64k=%.2f bw1m=%.2f\n", id, r->pg64k_lat_ns, r->pg1m_lat_ns, r->pg64k_gbps, r->pg1m_gbps);
            break;
        }
    } else if (strcmp(s->module_id, "fabric") == 0) {
        if (s->variant == EIB_BENCH_PAIRS) {
            ab_out("AUTOBENCH result id=%s gbps=%.2f\n", id, eib_get_results()->pairs_get_mbps / 1000.0f);
        } else if (s->variant == EIB_BENCH_SATURATE) {
            const eib_sat_summary_t *r = eib_get_sat_summary();
            int c;
            ab_out("AUTOBENCH result id=%s best_cfg=%d best=%.2f base=%.2f getput=%.2f\n", id, r->best_idx, r->mbps[r->best_idx] / 1000.0f, r->mbps[0] / 1000.0f, r->getput_mbps / 1000.0f);
            ab_out("AUTOBENCH info id=%s cfgs_a=", id);
            for (c = 0; c < 9; c++) ab_out("%.1f%s", r->mbps[c] / 1000.0f, c < 8 ? "," : "\n");
            ab_out("AUTOBENCH info id=%s cfgs_b=", id);
            for (c = 9; c < EIB_SAT_CONFIGS; c++) ab_out("%.1f%s", r->mbps[c] / 1000.0f, c < EIB_SAT_CONFIGS - 1 ? "," : "\n");
        } else if (s->variant == EIB_BENCH_HOTSPOT) {
            ab_out("AUTOBENCH result id=%s gbps=%.2f\n", id, eib_get_results()->hotspot_mbps / 1000.0f);
        } else if (s->variant == EIB_BENCH_ATOMIC) {
            const atomic_results_summary_t *r = atomic_get_results();
            ab_out("AUTOBENCH result id=%s ns_per_bounce=%.1f mrounds=%.2f ffa2=%.2f ffa4=%.2f ffa6=%.2f loss2=%.0f loss6=%.0f\n", id, r->ns_per_bounce, r->rounds_per_sec_M, r->ffa_mops[0], r->ffa_mops[2], r->ffa_mops[4], r->ffa_loss_pct[0], r->ffa_loss_pct[4]);
        } else if (s->variant == EIB_BENCH_MBOX) {
            const mbox_results_summary_t *r = mbox_get_results();
            ab_out("AUTOBENCH result id=%s ns_roundtrip=%.0f\n", id, r->ns_per_roundtrip);
        } else if (s->variant == EIB_BENCH_IFETCH) {
            const ifetch_results_summary_t *r = ifetch_get_results();
            ab_out("AUTOBENCH result id=%s even=%.3f odd=%.3f dual=%.3f hbrp=%.3f hbrp_gain=%.3f\n", id,
                   r->even_cpi, r->odd_cpi, r->dual_cpi, r->hbrp_cpi,
                   r->hbrp_cpi > 0.0f ? r->odd_cpi / r->hbrp_cpi : 0.0f);
        } else {
            const branch_results_summary_t *r = branch_get_results();
            ab_out("AUTOBENCH result id=%s hinted=%.1f unhinted=%.1f penalty=%.1f speedup=%.2f\n", id, r->hinted_cyc_per_iter, r->unhinted_cyc_per_iter, r->mispredict_penalty_cyc, r->speedup);
        }
    } else if (strcmp(s->module_id, "dma") == 0) {
        if (s->variant == DMA_BENCH_SATURATE) {
            const dma_sat_summary_t *r = dma_get_sat_summary();
            static const char *dn[DMA_SAT_DIRS] = { "get", "put", "getput" };
            int d, n;
            ab_out("AUTOBENCH result id=%s get6=%.2f put6=%.2f getput6=%.2f\n", id, r->mbps[0][DMA_SAT_MAX_SPES - 1] / 1000.0f, r->mbps[1][DMA_SAT_MAX_SPES - 1] / 1000.0f, r->mbps[2][DMA_SAT_MAX_SPES - 1] / 1000.0f);
            for (d = 0; d < DMA_SAT_DIRS; d++) {
                ab_out("AUTOBENCH info id=%s %s=", id, dn[d]);
                for (n = 0; n < DMA_SAT_MAX_SPES; n++)
                    ab_out("%.2f%s", r->mbps[d][n] / 1000.0f, n < DMA_SAT_MAX_SPES - 1 ? "," : "\n");
            }
        } else if (s->variant == DMA_BENCH_STRIDE) {
            const dma_stride_summary_t *r = dma_get_stride_summary();
            int n;
            ab_out("AUTOBENCH result id=%s get128=%.2f get2048=%.2f get2176=%.2f ratio=%.3f\n", id, r->get_mbps[0] / 1000.0f, r->get_mbps[4] / 1000.0f, r->get_mbps[6] / 1000.0f, r->get_mbps[0] > 0.0f ? r->get_mbps[4] / r->get_mbps[0] : 0.0f);
            ab_out("AUTOBENCH info id=%s strides=", id);
            for (n = 0; n < DMA_STRIDE_COUNT; n++)
                ab_out("%u%s", (unsigned)dma_stride_values[n], n < DMA_STRIDE_COUNT - 1 ? "," : "\n");
            ab_out("AUTOBENCH info id=%s get=", id);
            for (n = 0; n < DMA_STRIDE_COUNT; n++)
                ab_out("%.2f%s", r->get_mbps[n] / 1000.0f, n < DMA_STRIDE_COUNT - 1 ? "," : "\n");
            ab_out("AUTOBENCH info id=%s put=", id);
            for (n = 0; n < DMA_STRIDE_COUNT; n++)
                ab_out("%.2f%s", r->put_mbps[n] / 1000.0f, n < DMA_STRIDE_COUNT - 1 ? "," : "\n");
        } else if (s->variant == DMA_BENCH_PGSZ) {
            const dma_pgsz_summary_t *r = dma_get_pgsz_summary();
            ab_out("AUTOBENCH result id=%s get64k=%.2f get1m=%.2f put64k=%.2f put1m=%.2f ratio_get=%.3f ratio_put=%.3f\n", id, r->get64k / 1000.0f, r->get1m / 1000.0f, r->put64k / 1000.0f, r->put1m / 1000.0f, r->get64k > 0.0f ? r->get1m / r->get64k : 0.0f, r->put64k > 0.0f ? r->put1m / r->put64k : 0.0f);
        } else if (s->variant == DMA_BENCH_WSET) {
            const dma_wset_summary_t *r = dma_get_wset_summary();
            int n;
            ab_out("AUTOBENCH result id=%s get16m=%.2f get32m=%.2f put16m=%.2f put32m=%.2f\n", id, r->get_mbps[3] / 1000.0f, r->get_mbps[4] / 1000.0f, r->put_mbps[3] / 1000.0f, r->put_mbps[4] / 1000.0f);
            ab_out("AUTOBENCH info id=%s get=", id);
            for (n = 0; n < DMA_WSET_COUNT; n++)
                ab_out("%.2f%s", r->get_mbps[n] / 1000.0f, n < DMA_WSET_COUNT - 1 ? "," : "\n");
            ab_out("AUTOBENCH info id=%s put=", id);
            for (n = 0; n < DMA_WSET_COUNT; n++)
                ab_out("%.2f%s", r->put_mbps[n] / 1000.0f, n < DMA_WSET_COUNT - 1 ? "," : "\n");
        } else {
            const dma_results_summary_t *r = dma_get_results();
            if (s->variant == DMA_BENCH_GET)
                ab_out("AUTOBENCH result id=%s gbps=%.2f\n", id, r->get_mbps / 1000.0f);
            else
                ab_out("AUTOBENCH result id=%s gbps=%.2f\n", id, r->put_mbps / 1000.0f);
        }
    } else if (strcmp(s->module_id, "burn") == 0) {
        const burn_results_summary_t *r = burn_get_results();
        ab_out("AUTOBENCH result id=%s score=%.1f spe_gf=%.1f xdr=%.2f eib=%.1f\n", id, r->saturation_score, r->spe_compute_gflops, r->xdr_gbps, r->eib_gbps);
        ab_out("AUTOBENCH result id=%s.ppe vmx=%.2f st=%.2f fpu=%.2f atomic_mops=%.2f err=%d/0x%x\n", id, r->ppe_vmx_gflops, r->ppe_st_gbps, r->ppe_fpu_gflops, r->atomic_mops, r->last_err_step, (unsigned)r->last_err_code);
    }
}

static int next_enabled_step(int from)
{
    int i;
    for (i = from + 1; i < AB_STEP_COUNT; i++)
        if (step_enabled(&g_steps[i])) return i;
    return -1;
}

void autobench_init(void)
{
    FILE *f = fopen("/app_home/autobench.cfg", "r");
    if (!f) f = fopen("/dev_hdd0/cellmark/autobench.cfg", "r");
    if (!f) return;

    memset(g_filter, 0, sizeof(g_filter));
    fread(g_filter, 1, sizeof(g_filter) - 1, f);
    fclose(f);

    g_enabled = 1;

    {
        static const char *cand[] = {
            AUTOBENCH_RESULT_PATH,
            "/dev_hdd0/cellmark/cellmark_results.txt", 
            "/app_home/cellmark_results.txt"
        };
        unsigned ci;
        for (ci = 0; ci < sizeof(cand) / sizeof(cand[0]); ci++) {
            g_ab_log = fopen(cand[ci], "w");
            if (g_ab_log) { g_ab_log_path = cand[ci]; break; }
        }
    }

    ab_out("AUTOBENCH armed filter='%s'\n", g_filter);
    ab_out("AUTOBENCH host cellmark=%s build=%s clock=%.2fGHz spes=%d res=%ux%u\n",
           CELLMARK_VERSION,
#ifdef CELLMARK_DECR
           "decr",
#else
           "retail",
#endif
           (double)tb_frequency * 40.0 / 1.0e9, num_spes_active,
           (unsigned)screen_width, (unsigned)screen_height);
    if (g_ab_log)
        ab_out("AUTOBENCH results_file %s\n", g_ab_log_path);
    else
        ab_out("AUTOBENCH note no writable results path, TTY only\n");
}

static void ab_finish(void)
{
    ab_out("AUTOBENCH done\n");
    if (g_ab_log) {
        fclose(g_ab_log);
        g_ab_log = NULL;
        printf("AUTOBENCH results written to %s\n", g_ab_log_path);
    }
}

int autobench_active(void)
{
    return g_enabled;
}

int autobench_tick(uint64_t tb_freq)
{
    uint64_t now;
    double   in_phase;
    const ab_step_t *s;

    if (!g_enabled) return 0;

    if (g_step < 0) {
        g_step = next_enabled_step(-1);
        if (g_step < 0) { ab_finish(); return 1; }
        begin_step(g_step);
        return 0;
    }

    s = &g_steps[g_step];

    if (strcmp(s->module_id, "mandelbrot") == 0 || strcmp(s->module_id, "kleinian") == 0)
        pad_held1 |= CELL_PAD_CTRL_UP;

    SYS_TIMEBASE_GET(now);
    in_phase = (double)(now - g_phase_tb) / (double)tb_freq;

    if (g_phase == AB_PHASE_SETTLE) {
        if (in_phase >= (double)s->settle_s)
            begin_measure();
        return 0;
    }

    {
        int done = (in_phase >= (double)s->measure_s);
        if (s->measure_frames &&
            render_frame_count(s) - g_c_frames >= s->measure_frames)
            done = 1;
        if (!done) return 0;
    }
    {
        int next;
        report_step(in_phase);
        next = next_enabled_step(g_step);
        if (strcmp(s->suite, "score") == 0 &&
            (next < 0 || strcmp(g_steps[next].suite, "score") != 0))
            report_score();
        g_step = next;
        if (g_step < 0) { ab_finish(); return 1; }
        begin_step(g_step);
    }
    return 0;
}
