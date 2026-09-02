#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>

#define DMA_CHUNK_MAX   16384u

/* deep ring of in-flight DMAs. 8 * 16 KB = 128 KB LS for buffers,
 * leaving the other 128 KB for code + stack + params. MFC cmd queue
 * holds 16 entries per SPE so 8 in flight is well under capacity. */
#define DMA_MAX_QUEUE   8u

/* tag range [16..23] - keeps tags 0..15 free for caller params/results */
#define TAG_BASE        16u

static uint8_t __attribute__((aligned(128))) dma_ls_ring[DMA_MAX_QUEUE][DMA_CHUNK_MAX];

static inline uint32_t clamp_depth(uint32_t d)
{
    if (d == 0u)             return 1u;
    if (d > DMA_MAX_QUEUE)   return DMA_MAX_QUEUE;
    return d;
}

static inline uint32_t clamp_chunk(uint32_t c)
{
    if (c == 0u || c > DMA_CHUNK_MAX) return DMA_CHUNK_MAX;
    return c;   /* caller is responsible for 16-byte alignment */
}

static inline uint32_t drain_mask_for(uint32_t depth)
{
    uint32_t m = 0u;
    uint32_t i;
    for (i = 0u; i < depth; i++) m |= (1u << (TAG_BASE + i));
    return m;
}

uint64_t spu_dma_get_kernel(uint64_t ea_base, uint32_t window_size, uint32_t iterations, uint32_t queue_depth, uint32_t chunk_size)
{
    uint32_t window_mask = window_size - 1u;
    uint32_t depth = clamp_depth(queue_depth);
    uint32_t csize = clamp_chunk(chunk_size);
    uint32_t off = 0u;
    uint32_t slot;
    uint32_t i;

    if (iterations < depth) return 0;

    for (slot = 0u; slot < depth; slot++) {
        mfc_get(dma_ls_ring[slot], ea_base + off, csize, TAG_BASE + slot, 0, 0);
        off = (off + csize) & window_mask;
    }

    slot = 0u;
    for (i = depth; i < iterations; i++) {
        mfc_write_tag_mask(1u << (TAG_BASE + slot));
        (void)mfc_read_tag_status_all();
        mfc_get(dma_ls_ring[slot], ea_base + off, csize, TAG_BASE + slot, 0, 0);
        off  = (off + csize) & window_mask;
        slot = (slot + 1u);
        if (slot == depth) slot = 0u;
    }

    mfc_write_tag_mask(drain_mask_for(depth));
    (void)mfc_read_tag_status_all();

    return (uint64_t)iterations * (uint64_t)csize;
}

uint64_t spu_dma_put_kernel(uint64_t ea_base, uint32_t window_size, uint32_t iterations, uint32_t queue_depth, uint32_t chunk_size)
{
    uint32_t window_mask = window_size - 1u;
    uint32_t depth = clamp_depth(queue_depth);
    uint32_t csize = clamp_chunk(chunk_size);
    uint32_t off = 0u;
    uint32_t slot;
    uint32_t i;

    if (iterations < depth) return 0;

    for (slot = 0u; slot < depth; slot++) {
        mfc_put(dma_ls_ring[slot], ea_base + off, csize, TAG_BASE + slot, 0, 0);
        off = (off + csize) & window_mask;
    }

    slot = 0u;
    for (i = depth; i < iterations; i++) {
        mfc_write_tag_mask(1u << (TAG_BASE + slot));
        (void)mfc_read_tag_status_all();
        mfc_put(dma_ls_ring[slot], ea_base + off, csize, TAG_BASE + slot, 0, 0);
        off  = (off + csize) & window_mask;
        slot = (slot + 1u);
        if (slot == depth) slot = 0u;
    }

    mfc_write_tag_mask(drain_mask_for(depth));
    (void)mfc_read_tag_status_all();

    return (uint64_t)iterations * (uint64_t)csize;
}

uint32_t spu_dma_ring_ls_offset(void)
{
    return (uint32_t)(uintptr_t)dma_ls_ring;
}

#define DMA_SAT_TAGS    16u
#define DMA_SAT_TAGMASK 0xFFFF0000u// 16-31

uint64_t spu_dma_sat_kernel(uint64_t ea_base, uint32_t window_size, uint32_t iterations, uint32_t direction, uint32_t chunk_size, uint32_t stride, uint32_t *dec_ticks_out)
{
    uint32_t window_mask = window_size - 1u;
    uint32_t csize = clamp_chunk(chunk_size);
    uint32_t step  = stride ? stride : csize;
    uint32_t goff  = 0u;
    uint32_t poff  = window_size >> 1;
    uint32_t t0, t1;
    uint32_t i;

    spu_write_decrementer(0x7FFFFFFFu);
    t0 = spu_read_decrementer();

    if (direction == 1u) {
        for (i = 0u; i < iterations; i++) {
            mfc_put(dma_ls_ring[i & (DMA_MAX_QUEUE - 1u)], ea_base + poff, csize,
                    TAG_BASE + (i & (DMA_SAT_TAGS - 1u)), 0, 0);
            poff = (poff + step) & window_mask;
        }
    } else if (direction == 2u) {
        for (i = 0u; i < iterations; i += 2u) {
            mfc_get(dma_ls_ring[i & (DMA_MAX_QUEUE - 1u)], ea_base + goff, csize,
                    TAG_BASE + (i & (DMA_SAT_TAGS - 1u)), 0, 0);
            goff = (goff + step) & window_mask;
            mfc_put(dma_ls_ring[(i + 1u) & (DMA_MAX_QUEUE - 1u)], ea_base + poff, csize,
                    TAG_BASE + ((i + 1u) & (DMA_SAT_TAGS - 1u)), 0, 0);
            poff = (poff + step) & window_mask;
        }
    } else {
        for (i = 0u; i < iterations; i++) {
            mfc_get(dma_ls_ring[i & (DMA_MAX_QUEUE - 1u)], ea_base + goff, csize,
                    TAG_BASE + (i & (DMA_SAT_TAGS - 1u)), 0, 0);
            goff = (goff + step) & window_mask;
        }
    }

    mfc_write_tag_mask(DMA_SAT_TAGMASK);
    (void)mfc_read_tag_status_all();

    t1 = spu_read_decrementer();
    *dec_ticks_out = t0 - t1;

    return (uint64_t)iterations * (uint64_t)csize;
}

uint64_t spu_dma_getput_kernel(uint64_t ea_base, uint32_t window_size, uint32_t iterations, uint32_t queue_depth, uint32_t chunk_size)
{
    uint32_t window_mask = window_size - 1u;
    uint32_t depth = clamp_depth(queue_depth);
    uint32_t csize = clamp_chunk(chunk_size);
    uint32_t half  = depth >> 1;
    uint32_t goff  = 0u;
    uint32_t poff  = window_size >> 1;
    uint32_t slot, i, pairs;

    if (half == 0u) half = 1u;
    pairs = iterations >> 1;
    if (pairs < half) return 0;

    for (slot = 0u; slot < half; slot++) {
        mfc_get(dma_ls_ring[slot],        ea_base + goff, csize, TAG_BASE + slot, 0, 0);
        goff = (goff + csize) & window_mask;
        mfc_put(dma_ls_ring[half + slot], ea_base + poff, csize, TAG_BASE + half + slot, 0, 0);
        poff = (poff + csize) & window_mask;
    }

    slot = 0u;
    for (i = half; i < pairs; i++) {
        mfc_write_tag_mask(1u << (TAG_BASE + slot));
        (void)mfc_read_tag_status_all();
        mfc_get(dma_ls_ring[slot], ea_base + goff, csize, TAG_BASE + slot, 0, 0);
        goff = (goff + csize) & window_mask;

        mfc_write_tag_mask(1u << (TAG_BASE + half + slot));
        (void)mfc_read_tag_status_all();
        mfc_put(dma_ls_ring[half + slot], ea_base + poff, csize, TAG_BASE + half + slot, 0, 0);
        poff = (poff + csize) & window_mask;

        slot = (slot + 1u);
        if (slot == half) slot = 0u;
    }

    mfc_write_tag_mask(drain_mask_for(depth));
    (void)mfc_read_tag_status_all();

    return (uint64_t)pairs * 2u * (uint64_t)csize;
}
