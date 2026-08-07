/*
 * ppe_benchmarks.c - PPE (PowerPC core) benchmark implementations
 *
 * Benchmarks:
 *   VMX FMA   - vmaddfp throughput, 6 independent chains, 4-lane SIMD
 *               loop unrolled 8x to amortize branch overhead (~96% efficiency)
 *   L1 Read   - sequential VMX loads from 28KB (L1-resident) buffer
 *               loads issued ahead of accumulation to hide 7-cycle latency
 *   L2 Read   - sequential VMX loads from 400KB (L2-resident) buffer
 *   L1 Latency - random pointer chase through 14KB (L1-resident) array
 *   L2 Latency - random pointer chase through 256KB (L2-resident) array
 *
 * all results use EMA (a=0.1) for stable display.
 * all benchmarks run synchronously in the PPE main thread.
 * SPUs are stopped while on the PPE page for clean measurements.
 */

#include <altivec.h>
#include <sys/time_util.h>
#include <sys/ppu_thread.h>
#include <sys/timer.h>
#include <sys/memory.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "stress_common.h"
#include "ppe_benchmarks.h"
#include "pmu.h"

#include <cell/perf/performance.h>

#define PPE_PMU_PROFILE_COUNT      6
#define PPE_PMU_ROTATE_SECONDS  3.0   /* dwell per profile before switching */

#ifdef PPE_PMU_DEEP
#define PPE_PMU_ROTATE_COUNT    PPE_PMU_PROFILE_COUNT
#else
#define PPE_PMU_ROTATE_COUNT    3
#endif

static const pmu_event_t g_ppe_pmu_events_issue[] = {
    { CELL_PERF_SIGNAL_PPU_TH0_TWO_PPC_INSTRUCTIONS_COMPLETED,    0, 0, "DUAL"   },
    { CELL_PERF_SIGNAL_PPU_TH0_ISSUE_STALL_DUE_TO_REG_DEPENDENCY, 0, 0, "RAW"    },
    { CELL_PERF_SIGNAL_PPU_TH0_L1_DCACHE_MISS,                    0, 0, "L1MISS" },
    { CELL_PERF_SIGNAL_PPU_TH0_LOAD_HIT_STORE,                    0, 0, "LHS"    },
};

static const pmu_event_t g_ppe_pmu_events_branch[] = {
    { CELL_PERF_SIGNAL_PPU_TH0_BRANCH_INSTRUCTION_COMPLETED,      0, 0, "BR"     },
    { CELL_PERF_SIGNAL_PPU_TH0_BRANCH_MISPREDICTION,              0, 0, "MISPRED"},
    { CELL_PERF_SIGNAL_PPU_TH0_INSTRUCTION_FLUSH,                 0, 0, "IFLUSH" },
    { CELL_PERF_SIGNAL_PPU_TH0_FLUSH_DUE_TO_STORE_QUEUE_FULL,     0, 0, "SQFULL" },
};

static const pmu_event_t g_ppe_pmu_events_mem[] = {
    { CELL_PERF_SIGNAL_L2_HIT,                                    0, 0, "L2HIT"  },
    { CELL_PERF_SIGNAL_L2_MISS,                                   0, 0, "L2MISS" },
    { CELL_PERF_SIGNAL_MIC_YAC0_READ_CMD_DISPATCHED,              0, 0, "XDR_RD" },
    { CELL_PERF_SIGNAL_MIC_YAC0_WRITE_CMD_DISPATCHED,             0, 0, "XDR_WR" },
};

static const pmu_event_t g_ppe_pmu_events_vsu[] = {
    { CELL_PERF_SIGNAL_PPU_TH0_VIQ_STALL,                               0, 0, "VIQ"    },
    { CELL_PERF_SIGNAL_PPU_TH0_VIQ_STALL_DUE_TO_REG_DEPENDENCY,         0, 0, "VIQRAW" },
    { CELL_PERF_SIGNAL_PPU_TH0_DISPATCH_BLOCKED,                        0, 0, "DISPBLK"},
    { CELL_PERF_SIGNAL_PPU_TH0_VMX_FLOAT_PIPELINE_INSTRUCTION_COMPLETED,0, 0, "VMXFP"  },
};

static const pmu_event_t g_ppe_pmu_events_lsu[] = {
    { CELL_PERF_SIGNAL_PPU_TH0_VMX_LOAD_INSTRUCTION_COMPLETED,          0, 0, "VMXLD"  },
    { CELL_PERF_SIGNAL_PPU_TH0_ISSUE_STALL,                             0, 0, "ISTALL" },
    { CELL_PERF_SIGNAL_PPU_TH0_INSTRUCTION_BUFFER_EMPTY,                0, 0, "IBUFMT" },
    { CELL_PERF_SIGNAL_PPU_TH0_TWO_INSTRUCTIONS_ISSUED_AT_SAME_TIME,    0, 0, "DUALISS"},
};

static const pmu_event_t g_ppe_pmu_events_l2rc[] = {
    { CELL_PERF_SIGNAL_L2_MISS,        0, 0, "L2MISS" },
    { CELL_PERF_SIGNAL_L2_ALL_RC_BUSY, 0, 0, "RCBUSY" },
    { CELL_PERF_SIGNAL_L2_LOAD_MISS,   0, 0, "LDMISS" },
    { CELL_PERF_SIGNAL_L2_ALL_CO_BUSY, 0, 0, "COBUSY" },
};

static const pmu_profile_t g_ppe_pmu_profiles[PPE_PMU_PROFILE_COUNT] = {
    { g_ppe_pmu_events_issue,  4, -1, -1, "issue"  },
    { g_ppe_pmu_events_branch, 4, -1, -1, "branch" },
    { g_ppe_pmu_events_mem,    4, -1, -1, "mem"    },
    { g_ppe_pmu_events_l2rc,   4, -1, -1, "l2rc"   },
    { g_ppe_pmu_events_vsu,    4, -1, -1, "vsu"    },
    { g_ppe_pmu_events_lsu,    4, -1, -1, "lsu"    },
};

static pmu_result_t  g_ppe_pmu_result;
static pmu_history_t g_ppe_pmu_histories[PPE_PMU_PROFILE_COUNT];
static int           g_ppe_pmu_profile_idx     = 0;
static uint64_t      g_ppe_pmu_last_rotate_tb  = 0;
static int           g_ppe_pmu_history_bench   = -1; // which bench filled the history; reset all profiles when this changes
static uint32_t      g_ppe_pmu_log_counter     = 0;  // throttle TTY spam

/* dcbt prefetch into L1+L2 (th=0). vec_dst is a no-op on cell per ibm, so dcbt is the right primitive */
static inline void prefetch_l1l2(const void *p)
{
    __asm__ __volatile__ ("dcbt 0,%0" : : "r"(p));
}

/* ----------------------------------------------------------------
 * buffer sizes
 * ---------------------------------------------------------------- */

/* L1 buffer: 28KB, leaves room for stack/code in 32KB L1 */
#define L1_BUF_VECS     (28 * 1024 / 16)    /* 1792 x vector float */

/* L2 buffer: 400KB, exceeds 32KB L1, fits in 512KB L2 */
#define L2_BUF_VECS     (400 * 1024 / 16)   /* 25600 x vector float */

/* L1 latency: 3584 entries * 8B (void*) = 28KB - L1-resident */
#define LAT_L1_COUNT    3584

/* L2 latency: 32768 entries * 8B (void*) = 256KB - L2-resident, exceeds L1 */
#define LAT_L2_COUNT    32768

/* batch sizes */
#define VMX_ITERS       (2 * 1024 * 1024)   /* 2M vmaddfp each batch (8x unrolled) */
#define L1_PASSES       512                  /* 512 passes * 28KB = 14MB */
#define L2_PASSES       32                   /* 32 passes * 400KB = 12.5MB */
#define LAT_CHASES      524288               /* 512K chases per batch */
#define FP_SCALAR_ITERS (1 * 1024 * 1024)    /* 1M iters * 12 chains * 4 unroll = 48M fmadd */
#define FXU_ITERS       (2 * 1024 * 1024)    /* 2M iters * 8 chains * 8 unroll = 128M add */

/* EMA smoothing factor (a for new sample) */
#define EMA_ALPHA       0.10f

static vector float __attribute__((aligned(128))) l1_buf[L1_BUF_VECS];
static vector float __attribute__((aligned(128))) l2_buf[L2_BUF_VECS];

/* pointer chase arrays: each entry holds the address of the next entry in the cycle

* inner chase compiles to `ld; bdnz` (2 insns, 4-cycle dependency) instead of the index based `rlwinm; extsw; add; lwz; bdnz` (5 insns, 7 cycle dependency). 
*
* on PPE that is the difference between ~12.5 cycles per chase and ~4 cycles per chase
*/
static void *lat_l1_ptrs[LAT_L1_COUNT] __attribute__((aligned(128)));
static void *lat_l2_ptrs[LAT_L2_COUNT] __attribute__((aligned(128)));

static ppe_results_t g_results;

/*
 * Sattolo cycle: single cycle visiting all N elements
 * differs from fisher-yates: j in [0, i-1] instead of [0, i].
*/
static void build_sattolo(void **buf, int count)
{
    uint32_t seed = 0xDEADBEEF;
    int i, j;
    /* identity start: each slot points to itself */
    for (i = 0; i < count; i++) buf[i] = &buf[i];
    /* shuffle into a single cycle */
    for (i = count - 1; i > 0; i--) {
        seed = seed * 1664525u + 1013904223u;
        j = (int)(seed % (uint32_t)i);   /* j in [0, i-1] */
        {
            void *t = buf[i];
            buf[i] = buf[j];
            buf[j] = t;
        }
    }
}

/* ----------------------------------------------------------------
 * ppe_benchmarks_init - fill buffers with non-trivial data
 * ---------------------------------------------------------------- */
void ppe_benchmarks_init(void)
{
    int i;
    for (i = 0; i < L1_BUF_VECS; i++) {
        l1_buf[i] = (vector float){
            (float)(i + 1), (float)(i + 2),
            (float)(i + 3), (float)(i + 4)};
    }
    for (i = 0; i < L2_BUF_VECS; i++) {
        l2_buf[i] = (vector float){
            (float)(i + 1), (float)(i + 2),
            (float)(i + 3), (float)(i + 4)};
    }
    build_sattolo(lat_l1_ptrs, LAT_L1_COUNT);
    build_sattolo(lat_l2_ptrs, LAT_L2_COUNT);
}

// hand scheduled read loop: 512 B per iteration as 32 dual issue pairs
// 
// every pair is (vaddfp slot 0, lvx slot 1) - the allowed order, since an LSU op in slot 0 stalls a VXU op 
// in slot 1 (PPE-UM 10.5.2), which is what gcc's load-burst schedule kept hitting
// 
// 16 accumulators, 16 data registers. vaddfp is 12-cycle latency
//
// Table 10-2 exactly like vmaddfp, so the original 4 accumulators reused a register every 4 cycles and capped 
// issue at 4/12 - which is precisely the 0.287 loads/cycle the PMU measured, and the whole of the "unexplained" L1 gap:
// 
//    4 accumulators   L1 13.58 GB/s   L2 11.85
//   16 accumulators   L1 18.58        L2 14.12
//   20 accumulators   L1 17.97        L2 13.70   (data regs cut to 12)
// 
// 16 is the measured optimum: past it the accumulators can only bebought by starving the load registers, and that costs 
// more than theextra spacing gains.
// 
// the four bases sit 128 B apart and step by 512 mid-iteration, >= 8 pairs before their next use, so the 4-cycle FXU->load address bubble never lands
// 
// the l2 variant rides 4 dcbt in slot 1 at +1024 B: 
// a faster consumer needs a longer prefetch lead, not a shorter one.
// 
#define BW_PAIR(add_, ld_) add_ "\n\t" ld_ "\n\t"
#define BW_ZERO16 \
        "vxor 16,16,16\n\t" "vxor 17,17,17\n\t" "vxor 18,18,18\n\t" "vxor 19,19,19\n\t" \
        "vxor 20,20,20\n\t" "vxor 21,21,21\n\t" "vxor 22,22,22\n\t" "vxor 23,23,23\n\t" \
        "vxor 24,24,24\n\t" "vxor 25,25,25\n\t" "vxor 26,26,26\n\t" "vxor 27,27,27\n\t" \
        "vxor 28,28,28\n\t" "vxor 29,29,29\n\t" "vxor 30,30,30\n\t" "vxor 31,31,31\n\t" \
        "vxor 0,0,0\n\t" "vxor 1,1,1\n\t" "vxor 2,2,2\n\t" "vxor 3,3,3\n\t" \
        "vxor 4,4,4\n\t" "vxor 5,5,5\n\t" "vxor 6,6,6\n\t" "vxor 7,7,7\n\t" \
        "vxor 8,8,8\n\t" "vxor 9,9,9\n\t" "vxor 10,10,10\n\t" "vxor 11,11,11\n\t" \
        "vxor 12,12,12\n\t" "vxor 13,13,13\n\t" "vxor 14,14,14\n\t" "vxor 15,15,15\n\t" \

#define BW_ASM_BODY(ALIGN, TAIL) \
        "mtctr   %[cnt]\n\t" \
        BW_ZERO16 \
        ALIGN \
        "0:\n\t" \
        BW_PAIR("vaddfp 16,16,0", "lvx 0,0,%[ra]") \
        BW_PAIR("vaddfp 17,17,1", "lvx 1,%[o16],%[ra]") \
        BW_PAIR("vaddfp 18,18,2", "lvx 2,%[o32],%[ra]") \
        BW_PAIR("vaddfp 19,19,3", "lvx 3,%[o48],%[ra]") \
        BW_PAIR("vaddfp 20,20,4", "lvx 4,%[o64],%[ra]") \
        BW_PAIR("vaddfp 21,21,5", "lvx 5,%[o80],%[ra]") \
        BW_PAIR("vaddfp 22,22,6", "lvx 6,%[o96],%[ra]") \
        BW_PAIR("vaddfp 23,23,7", "lvx 7,%[o112],%[ra]") \
        BW_PAIR("addi %[ra],%[ra],512", "lvx 8,0,%[rb]") \
        BW_PAIR("vaddfp 25,25,9", "lvx 9,%[o16],%[rb]") \
        BW_PAIR("vaddfp 26,26,10", "lvx 10,%[o32],%[rb]") \
        BW_PAIR("vaddfp 27,27,11", "lvx 11,%[o48],%[rb]") \
        BW_PAIR("vaddfp 28,28,12", "lvx 12,%[o64],%[rb]") \
        BW_PAIR("vaddfp 29,29,13", "lvx 13,%[o80],%[rb]") \
        BW_PAIR("vaddfp 30,30,14", "lvx 14,%[o96],%[rb]") \
        BW_PAIR("vaddfp 31,31,15", "lvx 15,%[o112],%[rb]") \
        BW_PAIR("addi %[rb],%[rb],512", "lvx 0,0,%[rc]") \
        BW_PAIR("vaddfp 17,17,1", "lvx 1,%[o16],%[rc]") \
        BW_PAIR("vaddfp 18,18,2", "lvx 2,%[o32],%[rc]") \
        BW_PAIR("vaddfp 19,19,3", "lvx 3,%[o48],%[rc]") \
        BW_PAIR("vaddfp 20,20,4", "lvx 4,%[o64],%[rc]") \
        BW_PAIR("vaddfp 21,21,5", "lvx 5,%[o80],%[rc]") \
        BW_PAIR("vaddfp 22,22,6", "lvx 6,%[o96],%[rc]") \
        BW_PAIR("vaddfp 23,23,7", "lvx 7,%[o112],%[rc]") \
        BW_PAIR("addi %[rc],%[rc],512", "lvx 8,0,%[rd]") \
        BW_PAIR("vaddfp 25,25,9", "lvx 9,%[o16],%[rd]") \
        BW_PAIR("vaddfp 26,26,10", "lvx 10,%[o32],%[rd]") \
        BW_PAIR("vaddfp 27,27,11", "lvx 11,%[o48],%[rd]") \
        BW_PAIR("vaddfp 28,28,12", "lvx 12,%[o64],%[rd]") \
        BW_PAIR("vaddfp 29,29,13", "lvx 13,%[o80],%[rd]") \
        BW_PAIR("vaddfp 30,30,14", "lvx 14,%[o96],%[rd]") \
        BW_PAIR("vaddfp 31,31,15", "lvx 15,%[o112],%[rd]") \
        TAIL \
        "vaddfp 16,16,17\n\t" "vaddfp 18,18,19\n\t" "vaddfp 20,20,21\n\t" \
        "vaddfp 22,22,23\n\t" "vaddfp 24,24,25\n\t" "vaddfp 26,26,27\n\t" \
        "vaddfp 28,28,29\n\t" "vaddfp 30,30,31\n\t" "vaddfp 16,16,18\n\t" \
        "vaddfp 20,20,22\n\t" "vaddfp 24,24,26\n\t" "vaddfp 28,28,30\n\t" \
        "vaddfp 16,16,20\n\t" "vaddfp 24,24,28\n\t" "vaddfp 16,16,24\n\t" \
        "stvx    16,0,%[sink]\n\t"

#define BW_TAIL_L1 \
        BW_PAIR("addi %[rd],%[rd],512", "bdnz 0b")

#define BW_TAIL_L2 \
        BW_PAIR("addi %[rd],%[rd],512", "dcbt %[o1024],%[ra]") \
        BW_PAIR("nop",                  "dcbt %[o1024],%[rb]") \
        BW_PAIR("nop",                  "dcbt %[o1024],%[rc]") \
        BW_PAIR("nop",                  "dcbt %[o1024],%[rd]") \
        "bdnz    0b\n\t"

#define BW_ASM_OPS \
        : [ra] "+b" (ra), [rb] "+b" (rb), [rc] "+b" (rc), [rd] "+b" (rd) \
        : [cnt] "r" (iters), [sink] "b" (sinkp), \
          [o16] "b" (16), [o32] "b" (32), [o48] "b" (48), \
          [o64] "b" (64), [o80] "b" (80), [o96] "b" (96), \
          [o112] "b" (112), [o1024] "b" (1024) \
        : "ctr", "memory", \
          "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", \
          "v10", "v11", "v12", "v13", "v14", "v15", "v16", "v17", \
          "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", \
          "v26", "v27", "v28", "v29", "v30", "v31"

static vector float bw_sink __attribute__((aligned(16)));

static void __attribute__((noinline)) bw_read_pass_l1(const vector float *buf, uint32_t bytes, vector float *sinkp)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (BW_ASM_BODY("", BW_TAIL_L1) BW_ASM_OPS);
}

static void __attribute__((noinline)) bw_read_pass_l2(const vector float *buf, uint32_t bytes, vector float *sinkp)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (BW_ASM_BODY(".balign 16\n\t", BW_TAIL_L2) BW_ASM_OPS);
}

// scalar 8B ld` variant of the same loop
//
// Sony's own table CBE-Overview Table 1# says FXU 8 B loads sustain 23.3 GB/s from L1 while VMX 16 B loads reach 10.1 
// scalar allegedly beats vector despite half the data per instruction 
//
// same shape as the vector loop: (add slot 0, ld slot 1) pairs, 8 accumulators on a 2-cycle add and 8 data regs
// reused every 8 pairs, so no dependency is closer than 8 cycles
//
// 64 loads x 8 B = 512 B per iteration, bases 128 B apart. */

#define BWS_PAIR(a_, l_) a_ "\n\t" l_ "\n\t"
#define BWS_ZERO \
        "li 14,0\n\t" "li 15,0\n\t" "li 16,0\n\t" "li 17,0\n\t" \
        "li 18,0\n\t" "li 19,0\n\t" "li 20,0\n\t" "li 21,0\n\t" \
        "li 22,0\n\t" "li 23,0\n\t" "li 24,0\n\t" "li 25,0\n\t" \
        "li 26,0\n\t" "li 27,0\n\t" "li 28,0\n\t" "li 29,0\n\t"

#define BWS_BLOCK(BASE, S0) \
        BWS_PAIR(S0,             "ld 14,0(" BASE ")")   \
        BWS_PAIR("add 23,23,15", "ld 15,8(" BASE ")")   \
        BWS_PAIR("add 24,24,16", "ld 16,16(" BASE ")")  \
        BWS_PAIR("add 25,25,17", "ld 17,24(" BASE ")")  \
        BWS_PAIR("add 26,26,18", "ld 18,32(" BASE ")")  \
        BWS_PAIR("add 27,27,19", "ld 19,40(" BASE ")")  \
        BWS_PAIR("add 28,28,20", "ld 20,48(" BASE ")")  \
        BWS_PAIR("add 29,29,21", "ld 21,56(" BASE ")")  \
        BWS_PAIR("add 22,22,14", "ld 14,64(" BASE ")")  \
        BWS_PAIR("add 23,23,15", "ld 15,72(" BASE ")")  \
        BWS_PAIR("add 24,24,16", "ld 16,80(" BASE ")")  \
        BWS_PAIR("add 25,25,17", "ld 17,88(" BASE ")")  \
        BWS_PAIR("add 26,26,18", "ld 18,96(" BASE ")")  \
        BWS_PAIR("add 27,27,19", "ld 19,104(" BASE ")") \
        BWS_PAIR("add 28,28,20", "ld 20,112(" BASE ")") \
        BWS_PAIR("add 29,29,21", "ld 21,120(" BASE ")")

#define BWS_ASM_BODY(TAIL) \
        "mtctr %[cnt]\n\t" \
        BWS_ZERO \
        ".balign 16\n\t" \
        "0:\n\t" \
        BWS_BLOCK("%[ra]", "add 22,22,14") \
        BWS_BLOCK("%[rb]", "addi %[ra],%[ra],512") \
        BWS_BLOCK("%[rc]", "addi %[rb],%[rb],512") \
        BWS_BLOCK("%[rd]", "addi %[rc],%[rc],512") \
        TAIL \
        "add 22,22,23\n\t" "add 24,24,25\n\t" "add 26,26,27\n\t" \
        "add 28,28,29\n\t" "add 22,22,24\n\t" "add 26,26,28\n\t" \
        "add 22,22,26\n\t" \
        "std 22,0(%[sink])\n\t"

#define BWS_TAIL_L1 \
        BWS_PAIR("addi %[rd],%[rd],512", "bdnz 0b")

#define BWS_TAIL_L2 \
        BWS_PAIR("addi %[rd],%[rd],512", "dcbt %[o1024],%[ra]") \
        BWS_PAIR("nop",                  "dcbt %[o1024],%[rb]") \
        BWS_PAIR("nop",                  "dcbt %[o1024],%[rc]") \
        BWS_PAIR("nop",                  "dcbt %[o1024],%[rd]") \
        "bdnz    0b\n\t"

#define BWS_ASM_OPS \
        : [ra] "+b" (ra), [rb] "+b" (rb), [rc] "+b" (rc), [rd] "+b" (rd) \
        : [cnt] "r" (iters), [sink] "b" (sinkp), [o1024] "b" (1024) \
        : "ctr", "memory", \
          "r14", "r15", "r16", "r17", "r18", "r19", "r20", "r21", \
          "r22", "r23", "r24", "r25", "r26", "r27", "r28", "r29"

static uint64_t bw_sink_fxu;

static void __attribute__((noinline)) bw_read_pass_l1_fxu(const void *buf, uint32_t bytes, uint64_t *sinkp)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (BWS_ASM_BODY(BWS_TAIL_L1) BWS_ASM_OPS);
}

static void __attribute__((noinline)) bw_read_pass_l2_fxu(const void *buf,
                                        uint32_t bytes, uint64_t *sinkp)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (BWS_ASM_BODY(BWS_TAIL_L2) BWS_ASM_OPS);
}

// store path 
// stores have no destination register, so there is no chain-depth question at all
// the LSU issues at most 1 store/cycle and the limit downstream is the CIU's 8-entry gathering store queue feeding L2 
//
// the L1D is write-through no-allocate, so "L1-sized" targets should measure the same as L2-sized ones
// running both is the empirical check of that. plain streams, no pairing needed
#define STV_BLOCK(BASE) \
        "stvx 0,0," BASE "\n\t"        "stvx 0,%[o16]," BASE "\n\t" \
        "stvx 0,%[o32]," BASE "\n\t"   "stvx 0,%[o48]," BASE "\n\t" \
        "stvx 0,%[o64]," BASE "\n\t"   "stvx 0,%[o80]," BASE "\n\t" \
        "stvx 0,%[o96]," BASE "\n\t"   "stvx 0,%[o112]," BASE "\n\t"

static void __attribute__((noinline)) st_pass_vmx(void *buf, uint32_t bytes)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (
        "mtctr   %[cnt]\n\t"
        "vxor    0,0,0\n\t"
        "0:\n\t"
        STV_BLOCK("%[ra]") "addi %[ra],%[ra],512\n\t"
        STV_BLOCK("%[rb]") "addi %[rb],%[rb],512\n\t"
        STV_BLOCK("%[rc]") "addi %[rc],%[rc],512\n\t"
        STV_BLOCK("%[rd]") "addi %[rd],%[rd],512\n\t"
        "bdnz    0b\n\t"
        : [ra] "+b" (ra), [rb] "+b" (rb), [rc] "+b" (rc), [rd] "+b" (rd)
        : [cnt] "r" (iters),
          [o16] "b" (16), [o32] "b" (32), [o48] "b" (48),
          [o64] "b" (64), [o80] "b" (80), [o96] "b" (96), [o112] "b" (112)
        : "ctr", "memory", "v0");
}

#define STD_BLOCK(BASE) \
        "std 14,0(" BASE ")\n\t"   "std 14,8(" BASE ")\n\t" \
        "std 14,16(" BASE ")\n\t"  "std 14,24(" BASE ")\n\t" \
        "std 14,32(" BASE ")\n\t"  "std 14,40(" BASE ")\n\t" \
        "std 14,48(" BASE ")\n\t"  "std 14,56(" BASE ")\n\t" \
        "std 14,64(" BASE ")\n\t"  "std 14,72(" BASE ")\n\t" \
        "std 14,80(" BASE ")\n\t"  "std 14,88(" BASE ")\n\t" \
        "std 14,96(" BASE ")\n\t"  "std 14,104(" BASE ")\n\t" \
        "std 14,112(" BASE ")\n\t" "std 14,120(" BASE ")\n\t"

static void __attribute__((noinline)) st_pass_fxu(void *buf, uint32_t bytes)
{
    uintptr_t ra = (uintptr_t)buf, rb = ra + 128, rc = ra + 256, rd = ra + 384;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (
        "mtctr   %[cnt]\n\t"
        "li      14,0\n\t"
        "0:\n\t"
        STD_BLOCK("%[ra]") "addi %[ra],%[ra],512\n\t"
        STD_BLOCK("%[rb]") "addi %[rb],%[rb],512\n\t"
        STD_BLOCK("%[rc]") "addi %[rc],%[rc],512\n\t"
        STD_BLOCK("%[rd]") "addi %[rd],%[rd],512\n\t"
        "bdnz    0b\n\t"
        : [ra] "+b" (ra), [rb] "+b" (rb), [rc] "+b" (rc), [rd] "+b" (rd)
        : [cnt] "r" (iters)
        : "ctr", "memory", "r14");
}

static void __attribute__((noinline)) st_pass_dcbz(void *buf, uint32_t bytes)
{
    uintptr_t ra = (uintptr_t)buf;
    uint32_t  iters = bytes / 512u;
    __asm__ __volatile__ (
        "mtctr   %[cnt]\n\t"
        "0:\n\t"
        "dcbz    0,%[ra]\n\t"
        "dcbz    %[o128],%[ra]\n\t"
        "dcbz    %[o256],%[ra]\n\t"
        "dcbz    %[o384],%[ra]\n\t"
        "addi    %[ra],%[ra],512\n\t"
        "bdnz    0b\n\t"
        : [ra] "+b" (ra)
        : [cnt] "r" (iters),
          [o128] "b" (128), [o256] "b" (256), [o384] "b" (384)
        : "ctr", "memory");
}

// dcbf evict the target, untimed, so a store pass runs against guaranteed L1 miss lines, the test of the L1 hit penalty using profiler
static void flush_lines(void *buf, uint32_t bytes)
{
    uintptr_t p   = (uintptr_t)buf;
    uintptr_t end = p + bytes;
    for (; p < end; p += 128)
        __asm__ __volatile__ ("dcbf 0,%0" : : "b"(p) : "memory");
    __asm__ __volatile__ ("sync" : : : "memory");
}

#define ST_EMA(field, v) \
    do { if (g_results.field == 0.0f) g_results.field = (v); \
         else g_results.field = (1.0f - EMA_ALPHA) * g_results.field + EMA_ALPHA * (v); } while (0)

static float st_time_gbps(void (*fn)(void *, uint32_t), void *buf, uint32_t bytes, int passes, uint64_t tb_freq)
{
    uint64_t t0, t1;
    int p;
    SYS_TIMEBASE_GET(t0);
    for (p = 0; p < passes; p++)
        fn(buf, bytes);
    SYS_TIMEBASE_GET(t1);
    {
        double secs = (double)(t1 - t0) / (double)tb_freq;
        return (float)(((double)passes * bytes) / (secs * 1.0e9));
    }
}

static void __attribute__((noinline)) run_store_bw(uint64_t tb_freq)
{
    ST_EMA(st28k_vmx_gbps,  st_time_gbps(st_pass_vmx,  l1_buf, L1_BUF_VECS * 16, L1_PASSES, tb_freq));
    ST_EMA(st400k_vmx_gbps, st_time_gbps(st_pass_vmx,  l2_buf, L2_BUF_VECS * 16, L2_PASSES, tb_freq));
    ST_EMA(st400k_fxu_gbps, st_time_gbps(st_pass_fxu,  l2_buf, L2_BUF_VECS * 16, L2_PASSES, tb_freq));
    ST_EMA(st_dcbz_gbps,    st_time_gbps(st_pass_dcbz, l2_buf, L2_BUF_VECS * 16, L2_PASSES, tb_freq));

    // same 28KB target with L1 evicted before every pass (flush untimed)
    {
        uint64_t acc = 0, t0, t1;
        int p;
        for (p = 0; p < L1_PASSES / 4; p++) {
            flush_lines(l1_buf, L1_BUF_VECS * 16);
            SYS_TIMEBASE_GET(t0);
            st_pass_vmx(l1_buf, L1_BUF_VECS * 16);
            SYS_TIMEBASE_GET(t1);
            acc += t1 - t0;
        }
        {
            double secs = (double)acc / (double)tb_freq;
            float gbps = (float)(((double)(L1_PASSES / 4) * (L1_BUF_VECS * 16)) / (secs * 1.0e9));
            ST_EMA(st28k_cold_vmx_gbps, gbps);
        }
    }
}

// 8 MB pointer chase + dcbt stream on 64K-page vs 1M-page regions
// the D-ERAT holds 64 translations: 4 MB of reach on 64K pages, 64 MB on 1M pages 
// an 8 MB chase misses the ERAT nearly every hop on 64K pages and nearly never on 1M
//
// the latency delta IS the translation cost; the pair is self controlled on everything else
#define PGSZ_BYTES      (8u * 1024u * 1024u)
#define PGSZ_ENTRIES    (PGSZ_BYTES / 8u)
#define PGSZ_CHASES     (256u * 1024u)
#define PGSZ_BW_PASSES  2

static void *g_pg64k_base = NULL;
static void *g_pg1m_base  = NULL;
static int   g_pgsz_state = 0;


void ppe_pgsz_set_regions(void *p64k, void *p1m)
{
    g_pg64k_base = p64k;
    g_pg1m_base  = p1m;
}

static void pgsz_ensure(void)
{
    if (g_pgsz_state != 0) return;
    if (!g_pg64k_base || !g_pg1m_base) {
        printf("[ppe] pgsz: regions not provided, bench disabled\n");
        g_pgsz_state = -1;
        return;
    }
    build_sattolo((void **)g_pg64k_base, (int)PGSZ_ENTRIES);
    build_sattolo((void **)g_pg1m_base,  (int)PGSZ_ENTRIES);
    g_pgsz_state = 1;
}

static float pgsz_chase_ns(void *base, uint64_t tb_freq)
{
    void * volatile sink;
    register void *p = *(void **)base;
    uint64_t t0, t1;
    uint32_t i;

    SYS_TIMEBASE_GET(t0);
    for (i = 0; i < PGSZ_CHASES; i++)
        p = *(void **)p;
    SYS_TIMEBASE_GET(t1);
    sink = p; (void)sink;

    return (float)(((double)(t1 - t0) / (double)tb_freq) * 1.0e9 / PGSZ_CHASES);
}

static float pgsz_stream_gbps(void *base, uint64_t tb_freq)
{
    uint64_t t0, t1;
    int p;
    SYS_TIMEBASE_GET(t0);
    for (p = 0; p < PGSZ_BW_PASSES; p++)
        bw_read_pass_l2((const vector float *)base, PGSZ_BYTES, &bw_sink);
    SYS_TIMEBASE_GET(t1);
    {
        double secs = (double)(t1 - t0) / (double)tb_freq;
        return (float)(((double)PGSZ_BW_PASSES * PGSZ_BYTES) / (secs * 1.0e9));
    }
}

static void __attribute__((noinline)) run_pgsz(uint64_t tb_freq)
{
    pgsz_ensure();
    if (g_pgsz_state != 1) return;

    ST_EMA(pg64k_lat_ns, pgsz_chase_ns(g_pg64k_base, tb_freq));
    ST_EMA(pg1m_lat_ns,  pgsz_chase_ns(g_pg1m_base,  tb_freq));
    ST_EMA(pg64k_gbps,   pgsz_stream_gbps(g_pg64k_base, tb_freq));
    ST_EMA(pg1m_gbps,    pgsz_stream_gbps(g_pg1m_base,  tb_freq));
}

// chain count sweep. vmaddfp is nominally 12-cycle latency at 1/cycle, but the measured knee is between 16 and 20 chains, not at 12:
// 
//   12 chains  20.8 GFLOPS      16 chains  20.8
//   20 chains  23.3 (91% peak)  24 chains  24.2-24.5
// 
// 12 and 16 both sit ~19% in ISSUE_STALL_DUE_TO_REG_DEPENDENCY while DISPATCH_BLOCKED is 0.5%, so the effective reuse distance the VSU
// wants is longer than the table's nominal latency. 20 is the shipped kernel, the others stay compiled in as the evidence for that choice
// 
#define VMX_MADD(v)  v = vec_madd(v, mul, add)

#define VMX_ROUND12  VMX_MADD(a0); VMX_MADD(a1); VMX_MADD(a2); VMX_MADD(a3);  \
                     VMX_MADD(a4); VMX_MADD(a5); VMX_MADD(a6); VMX_MADD(a7);  \
                     VMX_MADD(a8); VMX_MADD(a9); VMX_MADD(aa); VMX_MADD(ab)
#define VMX_ROUND16  VMX_ROUND12; VMX_MADD(ac); VMX_MADD(ad);                 \
                     VMX_MADD(ae); VMX_MADD(af)
#define VMX_ROUND20  VMX_ROUND16; VMX_MADD(b0); VMX_MADD(b1);                 \
                     VMX_MADD(b2); VMX_MADD(b3)
#define VMX_ROUND24  VMX_ROUND20; VMX_MADD(b4); VMX_MADD(b5);                 \
                     VMX_MADD(b6); VMX_MADD(b7)

#define VMX_DECL12   vector float a0 = mul, a1 = add, a2 = mul, a3 = add,     \
                                  a4 = mul, a5 = add, a6 = mul, a7 = add,     \
                                  a8 = mul, a9 = add, aa = mul, ab = add
#define VMX_SUM12    vec_add(vec_add(vec_add(a0,a1), vec_add(a2,a3)),         \
                     vec_add(vec_add(a4,a5), vec_add(vec_add(a6,a7),          \
                     vec_add(vec_add(a8,a9), vec_add(aa,ab)))))

static vector float __attribute__((noinline)) vmx_chains12(uint32_t iters, vector float mul, vector float add)
{
    VMX_DECL12;
    uint32_t i;
    for (i = 0; i < iters; i++) { VMX_ROUND12; VMX_ROUND12; VMX_ROUND12; VMX_ROUND12; }
    return VMX_SUM12;
}

static vector float __attribute__((noinline)) vmx_chains16(uint32_t iters, vector float mul, vector float add)
{
    VMX_DECL12;
    vector float ac = mul, ad = add, ae = mul, af = add;
    uint32_t i;
    for (i = 0; i < iters; i++) { VMX_ROUND16; VMX_ROUND16; VMX_ROUND16; }
    return vec_add(VMX_SUM12, vec_add(vec_add(ac,ad), vec_add(ae,af)));
}

static vector float __attribute__((noinline)) vmx_chains20(uint32_t iters, vector float mul, vector float add)
{
    VMX_DECL12;
    vector float ac = mul, ad = add, ae = mul, af = add;
    vector float b0 = mul, b1 = add, b2 = mul, b3 = add;
    uint32_t i;
    for (i = 0; i < iters; i++) { VMX_ROUND20; VMX_ROUND20; }
    return vec_add(vec_add(VMX_SUM12, vec_add(vec_add(ac,ad), vec_add(ae,af))), vec_add(vec_add(b0,b1), vec_add(b2,b3)));
}

static vector float __attribute__((noinline)) vmx_chains24(uint32_t iters, vector float mul, vector float add)
{
    VMX_DECL12;
    vector float ac = mul, ad = add, ae = mul, af = add;
    vector float b0 = mul, b1 = add, b2 = mul, b3 = add;
    vector float b4 = mul, b5 = add, b6 = mul, b7 = add;
    uint32_t i;
    for (i = 0; i < iters; i++) { VMX_ROUND24; VMX_ROUND24; }
    return vec_add(vec_add(vec_add(VMX_SUM12, vec_add(vec_add(ac,ad), vec_add(ae,af))), vec_add(vec_add(b0,b1), vec_add(b2,b3))), vec_add(vec_add(b4,b5), vec_add(b6,b7)));
}

static float vmx_time_variant(vector float (*fn)(uint32_t, vector float, vector float), uint32_t iters, double madds, uint64_t tb_freq)
{
    vector float mul = (vector float){0.9999f, 0.9999f, 0.9999f, 0.9999f};
    vector float add = (vector float){1e-7f, 2e-7f, 3e-7f, 4e-7f};
    uint64_t t0, t1;
    vector float sink;

    SYS_TIMEBASE_GET(t0);
    sink = fn(iters, mul, add);
    SYS_TIMEBASE_GET(t1);
    __asm__ volatile ("" : "+v" (sink));

    {
        double secs = (double)(t1 - t0) / (double)tb_freq;
        return (float)((madds * 8.0) / (secs * 1.0e9));   // 4 lanes x 2 ops
    }
}

#define VMX_EMA(field, v) \
    do { if (g_results.field == 0.0f) g_results.field = (v); \
         else g_results.field = (1.0f - EMA_ALPHA) * g_results.field + EMA_ALPHA * (v); } while (0)

static void __attribute__((noinline)) run_vmx_fma(uint64_t tb_freq)
{
    // every variant goes through one timing harness so the sweep is apples to apples; 20 chains is the reported figure
    const uint32_t iters = VMX_ITERS / 8u;

    VMX_EMA(vmx_gflops,     vmx_time_variant(vmx_chains20, iters, (double)iters * 40.0, tb_freq));
    VMX_EMA(vmx_gflops_c12, vmx_time_variant(vmx_chains12, iters, (double)iters * 48.0, tb_freq));
    VMX_EMA(vmx_gflops_c16, vmx_time_variant(vmx_chains16, iters, (double)iters * 48.0, tb_freq));
    VMX_EMA(vmx_gflops_c24, vmx_time_variant(vmx_chains24, iters, (double)iters * 48.0, tb_freq));
}

/* 
 * l1 read bandwidth: 28kb buffer fits l1, no prefetch needed
 *
 * inner uses a single moving pointer with vec_ld(offset, base) so gcc emits clean lvx with hoisted offsets, avoiding the per `load addi + clrldi` address formation overhead that gcc defaults to when
 * indexing through `l1_buf[i + n]`. loads r issued ahead of the adds to hide the 7 cycle vmx load to use latency
 */
static void __attribute__((noinline)) run_l1_bw(uint64_t tb_freq)
{
    uint64_t ts0, ts1;
    int p;

    SYS_TIMEBASE_GET(ts0);
    for (p = 0; p < L1_PASSES; p++)
        bw_read_pass_l1(l1_buf, L1_BUF_VECS * 16, &bw_sink);
    SYS_TIMEBASE_GET(ts1);

    {
        double secs  = (double)(ts1 - ts0) / (double)tb_freq;
        double bytes = (double)L1_PASSES * L1_BUF_VECS * 16.0;
        float gbps = (float)(bytes / (secs * 1.0e9));
        if (g_results.l1_gbps == 0.0f) g_results.l1_gbps = gbps;
        else g_results.l1_gbps = (1.0f - EMA_ALPHA) * g_results.l1_gbps + EMA_ALPHA * gbps;
    }

    SYS_TIMEBASE_GET(ts0);
    for (p = 0; p < L1_PASSES; p++)
        bw_read_pass_l1_fxu(l1_buf, L1_BUF_VECS * 16, &bw_sink_fxu);
    SYS_TIMEBASE_GET(ts1);

    {
        double secs  = (double)(ts1 - ts0) / (double)tb_freq;
        double bytes = (double)L1_PASSES * L1_BUF_VECS * 16.0;
        float gbps = (float)(bytes / (secs * 1.0e9));
        if (g_results.l1_fxu_gbps == 0.0f) g_results.l1_fxu_gbps = gbps;
        else g_results.l1_fxu_gbps = (1.0f - EMA_ALPHA) * g_results.l1_fxu_gbps + EMA_ALPHA * gbps;
    }
}

/*
 * l2 read bandwidth: 400kb buffer exceeds l1, needs prefetch.
 *
 * same single-pointer pattern as l1 bw, plus a `dcbt` prefetch issued
 * 4 cache lines (512 b) ahead of the current load. ppe l2 hit latency
 * is ~36 cycles; 4 lines ahead at 8 b/cycle issue gives 64 cycles of
 * cover, comfortably overlapping the l2 miss path
 *
 * per IBM tip 5: altivec
 * vec_dst()/dst variants are no-ops on cell. dcbt is the only prefetch primitive that takes effect
*/
static void __attribute__((noinline)) run_l2_bw(uint64_t tb_freq)
{
    uint64_t ts0, ts1;
    int p;

    SYS_TIMEBASE_GET(ts0);
    for (p = 0; p < L2_PASSES; p++)
        bw_read_pass_l2(l2_buf, L2_BUF_VECS * 16, &bw_sink);
    SYS_TIMEBASE_GET(ts1);

    {
        double secs  = (double)(ts1 - ts0) / (double)tb_freq;
        double bytes = (double)L2_PASSES * L2_BUF_VECS * 16.0;
        float gbps = (float)(bytes / (secs * 1.0e9));
        if (g_results.l2_gbps == 0.0f) g_results.l2_gbps = gbps;
        else g_results.l2_gbps = (1.0f - EMA_ALPHA) * g_results.l2_gbps + EMA_ALPHA * gbps;
    }

    SYS_TIMEBASE_GET(ts0);
    for (p = 0; p < L2_PASSES; p++)
        bw_read_pass_l2_fxu(l2_buf, L2_BUF_VECS * 16, &bw_sink_fxu);
    SYS_TIMEBASE_GET(ts1);

    {
        double secs  = (double)(ts1 - ts0) / (double)tb_freq;
        double bytes = (double)L2_PASSES * L2_BUF_VECS * 16.0;
        float gbps = (float)(bytes / (secs * 1.0e9));
        if (g_results.l2_fxu_gbps == 0.0f) g_results.l2_fxu_gbps = gbps;
        else g_results.l2_fxu_gbps = (1.0f - EMA_ALPHA) * g_results.l2_fxu_gbps + EMA_ALPHA * gbps;
    }
}

/*
 * l1 / l2 latency: sattolo cycle
 *
 * every entry holds the address of the slot to visit next, so the inner compiles to `ld; bdnz+` (2 insns, 4-cycle dependency = 1 PPE L1 hit latency per chase) 
 * the previous index based version used 5 insns with a 7 cycle dep chain (rlwinm; extsw; add; lwz; bdnz), inflating measured L1 latency to around 12 cycles.
 */
static void __attribute__((noinline)) run_l1_lat(uint64_t tb_freq)
{
    void * volatile sink;
    register void *p = lat_l1_ptrs[0];
    uint64_t ts0, ts1;
    uint32_t i;

    SYS_TIMEBASE_GET(ts0);
    for (i = 0; i < LAT_CHASES; i++)
        p = *(void **)p;
    SYS_TIMEBASE_GET(ts1);

    sink = p; (void)sink;

    {
        double secs = (double)(ts1 - ts0) / (double)tb_freq;
        float lat = (float)(secs * 1.0e9 / LAT_CHASES);
        if (g_results.l1_lat_ns == 0.0f) g_results.l1_lat_ns = lat;
        else g_results.l1_lat_ns = (1.0f - EMA_ALPHA) * g_results.l1_lat_ns + EMA_ALPHA * lat;
    }
}

static void __attribute__((noinline)) run_l2_lat(uint64_t tb_freq)
{
    void * volatile sink;
    register void *p = lat_l2_ptrs[0];
    uint64_t ts0, ts1;
    uint32_t i;

    SYS_TIMEBASE_GET(ts0);
    for (i = 0; i < LAT_CHASES; i++)
        p = *(void **)p;
    SYS_TIMEBASE_GET(ts1);

    sink = p; (void)sink;

    {
        double secs = (double)(ts1 - ts0) / (double)tb_freq;
        float lat = (float)(secs * 1.0e9 / LAT_CHASES);
        if (g_results.l2_lat_ns == 0.0f) g_results.l2_lat_ns = lat;
        else g_results.l2_lat_ns = (1.0f - EMA_ALPHA) * g_results.l2_lat_ns + EMA_ALPHA * lat;
    }
}

static double __attribute__((noinline)) fp_scalar_kernel(uint32_t iters)
{
    /* 12 chains: fmadd is 10-cycle latency at 1/cycle (PPE-UM table 10-1), so the old 8 chains capped issue at 80% */
    volatile double mul_v = 0.9999;
    volatile double add_v = 1.0e-9;
    double mul = mul_v;
    double add = add_v;
    double a0 = 1.01, a1 = 1.02, a2 = 1.03, a3 = 1.04;
    double a4 = 1.05, a5 = 1.06, a6 = 1.07, a7 = 1.08;
    double a8 = 1.09, a9 = 1.10, aa = 1.11, ab = 1.12;
    uint32_t i;

    for (i = 0; i < iters; i++) {
        // 4 rounds x 12 chains = 48 fmadd per iteration
        a0 = a0 * mul + add; a1 = a1 * mul + add;
        a2 = a2 * mul + add; a3 = a3 * mul + add;
        a4 = a4 * mul + add; a5 = a5 * mul + add;
        a6 = a6 * mul + add; a7 = a7 * mul + add;
        a8 = a8 * mul + add; a9 = a9 * mul + add;
        aa = aa * mul + add; ab = ab * mul + add;

        a0 = a0 * mul + add; a1 = a1 * mul + add;
        a2 = a2 * mul + add; a3 = a3 * mul + add;
        a4 = a4 * mul + add; a5 = a5 * mul + add;
        a6 = a6 * mul + add; a7 = a7 * mul + add;
        a8 = a8 * mul + add; a9 = a9 * mul + add;
        aa = aa * mul + add; ab = ab * mul + add;

        a0 = a0 * mul + add; a1 = a1 * mul + add;
        a2 = a2 * mul + add; a3 = a3 * mul + add;
        a4 = a4 * mul + add; a5 = a5 * mul + add;
        a6 = a6 * mul + add; a7 = a7 * mul + add;
        a8 = a8 * mul + add; a9 = a9 * mul + add;
        aa = aa * mul + add; ab = ab * mul + add;

        a0 = a0 * mul + add; a1 = a1 * mul + add;
        a2 = a2 * mul + add; a3 = a3 * mul + add;
        a4 = a4 * mul + add; a5 = a5 * mul + add;
        a6 = a6 * mul + add; a7 = a7 * mul + add;
        a8 = a8 * mul + add; a9 = a9 * mul + add;
        aa = aa * mul + add; ab = ab * mul + add;
    }

    a0 += a1 + a2 + a3 + a4 + a5 + a6 + a7;
    a0 += a8 + a9 + aa + ab;
    __asm__ volatile ("" : "+f"(a0));
    return a0;
}

static void __attribute__((noinline)) run_fp_scalar(uint64_t tb_freq)
{
    uint64_t t0, t1;
    double sink;

    SYS_TIMEBASE_GET(t0);
    sink = fp_scalar_kernel(FP_SCALAR_ITERS);
    SYS_TIMEBASE_GET(t1);
    __asm__ volatile ("" : "+f"(sink));

    {
        double secs = (double)(t1 - t0) / (double)tb_freq;
        double ops  = (double)FP_SCALAR_ITERS * 48.0 * 2.0;
        float gflops = (float)(ops / (secs * 1.0e9));
        if (g_results.fp_scalar_gflops == 0.0f) g_results.fp_scalar_gflops = gflops;
        else g_results.fp_scalar_gflops = (1.0f - EMA_ALPHA) * g_results.fp_scalar_gflops + EMA_ALPHA * gflops;
    }
}

#define FXU_ADD(a, s) __asm__ volatile ("add %0, %0, %1" : "+r"(a) : "r"(s))

static uint64_t __attribute__((noinline)) fxu_kernel(uint32_t iters)
{
    volatile uint64_t s0_v = 1, s1_v = 2, s2_v = 3, s3_v = 4;
    volatile uint64_t s4_v = 5, s5_v = 6, s6_v = 7, s7_v = 8;
    uint64_t a0 = 0, a1 = 0, a2 = 0, a3 = 0;
    uint64_t a4 = 0, a5 = 0, a6 = 0, a7 = 0;
    uint64_t s0 = s0_v, s1 = s1_v, s2 = s2_v, s3 = s3_v;
    uint64_t s4 = s4_v, s5 = s5_v, s6 = s6_v, s7 = s7_v;
    uint32_t i;

    for (i = 0; i < iters; i++) {
        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);

        FXU_ADD(a0, s0); FXU_ADD(a1, s1); FXU_ADD(a2, s2); FXU_ADD(a3, s3);
        FXU_ADD(a4, s4); FXU_ADD(a5, s5); FXU_ADD(a6, s6); FXU_ADD(a7, s7);
    }

    a0 += a1 + a2 + a3 + a4 + a5 + a6 + a7;
    __asm__ volatile ("" : "+r"(a0));
    return a0;
}

static void __attribute__((noinline)) run_fxu(uint64_t tb_freq)
{
    uint64_t t0, t1;
    uint64_t sink;

    SYS_TIMEBASE_GET(t0);
    sink = fxu_kernel(FXU_ITERS);
    SYS_TIMEBASE_GET(t1);
    __asm__ volatile ("" : "+r"(sink));

    {
        double secs = (double)(t1 - t0) / (double)tb_freq;
        double ops  = (double)FXU_ITERS * 64.0;   /* 64 adds per iter */
        float gops  = (float)(ops / (secs * 1.0e9));
        if (g_results.fxu_gops == 0.0f) g_results.fxu_gops = gops;
        else g_results.fxu_gops = (1.0f - EMA_ALPHA) * g_results.fxu_gops + EMA_ALPHA * gops;
    }
}

#define SMT_FP_ITERS    (2u * 1024u * 1024u)
#define SMT_FXU_ITERS   (1280u * 1024u)

#define SMT_CMD_NONE    0u
#define SMT_CMD_FP      1u
#define SMT_CMD_FXU     2u
#define SMT_CMD_EXIT    0xFFu

typedef struct {
    volatile uint32_t cmd;
    volatile uint32_t go;
    volatile uint32_t done;
    volatile uint32_t park;
    volatile uint64_t t_start;
    volatile uint64_t t_end;
    uint32_t          iters;
    uint32_t          pad1[23];
} __attribute__((aligned(128))) smt_worker_state_t;

static smt_worker_state_t g_smt __attribute__((aligned(128)));
static sys_ppu_thread_t   g_smt_thread;
static int                g_smt_thread_alive = 0;

static void smt_worker_entry(uint64_t arg)
{
    (void)arg;
    for (;;) {
        while (!g_smt.go) { sys_timer_usleep(g_smt.park ? 20000 : 50); }
        __asm__ volatile ("lwsync" : : : "memory");

        if (g_smt.cmd == SMT_CMD_EXIT) break;

        SYS_TIMEBASE_GET(g_smt.t_start);
        if (g_smt.cmd == SMT_CMD_FP) {
            volatile double sink = fp_scalar_kernel(g_smt.iters);
            (void)sink;
        } else if (g_smt.cmd == SMT_CMD_FXU) {
            volatile uint64_t sink = fxu_kernel(g_smt.iters);
            (void)sink;
        }
        SYS_TIMEBASE_GET(g_smt.t_end);

        __asm__ volatile ("lwsync" : : : "memory");
        g_smt.go = 0;
        g_smt.done = 1;
    }
    sys_ppu_thread_exit(0);
}

static int smt_ensure_worker(void)
{
    int ret;
    if (g_smt_thread_alive) return 0;

    memset((void *)&g_smt, 0, sizeof(g_smt));

    ret = sys_ppu_thread_create(&g_smt_thread, smt_worker_entry, 0, 100, 65536, SYS_PPU_THREAD_CREATE_JOINABLE, "cellmark_smt");
    if (ret != CELL_OK) {
        printf("[smt] sys_ppu_thread_create failed: 0x%x\n", ret);
        return ret;
    }
    g_smt_thread_alive = 1;
    return 0;
}

static void smt_dispatch_worker(uint32_t cmd, uint32_t iters)
{
    g_smt.cmd    = cmd;
    g_smt.iters  = iters;
    g_smt.done   = 0;
    g_smt.t_start= 0;
    g_smt.t_end  = 0;
    __asm__ volatile ("lwsync" : : : "memory");
    g_smt.go = 1;
}

static void smt_wait_worker(void)
{
    while (!g_smt.done) { __asm__ volatile (""); }
    __asm__ volatile ("lwsync" : : : "memory");
}

static void __attribute__((noinline)) run_smt_scaling(uint64_t tb_freq)
{
    uint64_t mt0, mt1;
    double   m_secs, w_secs, span_secs;
    double   fp_ops_one  = (double)SMT_FP_ITERS  * 48.0 * 2.0;
    double   fxu_ops_one = (double)SMT_FXU_ITERS * 64.0;
    float    fp_solo, fxu_solo;

    if (smt_ensure_worker() != 0) return;

    // wake the worker out of parked polling before the solo baselines, so it is responsive by the time the paired runs dispatch
    g_smt.park = 0;
    __asm__ volatile ("lwsync" : : : "memory");
    sys_timer_usleep(25000);

    SYS_TIMEBASE_GET(mt0);
    {
        volatile double sink = fp_scalar_kernel(SMT_FP_ITERS);
        (void)sink;
    }
    SYS_TIMEBASE_GET(mt1);
    fp_solo = (float)(fp_ops_one / (((double)(mt1 - mt0) / (double)tb_freq) * 1.0e9));

    SYS_TIMEBASE_GET(mt0);
    {
        volatile uint64_t sink = fxu_kernel(SMT_FXU_ITERS);
        (void)sink;
    }
    SYS_TIMEBASE_GET(mt1);
    fxu_solo = (float)(fxu_ops_one / (((double)(mt1 - mt0) / (double)tb_freq) * 1.0e9));

    smt_dispatch_worker(SMT_CMD_FP, SMT_FP_ITERS);
    SYS_TIMEBASE_GET(mt0);
    {
        volatile double sink = fp_scalar_kernel(SMT_FP_ITERS);
        (void)sink;
    }
    SYS_TIMEBASE_GET(mt1);
    smt_wait_worker();
    {
        uint64_t s0 = (mt0 < g_smt.t_start) ? mt0 : g_smt.t_start;
        uint64_t e0 = (mt1 > g_smt.t_end)   ? mt1 : g_smt.t_end;
        span_secs = (double)(e0 - s0) / (double)tb_freq;
        m_secs    = (double)(mt1 - mt0) / (double)tb_freq;
        w_secs    = (double)(g_smt.t_end - g_smt.t_start) / (double)tb_freq;
    }
    {
        float aggr_gflops = (float)((2.0 * fp_ops_one) / (span_secs * 1.0e9));
        if (g_results.smt_same_aggr_gflops == 0.0f)
            g_results.smt_same_aggr_gflops = aggr_gflops;
        else
            g_results.smt_same_aggr_gflops = (1.0f - EMA_ALPHA) * g_results.smt_same_aggr_gflops + EMA_ALPHA * aggr_gflops;
        if (fp_solo > 0.0f)
            g_results.smt_same_scaling = g_results.smt_same_aggr_gflops / fp_solo;
        (void)m_secs; (void)w_secs;
    }

    smt_dispatch_worker(SMT_CMD_FXU, SMT_FXU_ITERS);
    SYS_TIMEBASE_GET(mt0);
    {
        volatile double sink = fp_scalar_kernel(SMT_FP_ITERS);
        (void)sink;
    }
    SYS_TIMEBASE_GET(mt1);
    smt_wait_worker();

    m_secs = (double)(mt1 - mt0) / (double)tb_freq;
    w_secs = (double)(g_smt.t_end - g_smt.t_start) / (double)tb_freq;
    {
        float fp_cross  = (float)(fp_ops_one  / (m_secs * 1.0e9));
        float fxu_cross = (float)(fxu_ops_one / (w_secs * 1.0e9));
        if (g_results.smt_cross_fp_gflops == 0.0f) g_results.smt_cross_fp_gflops = fp_cross;
        else g_results.smt_cross_fp_gflops = (1.0f - EMA_ALPHA) * g_results.smt_cross_fp_gflops + EMA_ALPHA * fp_cross;
        if (g_results.smt_cross_fxu_gops == 0.0f) g_results.smt_cross_fxu_gops = fxu_cross;
        else g_results.smt_cross_fxu_gops = (1.0f - EMA_ALPHA) * g_results.smt_cross_fxu_gops + EMA_ALPHA * fxu_cross;

        if (fp_solo > 0.0f && fxu_solo > 0.0f) {
            float fp_ret  = g_results.smt_cross_fp_gflops / fp_solo;
            float fxu_ret = g_results.smt_cross_fxu_gops  / fxu_solo;
            g_results.smt_cross_scaling = fp_ret + fxu_ret;
        }
    }

    g_results.smt_runs++;
}

void ppe_run_batch(int bench_id, uint64_t tb_freq)
{
    sys_ppu_thread_t self;
    int old_prio = -1, ret;

    // keep the SMT worker out of every other bench's dispatch slots
    if (g_smt_thread_alive && bench_id != PPE_BENCH_SMT) {
        g_smt.park = 1;
        __asm__ volatile ("lwsync" : : : "memory");
    }

    if (sys_ppu_thread_get_id(&self) == CELL_OK) {
        ret = sys_ppu_thread_get_priority(self, &old_prio);
        if (ret == CELL_OK)
            sys_ppu_thread_set_priority(self, 100);
        else
            old_prio = -1;
    }

    if (bench_id != g_ppe_pmu_history_bench) {
        memset(g_ppe_pmu_histories, 0, sizeof(g_ppe_pmu_histories));
        g_ppe_pmu_history_bench = bench_id;
        g_ppe_pmu_log_counter   = 0;
        g_ppe_pmu_profile_idx   = 0;
        SYS_TIMEBASE_GET(g_ppe_pmu_last_rotate_tb);
    }
    {
        uint64_t now_tb;
        double   since_s;
        SYS_TIMEBASE_GET(now_tb);
        since_s = (double)(now_tb - g_ppe_pmu_last_rotate_tb) / (double)tb_freq;
        if (since_s >= PPE_PMU_ROTATE_SECONDS) {
            const pmu_profile_t *outgoing = &g_ppe_pmu_profiles[g_ppe_pmu_profile_idx];
            pmu_summary_t s;
            static const char *bench_short[PPE_BENCH_COUNT] = {
                "vmx_fma", "l1_bw", "l2_bw", "l1_lat", "l2_lat",
                "fp_scalar", "fxu", "smt", "store", "pgsz"
            };
            const char *bn = (bench_id >= 0 && bench_id < PPE_BENCH_COUNT) ? bench_short[bench_id] : "ppe";
            char tag[40];
            pmu_history_summary(&g_ppe_pmu_histories[g_ppe_pmu_profile_idx], &s);
            snprintf(tag, sizeof(tag), "%s/%s", bn, outgoing->name ? outgoing->name : "?");
            pmu_log_dump_summary(tag, outgoing, &s);

            g_ppe_pmu_profile_idx = (g_ppe_pmu_profile_idx + 1) % PPE_PMU_ROTATE_COUNT;
            g_ppe_pmu_last_rotate_tb = now_tb;
        }
    }

    pmu_begin(&g_ppe_pmu_profiles[g_ppe_pmu_profile_idx]);

    switch (bench_id) {
    case PPE_BENCH_VMX_FMA:   run_vmx_fma(tb_freq);   break;
    case PPE_BENCH_L1_BW:     run_l1_bw(tb_freq);     break;
    case PPE_BENCH_L2_BW:     run_l2_bw(tb_freq);     break;
    case PPE_BENCH_L1_LAT:    run_l1_lat(tb_freq);    break;
    case PPE_BENCH_L2_LAT:    run_l2_lat(tb_freq);    break;
    case PPE_BENCH_FP_SCALAR: run_fp_scalar(tb_freq); break;
    case PPE_BENCH_FXU:       run_fxu(tb_freq);       break;
    case PPE_BENCH_SMT:       run_smt_scaling(tb_freq); break;
    case PPE_BENCH_STORE:     run_store_bw(tb_freq);  break;
    case PPE_BENCH_PGSZ:      run_pgsz(tb_freq);      break;
    }

    pmu_end_and_read(&g_ppe_pmu_result);

    if (old_prio >= 0)
        sys_ppu_thread_set_priority(self, old_prio);

    if (g_ppe_pmu_result.ok) {
        pmu_history_push(&g_ppe_pmu_histories[g_ppe_pmu_profile_idx], &g_ppe_pmu_result);
        g_ppe_pmu_log_counter++;
    }
}

const ppe_results_t *ppe_get_results(void)
{
    return &g_results;
}

const pmu_result_t *ppe_get_pmu_result(void)
{
    return &g_ppe_pmu_result;
}

const pmu_profile_t *ppe_get_pmu_profile(void)
{
    return &g_ppe_pmu_profiles[g_ppe_pmu_profile_idx];
}

void ppe_get_pmu_summary(pmu_summary_t *out)
{
    pmu_history_summary(&g_ppe_pmu_histories[g_ppe_pmu_profile_idx], out);
}