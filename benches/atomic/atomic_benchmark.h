#ifndef ATOMIC_BENCHMARK_H
#define ATOMIC_BENCHMARK_H

#include <stdint.h>

#define ATOMIC_MODE_TURN  0u
#define ATOMIC_MODE_FFA   1u

typedef struct {
    uint64_t ea_atomic;
    uint32_t iterations;
    uint32_t spe_index;
    uint32_t mode;
    uint32_t retries;
    uint32_t pad[26];
} __attribute__((aligned(128))) atomic_params_t;

#define ATOMIC_FFA_MIN_SPES  2
#define ATOMIC_FFA_MAX_SPES  6
#define ATOMIC_FFA_COUNT     (ATOMIC_FFA_MAX_SPES - ATOMIC_FFA_MIN_SPES + 1)

typedef struct {
    float    ns_per_bounce;
    float    rounds_per_sec_M;
    uint32_t runs;
    
    float    ffa_mops[ATOMIC_FFA_COUNT];       // successful putllc/sec, aggregate
    float    ffa_loss_pct[ATOMIC_FFA_COUNT];   // retries / (retries and successes)
    uint32_t ffa_runs[ATOMIC_FFA_COUNT];
} atomic_results_summary_t;

void atomic_benchmark_init(uint64_t timebase_freq);

float atomic_benchmark_run(uint32_t iterations_per_spe, int n_spes, uint32_t mode, float *loss_pct_out);

void atomic_run_batch(uint64_t tb_freq);

const atomic_results_summary_t *atomic_get_results(void);

#endif /* ATOMIC_BENCHMARK_H */