#ifndef BURN_BENCHMARK_H
#define BURN_BENCHMARK_H

#include <stdint.h>

#define BURN_NUM_SPES           6u
#define BURN_DMA_BUFFER_BYTES   (16u * 1024u * 1024u)
#define BURN_DMA_CHUNK_BYTES    (16u * 1024u)

#define BURN_SPE_XDR_WINDOW     (2u * 1024u * 1024u)
#define BURN_PPE_ST_OFFSET      (12u * 1024u * 1024u)
#define BURN_PPE_ST_BYTES       (2u * 1024u * 1024u)

#define BURN_ROLE_EIB   0u
#define BURN_ROLE_XDR   1u

typedef struct {
    uint32_t spe_index;
    uint32_t partner_idx;
    uint32_t role;
    uint32_t pad1;
    uint64_t ea_stop_flag;
    uint64_t ea_progress;
    uint64_t ea_dma_buffer;
    uint64_t ea_atomic;
    uint32_t pad[20];
} __attribute__((aligned(128))) burn_params_t;

typedef struct {
    uint64_t flops;
    uint64_t xdr_bytes;
    uint64_t eib_bytes;
    uint64_t atomic_ok;
    uint64_t pad[12];
} __attribute__((aligned(128))) burn_progress_t;

typedef struct {
    float    spe_compute_gflops;
    float    xdr_gbps;
    float    eib_gbps;
    float    atomic_mops;
    float    ppe_vmx_gflops;
    float    ppe_st_gbps;
    float    ppe_fpu_gflops;       /* TH1 */
    float    spe_compute_util;
    float    xdr_util;
    float    eib_util;
    float    ppe_vmx_util;
    float    ppe_st_util;
    float    ppe_fpu_util;
    float    saturation_score;
    double   elapsed_sec;
    uint32_t running;
    int      last_err_step;
    int      last_err_code;
} burn_results_summary_t;

#ifndef __SPU__
void burn_benchmark_init(uint64_t timebase_freq, void *dma_buffer, uint32_t dma_buffer_size);
void burn_start(void);
void burn_stop(void);
void burn_tick(uint64_t tb_freq);
const burn_results_summary_t *burn_get_results(void);
#endif

#endif /* BURN_BENCHMARK_H */