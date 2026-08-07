/*
 * ppe_benchmarks.h - PPE (PowerPC) core benchmark declarations
 */
#ifndef PPE_BENCHMARKS_H
#define PPE_BENCHMARKS_H

#include <stdint.h>

#include "pmu.h"

typedef struct {
    float vmx_gflops;       /* VMX FMA throughput (20 chains, the shipped kernel) */
    float vmx_gflops_c12;   /* same kernel at 12 chains (sweep) */
    float vmx_gflops_c16;   /* 16 chains */
    float vmx_gflops_c24;   /* 24 chains */
    float l1_gbps;          /* L1 cache read bandwidth (VMX 16B loads) */
    float l2_gbps;          /* L2 cache read bandwidth (VMX 16B loads) */
    float l1_fxu_gbps;      /* L1 read BW, scalar 8B ld (Sony table: FXU beats VMX) */
    float l2_fxu_gbps;      /* L2 read BW, scalar 8B ld */
    float st28k_vmx_gbps;   /* store BW, stvx into 28KB (L1 is write-through - expect ~= 400KB) */
    float st400k_vmx_gbps;  /* store BW, stvx into 400KB (L2) */
    float st400k_fxu_gbps;  /* store BW, scalar std into 400KB */
    float st_dcbz_gbps;     /* dcbz128 line-fill rate into 400KB */
    float st28k_cold_vmx_gbps; /* stvx into 28KB with L1 dcbf-evicted first (causal hit-penalty test) */
    float pg64k_lat_ns;     /* 8MB pointer chase on 64K pages (D-ERAT reach 4MB) */
    float pg1m_lat_ns;      /* same chase on 1M pages (reach 64MB) - delta = translation cost */
    float pg64k_gbps;       /* 8MB dcbt-stream read on 64K pages */
    float pg1m_gbps;        /* same on 1M pages */
    float l1_lat_ns;        /* L1 pointer-chase latency */
    float l2_lat_ns;        /* L2 pointer-chase latency */
    float fp_scalar_gflops; /* scalar double FMA throughput (FPU) */
    float fxu_gops;         /* FXU integer add throughput */

    float smt_same_aggr_gflops;
    float smt_same_scaling;
    float smt_cross_fp_gflops;
    float smt_cross_fxu_gops;
    float smt_cross_scaling;
    uint32_t smt_runs;
} ppe_results_t;

void ppe_benchmarks_init(void);
void ppe_pgsz_set_regions(void *p64k, void *p1m);   /* 8MB each, call before heap is exhausted */
void ppe_run_batch(int bench_id, uint64_t tb_freq);
const ppe_results_t *ppe_get_results(void);

const pmu_result_t  *ppe_get_pmu_result(void);
const pmu_profile_t *ppe_get_pmu_profile(void);

void ppe_get_pmu_summary(pmu_summary_t *out);

#endif