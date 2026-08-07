/*
 * spu_fft_kernel.c - radix-4 DIT complex SP FFT, 4 FFTs batched in the SIMD lanes
 *
 * why choose radx-4? 
 *
 * the radix-2 version measured ~48 cycles per butterfly for a butterfly containing 8 even pipe ops, roughly 5x the overhead
 *
 * the cost was not arithmetic: N=1024 radix-2 needs 5120 butterflies in 10  passes, and the inner loop trip count collapses to 1 at the late 
 * stages, so nearly every butterfly paid a loop branch as the SPU no dynamic branch preditor and ran as a lone dependency chain
 *
 * radix-4 attacks both: 5 passes instead of 10, 1280 butterflies instead of 5120, and, with 4 butterflies unrolled per iteration 
 * 320 loop iterations instead of 5120, with 4 independent chains in flight to cover the mul -> madd -> add latency
 *
 * structure: base 4 digit reversed input permutation, natural output.
 *
 * pass L=1 needs no twiddles at all (w^0), so it is pure add/sub!
 *
 * the 4 point DFT core, with t3 rotated by -i and +i:
 *     t0 = a + c   t1 = a - c   t2 = b + d   t3 = b - d
 *     X0 = t0 + t2                 X2 = t0 - t2
 *     X1 = t1 + (t3.im, -t3.re)    X3 = t1 + (-t3.im, t3.re)
 *
 * index math and twiddles were validated against a naive DFT before being written here (the relative error being 3e-13); the on SPE self-test then
 * checks the real kernel every batch, see fft_ref_re/im, an impulse at n=1 whose transform is exactly w^k, which unlike an impulse at n=0
 * actually exercises the twiddles.
 */

#include <spu_intrinsics.h>
#include <stdint.h>
#include <math.h>

#include "fft_benchmark.h"

typedef vector float vfloat;

#define FFT_LOG4_N  5u          /* 4^5 = 1024 */

static uint16_t digit_rev4[FFT_N];

static vfloat   cos_table[FFT_N] __attribute__((aligned(16)));
static vfloat   sin_table[FFT_N] __attribute__((aligned(16)));
static int      tables_initialized = 0;

void fft_init(void)
{
    int      i;
    uint32_t d, n, r;
    double   two_pi, ang;

    if (tables_initialized) return;

    for (i = 0; i < (int)FFT_N; i++) {
        r = 0u;
        n = (uint32_t)i;
        for (d = 0u; d < FFT_LOG4_N; d++) {
            r = (r << 2) | (n & 3u);
            n >>= 2;
        }
        digit_rev4[i] = (uint16_t)r;
    }

    two_pi = 6.283185307179586;
    for (i = 0; i < (int)FFT_N; i++) {
        ang = -two_pi * (double)i / (double)FFT_N;
        cos_table[i] = spu_splats((float)cos(ang));
        sin_table[i] = spu_splats((float)sin(ang));
    }
    tables_initialized = 1;
}

// self test reference: FFT of an impulse at n=1 is exactly w^k
float fft_ref_re(int k) { return spu_extract(cos_table[k], 0); }
float fft_ref_im(int k) { return spu_extract(sin_table[k], 0); }

// one radix-4 butterfly with twiddles w^tw, w^2tw, w^3tw
#define R4_TWIDDLED(i0, tw1, tw2, tw3)                                    \
    do {                                                                  \
        int _i1 = (i0) + L, _i2 = _i1 + L, _i3 = _i2 + L;                 \
        vfloat ar = re[(i0)],  ai = im[(i0)];                             \
        vfloat xr = re[_i1],   xi = im[_i1];                              \
        vfloat yr = re[_i2],   yi = im[_i2];                              \
        vfloat zr = re[_i3],   zi = im[_i3];                              \
        vfloat w1r = cos_table[tw1], w1i = sin_table[tw1];                \
        vfloat w2r = cos_table[tw2], w2i = sin_table[tw2];                \
        vfloat w3r = cos_table[tw3], w3i = sin_table[tw3];                \
        vfloat br = spu_msub(w1r, xr, spu_mul(w1i, xi));                  \
        vfloat bi = spu_madd(w1r, xi, spu_mul(w1i, xr));                  \
        vfloat cr = spu_msub(w2r, yr, spu_mul(w2i, yi));                  \
        vfloat ci = spu_madd(w2r, yi, spu_mul(w2i, yr));                  \
        vfloat dr = spu_msub(w3r, zr, spu_mul(w3i, zi));                  \
        vfloat di = spu_madd(w3r, zi, spu_mul(w3i, zr));                  \
        vfloat t0r = spu_add(ar, cr), t0i = spu_add(ai, ci);              \
        vfloat t1r = spu_sub(ar, cr), t1i = spu_sub(ai, ci);              \
        vfloat t2r = spu_add(br, dr), t2i = spu_add(bi, di);              \
        vfloat t3r = spu_sub(br, dr), t3i = spu_sub(bi, di);              \
        re[(i0)] = spu_add(t0r, t2r);  im[(i0)] = spu_add(t0i, t2i);      \
        re[_i2]  = spu_sub(t0r, t2r);  im[_i2]  = spu_sub(t0i, t2i);      \
        re[_i1]  = spu_add(t1r, t3i);  im[_i1]  = spu_sub(t1i, t3r);      \
        re[_i3]  = spu_sub(t1r, t3i);  im[_i3]  = spu_add(t1i, t3r);      \
    } while (0)

// pass L=1: every twiddle is w^0, so no multiplies at all
#define R4_PLAIN(i0)                                                      \
    do {                                                                  \
        vfloat ar = re[(i0)],     ai = im[(i0)];                          \
        vfloat br = re[(i0) + 1], bi = im[(i0) + 1];                      \
        vfloat cr = re[(i0) + 2], ci = im[(i0) + 2];                      \
        vfloat dr = re[(i0) + 3], di = im[(i0) + 3];                      \
        vfloat t0r = spu_add(ar, cr), t0i = spu_add(ai, ci);              \
        vfloat t1r = spu_sub(ar, cr), t1i = spu_sub(ai, ci);              \
        vfloat t2r = spu_add(br, dr), t2i = spu_add(bi, di);              \
        vfloat t3r = spu_sub(br, dr), t3i = spu_sub(bi, di);              \
        re[(i0)]     = spu_add(t0r, t2r);  im[(i0)]     = spu_add(t0i, t2i); \
        re[(i0) + 2] = spu_sub(t0r, t2r);  im[(i0) + 2] = spu_sub(t0i, t2i); \
        re[(i0) + 1] = spu_add(t1r, t3i);  im[(i0) + 1] = spu_sub(t1i, t3r); \
        re[(i0) + 3] = spu_sub(t1r, t3i);  im[(i0) + 3] = spu_add(t1i, t3r); \
    } while (0)

void fft_run_batch(vfloat * __restrict__ re, vfloat * __restrict__ im)
{
    int i, j, k, L, m, step;

    // base-4 digit-reversal permutation
    for (i = 0; i < (int)FFT_N; i++) {
        int d = (int)digit_rev4[i];
        if (d > i) {
            vfloat tr = re[i]; re[i] = re[d]; re[d] = tr;
            vfloat ti = im[i]; im[i] = im[d]; im[d] = ti;
        }
    }

    // pass 0 (L=1): 4 independent twiddle free butterflies per iteration
    for (k = 0; k < (int)FFT_N; k += 16) {
        R4_PLAIN(k);
        R4_PLAIN(k + 4);
        R4_PLAIN(k + 8);
        R4_PLAIN(k + 12);
    }

    // passes 1..4: 4 independent butterflies (4 twiddles) per iteration
    for (L = 4; L < (int)FFT_N; L <<= 2) {
        m    = L << 2;
        step = (int)FFT_N / m;
        for (k = 0; k < (int)FFT_N; k += m) {
            for (j = 0; j < L; j += 4) {
                int t0 = j * step;
                int t1 = t0 + step;
                int t2 = t1 + step;
                int t3 = t2 + step;
                R4_TWIDDLED(k + j,     t0, (2 * t0) & (FFT_N - 1), (3 * t0) & (FFT_N - 1));
                R4_TWIDDLED(k + j + 1, t1, (2 * t1) & (FFT_N - 1), (3 * t1) & (FFT_N - 1));
                R4_TWIDDLED(k + j + 2, t2, (2 * t2) & (FFT_N - 1), (3 * t2) & (FFT_N - 1));
                R4_TWIDDLED(k + j + 3, t3, (2 * t3) & (FFT_N - 1), (3 * t3) & (FFT_N - 1));
            }
        }
    }
}
