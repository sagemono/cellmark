#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>

#include <sys/spu_thread.h>

#include "burn_benchmark.h"

#define TAG_PARAMS  0
#define TAG_STAT    1
#define TAG_RING0   2   // 10 ring tags: XDR role = get x5 + put x5, EIB role = partner get x5 + put x5
#define TAG_STOP    12
#define NUM_RING    10u
#define RING_HALF   5u
#define RING_MASK   0x0FFCu          // tags 2..11

// burst sized so tag polls arrive at DMA-service cadence (~6 us)
// 8192 iters starved the ring 20x (score 48 run: EIB 22.8 of 136)
#define BURST_ITERS         1024u
#define FLOPS_PER_BURST     ((uint64_t)BURST_ITERS * 48ULL)
#define ATOMIC_EVERY        16u
#define ATOMIC_BATCH        16u
#define PUBLISH_EVERY       4096u

extern uint32_t spu_stress_dual_kernel(uint32_t iterations);

static burn_params_t   ls_params   __attribute__((aligned(128)));
static burn_progress_t ls_progress __attribute__((aligned(128)));
static uint32_t        ls_stop[32] __attribute__((aligned(128)));
static uint8_t         atomic_buf[128] __attribute__((aligned(128)));

static uint8_t win[NUM_RING][BURN_DMA_CHUNK_BYTES] __attribute__((aligned(128)));

static inline void dma_wait(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    (void)mfc_read_tag_status_all();
}

static inline int stop_requested(void)
{
    mfc_get(ls_stop, ls_params.ea_stop_flag, 128, TAG_STOP, 0, 0);
    dma_wait(TAG_STOP);
    return ls_stop[0] != 0u;
}

static uint32_t xdr_off = 0;

static void issue_tag(uint32_t tag, uint64_t partner_ls_base)
{
    uint32_t slot   = tag - TAG_RING0;
    int      is_put = (slot >= RING_HALF);

    if (ls_params.role == BURN_ROLE_XDR) {
        if (is_put) mfc_put(win[slot], ls_params.ea_dma_buffer + xdr_off, BURN_DMA_CHUNK_BYTES, tag, 0, 0);
        else        mfc_get(win[slot], ls_params.ea_dma_buffer + xdr_off, BURN_DMA_CHUNK_BYTES, tag, 0, 0);
        xdr_off = (xdr_off + BURN_DMA_CHUNK_BYTES) & (BURN_SPE_XDR_WINDOW - 1u);
    } else {
        uint64_t ea = partner_ls_base + (uint32_t)(uintptr_t)win[slot];
        if (is_put) mfc_put(win[slot], ea, BURN_DMA_CHUNK_BYTES, tag, 0, 0);
        else        mfc_get(win[slot], ea, BURN_DMA_CHUNK_BYTES, tag, 0, 0);
    }
}

int main(uint64_t arg_ea, uint64_t arg2, uint64_t arg3, uint64_t arg4)
{
    uint64_t partner_ls_base;
    uint32_t polls = 0;
    uint32_t t;
    (void)arg2; (void)arg3; (void)arg4;

    mfc_get(&ls_params, arg_ea, sizeof(burn_params_t), TAG_PARAMS, 0, 0);
    dma_wait(TAG_PARAMS);

    partner_ls_base = (uint64_t)SYS_SPU_THREAD_BASE_LOW + (uint64_t)ls_params.partner_idx * (uint64_t)SYS_SPU_THREAD_OFFSET;

    ls_progress.flops     = 0;
    ls_progress.xdr_bytes = 0;
    ls_progress.eib_bytes = 0;
    ls_progress.atomic_ok = 0;
    mfc_put(&ls_progress, ls_params.ea_progress, sizeof(ls_progress), TAG_STAT, 0, 0);
    dma_wait(TAG_STAT);

    // prime the ring
    for (t = TAG_RING0; t < TAG_RING0 + NUM_RING; t++)
        issue_tag(t, partner_ls_base);

    for (;;) {
        uint32_t done;

        (void)spu_stress_dual_kernel(BURST_ITERS);
        ls_progress.flops += FLOPS_PER_BURST;

        // non-blocking snapshot of completed tags; reissue each
        mfc_write_tag_mask(RING_MASK);
        mfc_write_tag_update(MFC_TAG_UPDATE_IMMEDIATE);
        done = mfc_read_tag_status();
        for (t = TAG_RING0; t < TAG_RING0 + NUM_RING; t++) {
            if (done & (1u << t)) {
                if (ls_params.role == BURN_ROLE_XDR) ls_progress.xdr_bytes += BURN_DMA_CHUNK_BYTES;
                else                                 ls_progress.eib_bytes += BURN_DMA_CHUNK_BYTES;
                issue_tag(t, partner_ls_base);
            }
        }

        polls++;
        if ((polls & (ATOMIC_EVERY - 1u)) == 0u) {
            uint32_t a, ok = 0;
            for (a = 0; a < ATOMIC_BATCH; a++) {
                uint32_t v, st;
                mfc_getllar(atomic_buf, ls_params.ea_atomic, 0, 0);
                (void)mfc_read_atomic_status();
                v = *(volatile uint32_t *)atomic_buf;
                *(volatile uint32_t *)atomic_buf = v + 1u;
                mfc_putllc(atomic_buf, ls_params.ea_atomic, 0, 0);
                st = mfc_read_atomic_status();
                if (!(st & MFC_PUTLLC_STATUS)) ok++;
            }
            ls_progress.atomic_ok += ok;
        }

        if ((polls & (PUBLISH_EVERY - 1u)) == 0u) {
            mfc_put(&ls_progress, ls_params.ea_progress, sizeof(ls_progress), TAG_STAT, 0, 0);
            dma_wait(TAG_STAT);
            if (stop_requested()) break;
        }
    }

    mfc_write_tag_mask(RING_MASK);
    (void)mfc_read_tag_status_all();
    mfc_put(&ls_progress, ls_params.ea_progress, sizeof(ls_progress), TAG_STAT, 0, 0);
    dma_wait(TAG_STAT);
    return 0;
}
