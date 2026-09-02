#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/spu_image.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>
#include <sys/timer.h>
#include <sys/time_util.h>

#include "stress_common.h"
#include "dma_benchmark.h"
#include "pmu.h"

#include <cell/perf/performance.h>
static const pmu_event_t g_dma_pmu_events[] = {
    { CELL_PERF_SIGNAL_SPU_DUAL_INSTRUCTION_COMPLETED,  0, 0, "DUAL"  },
    { CELL_PERF_SIGNAL_SPU_PIPE0_INSTRUCTION_COMPLETED, 0, 0, "PIPE0" },
    { CELL_PERF_SIGNAL_SPU_TAG_COMPLETION_WAIT,         0, 0, "TAGW"  },
    { CELL_PERF_SIGNAL_SPU_CHANNEL_21_STALL,            0, 0, "CH21"  },
};

static const pmu_profile_t g_dma_pmu_profile = {
    g_dma_pmu_events,
    sizeof(g_dma_pmu_events) / sizeof(g_dma_pmu_events[0]),
    0, -1, "spu"
};

static const pmu_event_t g_dma_pmu_events_eib[] = {
    { CELL_PERF_SIGNAL_EIB_TWO_OR_THREE_DATA_RINGS_WERE_BUSY, 0, 0, "RING23" },
    { CELL_PERF_SIGNAL_EIB_ALL_DATA_RINGS_WERE_BUSY,          0, 0, "RING4"  },
    { CELL_PERF_SIGNAL_MIC_YAC0_READ_CMD_Q_FULL,              0, 0, "RDQFUL" },
    { CELL_PERF_SIGNAL_MIC_YAC0_WRITE_CMD_Q_FULL,             0, 0, "WRQFUL" },
};

static const pmu_profile_t g_dma_pmu_profile_eib = {
    g_dma_pmu_events_eib,
    sizeof(g_dma_pmu_events_eib) / sizeof(g_dma_pmu_events_eib[0]),
    -1, -1, "eib"
};

static pmu_result_t  g_dma_pmu_result;
static pmu_history_t g_dma_pmu_history;
static pmu_history_t g_dma_pmu_history_eib;
static int           g_dma_pmu_history_dir = -1;
static uint32_t      g_dma_pmu_log_counter = 0;
static uint32_t      g_dma_pmu_alt         = 0;

#define NUM_SPES                6
#define DMA_PER_SPE_WINDOW      (1024 * 1024)
#define DMA_BATCH_ITERATIONS    16384
#define DMA_CHUNK_SIZE_DEFAULT  16384u

#define DMA_QUEUE_DEPTH         8

extern const char _binary_spu_dma_elf_start[];

static uint64_t      g_tb_freq = 0;
static int           g_initialized = 0;

static dma_params_t  g_params [NUM_SPES] __attribute__((aligned(128)));
static dma_results_t g_results[NUM_SPES] __attribute__((aligned(128)));

static void    *g_xdr_region      = NULL;
static size_t   g_xdr_region_size = 0;

static sys_spu_image_t g_spu_img;
static int             g_image_loaded = 0;

extern void *cellmark_engine_shared_xdr_buffer(uint32_t *size_out);

void dma_benchmark_init(uint64_t timebase_freq)
{
    g_tb_freq = timebase_freq;
    g_initialized = 1;
}

static uint32_t g_xdr_avail = 0;

static int ensure_xdr_region(void)
{
    if (g_xdr_region) return 0;

    uint32_t shared_size = 0;
    void    *shared = cellmark_engine_shared_xdr_buffer(&shared_size);
    g_xdr_region_size = NUM_SPES * DMA_PER_SPE_WINDOW;
    if (shared && shared_size >= g_xdr_region_size) {
        g_xdr_region = shared;
        g_xdr_avail  = shared_size;
        return 0;
    }
    return -1;
}

const uint32_t dma_sweep_chunk_sizes[DMA_SWEEP_COUNT] = {
    32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u, 8192u, 16384u
};

#define DMA_SWEEP_TARGET_BYTES_PER_SPE   (64u * 1024u * 1024u)
#define DMA_SWEEP_MAX_ITERATIONS         (1u * 1024u * 1024u)

static dma_sweep_summary_t g_sweep_summary = { {0}, {0}, 0 };
static int      g_sweep_idx          = 0;
static uint32_t g_sweep_batches_here = 0;
#define DMA_SWEEP_BATCHES_PER_VALUE  4

static float run_group(int direction, uint32_t chunk_size, uint32_t iterations, int nspes, uint32_t mode,
                       void *base, uint32_t base_size, uint32_t window, uint32_t stride)
{
    sys_spu_thread_group_t   spu_group;
    sys_spu_thread_t         spu_threads[NUM_SPES];
    sys_spu_thread_group_attribute_t group_attr;
    sys_spu_thread_attribute_t        thread_attr;
    sys_spu_thread_argument_t         thread_args;
    uint64_t t0, t1;
    uint64_t total_bytes = 0;
    uint32_t max_ticks = 0;
    int      ret, i, cause, status;
    int      use_eib;

    if (!g_initialized || g_tb_freq == 0) return 0.0f;
    if (ensure_xdr_region() != 0)         return 0.0f;

    if (!g_image_loaded) {
        ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_dma_elf_start, SYS_SPU_IMAGE_PROTECT);
        if (ret != CELL_OK) {
            ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_dma_elf_start, SYS_SPU_IMAGE_DIRECT);
            if (ret != CELL_OK) return 0.0f;
        }       g_image_loaded = 1;
    }

    if (nspes < 1 || nspes > NUM_SPES) return 0.0f;
    if (!base) { base = g_xdr_region; base_size = g_xdr_avail; }
    if (!base || window == 0u || (uint64_t)nspes * window > (uint64_t)base_size) return 0.0f;

    sys_spu_thread_group_attribute_initialize(group_attr);
    sys_spu_thread_group_attribute_name(group_attr, "dma_bw");
    ret = sys_spu_thread_group_create(&spu_group, nspes, 100, &group_attr);
    if (ret != CELL_OK) return 0.0f;

    memset(g_params,  0, sizeof(g_params));
    memset(g_results, 0, sizeof(g_results));
    for (i = 0; i < nspes; i++) {
        g_params[i].ea_results     = (uint64_t)(uintptr_t)&g_results[i];
        g_params[i].ea_test_region = (uint64_t)(uintptr_t)base + (uint64_t)i * window;
        g_params[i].window_size    = window;
        g_params[i].iterations     = iterations;
        g_params[i].direction      = (uint32_t)direction;
        g_params[i].spe_index      = (uint32_t)i;
        g_params[i].queue_depth    = DMA_QUEUE_DEPTH;
        g_params[i].chunk_size     = chunk_size;
        g_params[i].mode           = mode;
        g_params[i].stride         = stride;
    }

    for (i = 0; i < nspes; i++) {
        sys_spu_thread_attribute_initialize(thread_attr);
        sys_spu_thread_attribute_name(thread_attr, "dma_bw_spe");

        memset(&thread_args, 0, sizeof(thread_args));
        thread_args.arg1 = (uint64_t)(uintptr_t)&g_params[i];

        ret = sys_spu_thread_initialize(&spu_threads[i], spu_group, i, &g_spu_img, &thread_attr, &thread_args);
        if (ret != CELL_OK) goto fail_group;
    }

    use_eib = (mode == 0u) ? (int)(g_dma_pmu_alt++ & 1u) : -1;
    if (use_eib > 0)      pmu_begin(&g_dma_pmu_profile_eib);
    else if (use_eib == 0) pmu_begin_spu(&g_dma_pmu_profile, (uint32_t)spu_threads[0], 0);
    SYS_TIMEBASE_GET(t0);

    ret = sys_spu_thread_group_start(spu_group);
    if (ret != CELL_OK) {
        if (use_eib >= 0) pmu_end_and_read(&g_dma_pmu_result);
        goto fail_group;
    }

    ret = sys_spu_thread_group_join(spu_group, &cause, &status);
    if (ret != CELL_OK) {
        if (use_eib >= 0) pmu_end_and_read(&g_dma_pmu_result);
        goto fail_group;
    }

    SYS_TIMEBASE_GET(t1);
    if (use_eib >= 0) pmu_end_and_read(&g_dma_pmu_result);
    else              g_dma_pmu_result.ok = 0;

    if (g_dma_pmu_result.ok) {
        const pmu_profile_t *prof = use_eib ? &g_dma_pmu_profile_eib : &g_dma_pmu_profile;
        pmu_history_t *hist       = use_eib ? &g_dma_pmu_history_eib : &g_dma_pmu_history;
        int key = (direction << 24) | (int)chunk_size;
        static int last_key = -1;
        if (key != last_key) {
            memset(&g_dma_pmu_history, 0, sizeof(g_dma_pmu_history));
            memset(&g_dma_pmu_history_eib, 0, sizeof(g_dma_pmu_history_eib));
            g_dma_pmu_history_dir = direction;
            g_dma_pmu_log_counter = 0;
            last_key = key;
        }
        pmu_history_push(hist, &g_dma_pmu_result);

        g_dma_pmu_log_counter++;
        if ((g_dma_pmu_log_counter & 0x3) < 2) {
            pmu_summary_t s;
            char tag[32];
            pmu_history_summary(hist, &s);
            snprintf(tag, sizeof(tag), "%s_%uB/%s", direction == DMA_DIR_PUT ? "dma_put" : "dma_get", (unsigned)chunk_size, prof->name);
            pmu_log_dump_summary(tag, prof, &s);
        }
    }

    for (i = 0; i < nspes; i++) {
        total_bytes += g_results[i].total_bytes;
        if (g_results[i].dec_ticks > max_ticks) max_ticks = g_results[i].dec_ticks;
    }

    sys_spu_thread_group_destroy(spu_group);

    {
        double secs = (mode == 1u && max_ticks > 0u) ? (double)max_ticks / (double)g_tb_freq : (double)(t1 - t0) / (double)g_tb_freq;
        if (secs <= 0.0) return 0.0f;
        return (float)((double)total_bytes / (secs * 1.0e6));
    }

fail_group:
    sys_spu_thread_group_destroy(spu_group);
    return 0.0f;
}

float dma_benchmark_run(int direction, uint32_t chunk_size, uint32_t iterations)
{
    return run_group(direction, chunk_size, iterations, NUM_SPES, 0u, NULL, 0u, DMA_PER_SPE_WINDOW, 0u);
}

const uint32_t dma_wset_windows[DMA_WSET_COUNT] = {
    256u * 1024u, 1024u * 1024u, 4096u * 1024u, 16384u * 1024u, 32768u * 1024u
};

#define DMA_WSET_BYTES_PER_SPE     (64u * 1024u * 1024u)
#define DMA_WSET_BATCHES_PER_CELL  2

static dma_wset_summary_t g_wset_summary;
static int      g_wset_idx          = 0;
static uint32_t g_wset_batches_here = 0;

static void    *g_pg64k_region = NULL;
static void    *g_pg1m_region  = NULL;
static uint32_t g_pg_region_sz = 0;

static dma_pgsz_summary_t g_pgsz_summary;

const uint32_t dma_stride_values[DMA_STRIDE_COUNT] = {
    128u, 256u, 512u, 1024u, 2048u, 4096u, 2176u
};

#define DMA_STRIDE_CHUNK           128u
#define DMA_STRIDE_BYTES_PER_SPE   (16u * 1024u * 1024u)
#define DMA_STRIDE_BATCHES_PER_CELL 2

static dma_stride_summary_t g_stride_summary;
static int      g_stride_idx          = 0;
static uint32_t g_stride_batches_here = 0;

void dma_set_pgsz_regions(void *p64k, void *p1m, uint32_t size)
{
    g_pg64k_region = p64k;
    g_pg1m_region  = p1m;
    g_pg_region_sz = size;
}

#define DMA_SAT_BYTES_PER_SPE     (64u * 1024u * 1024u)
#define DMA_SAT_CHUNK             16384u
#define DMA_SAT_BATCHES_PER_CELL  2

static const int g_sat_dirs[DMA_SAT_DIRS] = { DMA_DIR_GET, DMA_DIR_PUT, DMA_DIR_GETPUT };

static dma_sat_summary_t g_sat_summary;
static int      g_sat_dir           = 0;
static int      g_sat_spes          = 0;
static uint32_t g_sat_batches_here  = 0;

static dma_results_summary_t g_summary;

void dma_run_batch(int bench_id, uint64_t tb_freq)
{
    float    now;
    int      dir;
    uint32_t chunk;
    uint32_t iters;

    (void)tb_freq;

    if (bench_id == DMA_BENCH_STRIDE) {
        uint32_t st = dma_stride_values[g_stride_idx];
        uint32_t it = DMA_STRIDE_BYTES_PER_SPE / DMA_STRIDE_CHUNK;
        float    g, p;

        g_stride_summary.active_idx = g_stride_idx;

        g = run_group(DMA_DIR_GET, DMA_STRIDE_CHUNK, it, NUM_SPES, 1u, NULL, 0u, DMA_PER_SPE_WINDOW, st);
        p = run_group(DMA_DIR_PUT, DMA_STRIDE_CHUNK, it, NUM_SPES, 1u, NULL, 0u, DMA_PER_SPE_WINDOW, st);
        if (g > 0.0f && p > 0.0f) {
            uint32_t runs = g_stride_summary.runs[g_stride_idx];
            if (runs == 0) {
                g_stride_summary.get_mbps[g_stride_idx] = g;
                g_stride_summary.put_mbps[g_stride_idx] = p;
            } else {
                g_stride_summary.get_mbps[g_stride_idx] = 0.7f * g_stride_summary.get_mbps[g_stride_idx] + 0.3f * g;
                g_stride_summary.put_mbps[g_stride_idx] = 0.7f * g_stride_summary.put_mbps[g_stride_idx] + 0.3f * p;
            }
            g_stride_summary.runs[g_stride_idx] = runs + 1u;
        }

        g_stride_batches_here++;
        if (g_stride_batches_here >= DMA_STRIDE_BATCHES_PER_CELL) {
            g_stride_batches_here = 0;
            g_stride_idx = (g_stride_idx + 1) % DMA_STRIDE_COUNT;
        }
        return;
    }

    if (bench_id == DMA_BENCH_PGSZ) {
        uint32_t win = DMA_PER_SPE_WINDOW;
        uint32_t it  = DMA_WSET_BYTES_PER_SPE / DMA_SAT_CHUNK;
        float    g64, p64, g1m, p1m;

        if (!g_pg64k_region || !g_pg1m_region) return;

        g64 = run_group(DMA_DIR_GET, DMA_SAT_CHUNK, it, NUM_SPES, 1u, g_pg64k_region, g_pg_region_sz, win, 0u);
        p64 = run_group(DMA_DIR_PUT, DMA_SAT_CHUNK, it, NUM_SPES, 1u, g_pg64k_region, g_pg_region_sz, win, 0u);
        g1m = run_group(DMA_DIR_GET, DMA_SAT_CHUNK, it, NUM_SPES, 1u, g_pg1m_region,  g_pg_region_sz, win, 0u);
        p1m = run_group(DMA_DIR_PUT, DMA_SAT_CHUNK, it, NUM_SPES, 1u, g_pg1m_region,  g_pg_region_sz, win, 0u);

        if (g64 > 0.0f && p64 > 0.0f && g1m > 0.0f && p1m > 0.0f) {
            if (g_pgsz_summary.runs == 0) {
                g_pgsz_summary.get64k = g64; g_pgsz_summary.put64k = p64;
                g_pgsz_summary.get1m  = g1m; g_pgsz_summary.put1m  = p1m;
            } else {
                g_pgsz_summary.get64k = 0.7f * g_pgsz_summary.get64k + 0.3f * g64;
                g_pgsz_summary.put64k = 0.7f * g_pgsz_summary.put64k + 0.3f * p64;
                g_pgsz_summary.get1m  = 0.7f * g_pgsz_summary.get1m  + 0.3f * g1m;
                g_pgsz_summary.put1m  = 0.7f * g_pgsz_summary.put1m  + 0.3f * p1m;
            }
            g_pgsz_summary.runs++;
        }
        return;
    }

    if (bench_id == DMA_BENCH_WSET) {
        uint32_t win = dma_wset_windows[g_wset_idx];
        uint32_t it  = DMA_WSET_BYTES_PER_SPE / DMA_SAT_CHUNK;
        float    g, p;

        g_wset_summary.active_idx = g_wset_idx;

        g = run_group(DMA_DIR_GET, DMA_SAT_CHUNK, it, NUM_SPES, 1u, NULL, 0u, win, 0u);
        p = run_group(DMA_DIR_PUT, DMA_SAT_CHUNK, it, NUM_SPES, 1u, NULL, 0u, win, 0u);
        if (g > 0.0f && p > 0.0f) {
            uint32_t runs = g_wset_summary.runs[g_wset_idx];
            if (runs == 0) {
                g_wset_summary.get_mbps[g_wset_idx] = g;
                g_wset_summary.put_mbps[g_wset_idx] = p;
            } else {
                g_wset_summary.get_mbps[g_wset_idx] = 0.7f * g_wset_summary.get_mbps[g_wset_idx] + 0.3f * g;
                g_wset_summary.put_mbps[g_wset_idx] = 0.7f * g_wset_summary.put_mbps[g_wset_idx] + 0.3f * p;
            }
            g_wset_summary.runs[g_wset_idx] = runs + 1u;
        }

        g_wset_batches_here++;
        if (g_wset_batches_here >= DMA_WSET_BATCHES_PER_CELL) {
            g_wset_batches_here = 0;
            g_wset_idx = (g_wset_idx + 1) % DMA_WSET_COUNT;
        }
        return;
    }

    if (bench_id == DMA_BENCH_SATURATE) {
        uint32_t it = DMA_SAT_BYTES_PER_SPE / DMA_SAT_CHUNK;

        it &= ~1u;

        g_sat_summary.active_dir  = g_sat_dir;
        g_sat_summary.active_spes = g_sat_spes;

        now = run_group(g_sat_dirs[g_sat_dir], DMA_SAT_CHUNK, it, g_sat_spes + 1, 1u, NULL, 0u, DMA_PER_SPE_WINDOW, 0u);
        if (now > 0.0f) {
            float   *slot = &g_sat_summary.mbps[g_sat_dir][g_sat_spes];
            uint32_t runs =  g_sat_summary.runs[g_sat_dir][g_sat_spes];
            if (runs == 0) *slot = now;
            else           *slot = 0.7f * *slot + 0.3f * now;
            g_sat_summary.runs[g_sat_dir][g_sat_spes] = runs + 1u;
        }

        g_sat_batches_here++;
        if (g_sat_batches_here >= DMA_SAT_BATCHES_PER_CELL) {
            g_sat_batches_here = 0;
            g_sat_spes++;
            if (g_sat_spes >= DMA_SAT_MAX_SPES) {
                g_sat_spes = 0;
                g_sat_dir  = (g_sat_dir + 1) % DMA_SAT_DIRS;
            }
        }
        return;
    }

    if (bench_id == DMA_BENCH_SIZESWEEP) {
        chunk = dma_sweep_chunk_sizes[g_sweep_idx];
        iters = DMA_SWEEP_TARGET_BYTES_PER_SPE / chunk;
        if (iters > DMA_SWEEP_MAX_ITERATIONS) iters = DMA_SWEEP_MAX_ITERATIONS;
        if (iters < (uint32_t)DMA_QUEUE_DEPTH * 2u) iters = (uint32_t)DMA_QUEUE_DEPTH * 2u;

        g_sweep_summary.active_idx = g_sweep_idx;

        now = dma_benchmark_run(DMA_DIR_GET, chunk, iters);
        if (now > 0.0f) {
            float *slot = &g_sweep_summary.mbps[g_sweep_idx];
            uint32_t runs = g_sweep_summary.runs[g_sweep_idx];
            if (runs == 0) *slot = now;
            else           *slot = 0.7f * *slot + 0.3f * now;
            g_sweep_summary.runs[g_sweep_idx] = runs + 1u;
        }

        g_sweep_batches_here++;
        if (g_sweep_batches_here >= DMA_SWEEP_BATCHES_PER_VALUE) {
            g_sweep_batches_here = 0;
            g_sweep_idx = (g_sweep_idx + 1) % DMA_SWEEP_COUNT;
        }
        return;
    }

    if (bench_id == DMA_BENCH_PUT) dir = DMA_DIR_PUT;
    else                           dir = DMA_DIR_GET;

    now = dma_benchmark_run(dir, DMA_CHUNK_SIZE_DEFAULT, DMA_BATCH_ITERATIONS);
    if (now <= 0.0f) return;

    if (dir == DMA_DIR_GET) {
        if (g_summary.get_runs == 0) g_summary.get_mbps = now;
        else g_summary.get_mbps = 0.7f * g_summary.get_mbps + 0.3f * now;
        g_summary.get_runs++;
    } else {
        if (g_summary.put_runs == 0) g_summary.put_mbps = now;
        else g_summary.put_mbps = 0.7f * g_summary.put_mbps + 0.3f * now;
        g_summary.put_runs++;
    }
}

const dma_sweep_summary_t *dma_get_sweep_summary(void)
{
    return &g_sweep_summary;
}

const dma_sat_summary_t *dma_get_sat_summary(void)
{
    return &g_sat_summary;
}

const dma_wset_summary_t *dma_get_wset_summary(void)
{
    return &g_wset_summary;
}

const dma_pgsz_summary_t *dma_get_pgsz_summary(void)
{
    return &g_pgsz_summary;
}

const dma_stride_summary_t *dma_get_stride_summary(void)
{
    return &g_stride_summary;
}

const dma_results_summary_t *dma_get_results(void)
{
    return &g_summary;
}

void dma_get_pmu_summary(pmu_summary_t *out)
{
    pmu_history_summary(&g_dma_pmu_history, out);
}

const pmu_profile_t *dma_get_pmu_profile(void)
{
    return &g_dma_pmu_profile;
}