#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/spu_image.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>
#include <sys/timer.h>
#include <sys/time_util.h>

#include "stress_common.h"
#include "atomic_benchmark.h"
#include "pmu.h"

#include <cell/perf/performance.h>

static const pmu_event_t g_atomic_pmu_events[] = {
    { CELL_PERF_SIGNAL_ATOMIC_PUTLLC_OR_PUTLLUC_IS_SUCCESSFUL,     0, 0, "PUTOK"  },
    { CELL_PERF_SIGNAL_ATOMIC_PUTLLC_OR_PUTLLUC_GETS_RETRY_RESPONSE,0, 0, "PUTRTY" },
    { CELL_PERF_SIGNAL_ATOMIC_LOAD_GETS_RETRY_RESPONSE,            0, 0, "LDRTY"  },
    { CELL_PERF_SIGNAL_ATOMIC_LOAD_HITS_CACHE,                     0, 0, "LDHIT"  },
};

static const pmu_profile_t g_atomic_pmu_profile = {
    g_atomic_pmu_events,
    sizeof(g_atomic_pmu_events) / sizeof(g_atomic_pmu_events[0]),
    0, -1, "ato"
};

static pmu_result_t  g_atomic_pmu_result;
static pmu_history_t g_atomic_pmu_history;
static uint32_t      g_atomic_pmu_log_counter = 0;

#define NUM_SPES   ATOMIC_FFA_MAX_SPES

extern const char _binary_spu_atomic_elf_start[];

static uint64_t g_tb_freq     = 0;
static int      g_initialized = 0;

static atomic_params_t g_params[NUM_SPES] __attribute__((aligned(128)));

// shared atomic line, 128 B aligned, in heap so its a real EA
static uint8_t        *g_atomic_line     = NULL;
static sys_spu_image_t g_spu_img;
static int             g_image_loaded    = 0;

void atomic_benchmark_init(uint64_t timebase_freq)
{
    g_tb_freq     = timebase_freq;
    g_initialized = 1;
}

static int ensure_line(void)
{
    if (g_atomic_line) return 0;
    g_atomic_line = memalign(128, 128);
    if (!g_atomic_line) return -1;
    memset(g_atomic_line, 0, 128);
    return 0;
}

float atomic_benchmark_run(uint32_t iterations_per_spe, int n_spes, uint32_t mode, float *loss_pct_out)
{
    sys_spu_thread_group_t              spu_group;
    sys_spu_thread_t                    spu_threads[NUM_SPES];
    sys_spu_thread_group_attribute_t    group_attr;
    sys_spu_thread_attribute_t          thread_attr;
    sys_spu_thread_argument_t           thread_args;
    uint64_t t0, t1;
    int      ret, i, cause, status;

    if (loss_pct_out) *loss_pct_out = 0.0f;
    if (n_spes < 2 || n_spes > NUM_SPES)  return 0.0f;
    if (!g_initialized || g_tb_freq == 0) return 0.0f;
    if (ensure_line() != 0)               return 0.0f;

    // reset the shared counter
    // SPE 0 has parity 0 and goes first
    *(volatile uint32_t *)g_atomic_line = 0;

    if (!g_image_loaded) {
        ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_atomic_elf_start, SYS_SPU_IMAGE_PROTECT);
        if (ret != CELL_OK) {
            ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_atomic_elf_start, SYS_SPU_IMAGE_DIRECT);
            if (ret != CELL_OK) return 0.0f;
        }       g_image_loaded = 1;
    }

    sys_spu_thread_group_attribute_initialize(group_attr);
    sys_spu_thread_group_attribute_name(group_attr, "atomic_bw");
    ret = sys_spu_thread_group_create(&spu_group, n_spes, 100, &group_attr);
    if (ret != CELL_OK) return 0.0f;

    memset(g_params, 0, sizeof(g_params));
    for (i = 0; i < n_spes; i++) {
        g_params[i].ea_atomic  = (uint64_t)(uintptr_t)g_atomic_line;
        g_params[i].iterations = iterations_per_spe;
        g_params[i].spe_index  = (uint32_t)i;
        g_params[i].mode       = mode;
    }

    for (i = 0; i < n_spes; i++) {
        sys_spu_thread_attribute_initialize(thread_attr);
        sys_spu_thread_attribute_name(thread_attr, "atomic_spe");

        memset(&thread_args, 0, sizeof(thread_args));
        thread_args.arg1 = (uint64_t)(uintptr_t)&g_params[i];

        ret = sys_spu_thread_initialize(&spu_threads[i], spu_group, i, &g_spu_img, &thread_attr, &thread_args);
        if (ret != CELL_OK) goto fail_group;
    }

    pmu_begin_spu(&g_atomic_pmu_profile, (uint32_t)spu_threads[0], (uint32_t)spu_threads[1]);
    SYS_TIMEBASE_GET(t0);

    ret = sys_spu_thread_group_start(spu_group);
    if (ret != CELL_OK) { pmu_end_and_read(&g_atomic_pmu_result); goto fail_group; }
    ret = sys_spu_thread_group_join(spu_group, &cause, &status);
    if (ret != CELL_OK) { pmu_end_and_read(&g_atomic_pmu_result); goto fail_group; }

    SYS_TIMEBASE_GET(t1);
    pmu_end_and_read(&g_atomic_pmu_result);

    if (g_atomic_pmu_result.ok) {
        pmu_history_push(&g_atomic_pmu_history, &g_atomic_pmu_result);
        g_atomic_pmu_log_counter++;
        if ((g_atomic_pmu_log_counter & 0x3) == 0) {
            pmu_summary_t s;
            pmu_history_summary(&g_atomic_pmu_history, &s);
            pmu_log_dump_summary("atomic", &g_atomic_pmu_profile, &s);
        }
    }

    sys_spu_thread_group_destroy(spu_group);

    {
        // total putllc rounds = sum of all SPEs completed counts. each successful round transfers the line once between caches, so total transfers = total rounds
        uint64_t total_rounds  = 0;
        uint64_t total_retries = 0;
        double   secs = (double)(t1 - t0) / (double)g_tb_freq;
        for (i = 0; i < n_spes; i++) {
            total_rounds  += g_params[i].iterations;
            total_retries += g_params[i].retries;
        }
        if (secs <= 0.0 || total_rounds == 0) return 0.0f;

        if (loss_pct_out && (total_rounds + total_retries) > 0)
            *loss_pct_out = 100.0f * (float)total_retries / (float)(total_rounds + total_retries);

        if (mode == ATOMIC_MODE_FFA)
            return (float)((double)total_rounds / (secs * 1.0e6));  // Mops aggregate
        return (float)((secs * 1.0e9) / (double)total_rounds);      // ns per bounce
    }

fail_group:
    sys_spu_thread_group_destroy(spu_group);
    return 0.0f;
}

static atomic_results_summary_t g_summary;
static int g_ffa_idx = 0;

#define ATOMIC_ITERATIONS_PER_SPE   (256u * 1024u) // 50 - 100ms a batch
#define ATOMIC_FFA_ITERATIONS       (64u * 1024u)  // per SPE; retries inflate wall time under contention

void atomic_run_batch(uint64_t tb_freq)
{
    float ns, mops, loss;
    int   n, slot;

    (void)tb_freq;

    ns = atomic_benchmark_run(ATOMIC_ITERATIONS_PER_SPE, 2, ATOMIC_MODE_TURN, 0);
    if (ns > 0.0f) {
        if (g_summary.runs == 0) g_summary.ns_per_bounce = ns;
        else g_summary.ns_per_bounce = 0.7f * g_summary.ns_per_bounce + 0.3f * ns;
        g_summary.rounds_per_sec_M = 1000.0f / g_summary.ns_per_bounce;
        g_summary.runs++;
    }

    // one contention point per batch, rotating N
    n    = ATOMIC_FFA_MIN_SPES + g_ffa_idx;
    slot = g_ffa_idx;
    g_ffa_idx = (g_ffa_idx + 1) % ATOMIC_FFA_COUNT;

    mops = atomic_benchmark_run(ATOMIC_FFA_ITERATIONS, n, ATOMIC_MODE_FFA, &loss);
    if (mops > 0.0f) {
        if (g_summary.ffa_runs[slot] == 0) {
            g_summary.ffa_mops[slot]     = mops;
            g_summary.ffa_loss_pct[slot] = loss;
        } else {
            g_summary.ffa_mops[slot]     = 0.7f * g_summary.ffa_mops[slot]     + 0.3f * mops;
            g_summary.ffa_loss_pct[slot] = 0.7f * g_summary.ffa_loss_pct[slot] + 0.3f * loss;
        }
        g_summary.ffa_runs[slot]++;
    }
}

const atomic_results_summary_t *atomic_get_results(void)
{
    return &g_summary;
}