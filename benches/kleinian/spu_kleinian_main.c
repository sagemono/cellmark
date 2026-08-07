// simd hell, fable 5 did a good job at this.

#include <spu_intrinsics.h>
#include <spu_mfcio.h>
#include <stdint.h>
#include <math.h>

#include "kleinian_benchmark.h"

typedef vector float        vfloat;
typedef vector unsigned int vuint;
typedef vector signed int   vint;

#define TAG_PARAMS 0
#define TAG_ROW    1
#define TAG_ROW2   2

static klein_params_t ls_params __attribute__((aligned(128)));
static klein_result_t ls_result __attribute__((aligned(128)));

/* Output strip: rays complete out of order inside a strip, whole
 * strips go out in order. Sized for the max render width. */
#define KSTRIP_ROWS 8u
static uint32_t strip_buf[2][KSTRIP_ROWS * KLEIN_MAX_W] __attribute__((aligned(128)));
/* primary-hit distance per pixel (for the RSX DoF post pass) */
static float    depth_strip[2][KSTRIP_ROWS * KLEIN_MAX_W] __attribute__((aligned(128)));

/* RSX cone-march prepass map: conservative empty distance per 4x4
 * render-pixel block. Only this SPE's tile rows are fetched (whole-map
 * DMA wasted ~49 KB of LS - that bought the 8-row strips above). */
#define KPRE_MAX_W  160u
#define KPRE_TILE_H 25u
static float pre_map[KPRE_MAX_W * KPRE_TILE_H] __attribute__((aligned(128)));
static uint32_t g_pre_on = 0;
static uint32_t g_pre_row0 = 0;
static float    g_pre_safety = 1.0f;

/* Fractal params hoisted to file scope so the hot DE doesn't re-read the
 * param struct. Set once in main() from ls_params. */
static vfloat g_csize_x, g_csize_y, g_csize_z;   /* box-fold cell, splatted */
static vfloat g_cvec_x,  g_cvec_y,  g_cvec_z;    /* julia seed, splatted */
static vfloat g_off_x,   g_off_y,   g_off_z;     /* basic-shape translation */
static vfloat g_size;        /* inversion sphere radius^2 */
static vfloat g_de_offset;
static vfloat g_dist_mult;
static vfloat g_pz_par;
static int    g_iters;

static const vfloat VZERO = { 0.0f, 0.0f, 0.0f, 0.0f };

static inline void dma_wait(uint32_t tag)
{
    mfc_write_tag_mask(1u << tag);
    (void)mfc_read_tag_status_all();
}

/* Refined reciprocal (12-bit estimate + 1 Newton), 4 lanes. */
static inline vfloat recip4(vfloat x)
{
    vfloat r = spu_re(x);
    return spu_mul(r, spu_sub(spu_splats(2.0f), spu_mul(x, r)));
}

/* Refined sqrt via rsqrt estimate, 4 lanes. x=0 lanes give 0 because
 * SPU SP multiplies 0 * huge = 0 (no inf/nan). */
static inline vfloat sqrt4(vfloat x)
{
    vfloat r  = spu_rsqrte(x);
    vfloat rr = spu_mul(r, r);
    vfloat hx = spu_mul(spu_splats(0.5f), x);
    r = spu_mul(r, spu_sub(spu_splats(1.5f), spu_mul(hx, rr)));
    return spu_mul(x, r);
}

static inline vfloat abs4(vfloat x)
{
    return (vfloat)spu_andc((vuint)x, spu_splats(0x80000000u));
}

/* Bhaskara sine with round-to-nearest 2pi range reduction; ~0.002 max
 * error, only used for the pastel trap palette. */
static inline vfloat sin4(vfloat t)
{
    vfloat inv2pi = spu_splats(0.15915494f);
    vfloat two_pi = spu_splats(6.2831853f);
    vfloat pi     = spu_splats(3.14159265f);
    vuint  tsign  = spu_and((vuint)t, spu_splats(0x80000000u));
    vfloat half   = (vfloat)spu_or((vuint)spu_splats(0.5f), tsign);
    vfloat k  = spu_convtf(spu_convts(spu_madd(t, inv2pi, half), 0), 0);
    vfloat r  = spu_nmsub(k, two_pi, t);
    vfloat ar = abs4(r);
    vfloat pm = spu_mul(ar, spu_sub(pi, ar));
    vfloat s  = spu_mul(spu_mul(spu_splats(16.0f), pm), recip4(spu_nmsub(spu_splats(4.0f), pm, spu_splats(49.348022f))));
    return (vfloat)spu_or(spu_and((vuint)r, spu_splats(0x80000000u)), (vuint)s);
}

/* Per-component clamp(p, -C, C). */
static inline vfloat clamp_sym4(vfloat p, vfloat c)
{
    vfloat negc = spu_sub(VZERO, c);
    vfloat t = spu_sel(p, c,    spu_cmpgt(p, c));        /* min(p, c) */
    t        = spu_sel(negc, t, spu_cmpgt(t, negc));     /* max(t, -c) */
    return t;
}

/* knighty's basic shape, Reflectoids variant with default.cfg
 * simplifications: Ziter=0 (no z fold), TThickness~=0, ZHole>0.
 * Note the abs() on the second term - Reflectoids' anti-banding fix. */
static inline vfloat d_pzshape4(vfloat px, vfloat py, vfloat pz)
{
    vfloat l2    = spu_madd(py, py, spu_mul(px, px));
    vfloat lxy   = sqrt4(l2);
    vfloat rxy   = spu_sub(lxy, g_pz_par);
    vfloat d2    = spu_madd(pz, pz, l2);
    /* fused rsqrt instead of sqrt+recip: shorter chain, and the d2=0
     * lane self-heals (numerator 0, 0 * huge = 0 in SPU SP) */
    vfloat r     = spu_rsqrte(d2);
    vfloat rr    = spu_mul(r, r);
    vfloat rinv  = spu_mul(r, spu_sub(spu_splats(1.5f), spu_mul(spu_mul(spu_splats(0.5f), d2), rr)));
    vfloat shape = abs4(spu_mul(spu_mul(lxy, pz), rinv));
    return spu_sel(shape, rxy, spu_cmpgt(rxy, shape));
}

/* The Pseudo-Kleinian distance estimator.
 *
 * The DE's recurrence is long and thin: box fold -> r2 (3 dependent
 * madds) -> reciprocal (3 more) -> scale -> seed is ~60 cycles of
 * 6-cycle SP latency, while one 4-ray group only issues ~32 even-pipe
 * ops to fill it. A single group therefore runs the pipe at about half
 * rate no matter how well it is written - the same chain-depth trap the
 * PPE kernels fell into, one loop deeper.
 *
 * So march TWO independent 4-ray groups through one loop body. The
 * groups never touch each other, so their ops interleave freely and the
 * issue slots the recurrence leaves idle get filled. 8 rays per call.
 */
static inline __attribute__((always_inline))
void d_pklein8(vfloat px0, vfloat py0, vfloat pz0, vfloat px1, vfloat py1, vfloat pz1, vfloat *de0, vfloat *de1)
{
    vfloat df0 = spu_splats(1.0f), df1 = df0;
    vfloat two = spu_splats(2.0f);
    vfloat one = spu_splats(1.0f);
    int    i;

    for (i = 0; i < g_iters; i++) {
        /* box fold: p = 2*clamp(p, -C, C) - p */
        px0 = spu_msub(two, clamp_sym4(px0, g_csize_x), px0);
        px1 = spu_msub(two, clamp_sym4(px1, g_csize_x), px1);
        py0 = spu_msub(two, clamp_sym4(py0, g_csize_y), py0);
        py1 = spu_msub(two, clamp_sym4(py1, g_csize_y), py1);
        pz0 = spu_msub(two, clamp_sym4(pz0, g_csize_z), pz0);
        pz1 = spu_msub(two, clamp_sym4(pz1, g_csize_z), pz1);

        /* sphere inversion: k = max(Size/r2, 1); p *= k */
        {
            vfloat r20 = spu_madd(pz0, pz0, spu_madd(py0, py0, spu_mul(px0, px0)));
            vfloat r21 = spu_madd(pz1, pz1, spu_madd(py1, py1, spu_mul(px1, px1)));
            vfloat k0  = spu_mul(g_size, recip4(r20));
            vfloat k1  = spu_mul(g_size, recip4(r21));
            k0 = spu_sel(one, k0, spu_cmpgt(k0, one));
            k1 = spu_sel(one, k1, spu_cmpgt(k1, one));
            px0 = spu_mul(px0, k0);  px1 = spu_mul(px1, k1);
            py0 = spu_mul(py0, k0);  py1 = spu_mul(py1, k1);
            pz0 = spu_mul(pz0, k0);  pz1 = spu_mul(pz1, k1);
            df0 = spu_mul(df0, k0);  df1 = spu_mul(df1, k1);
        }

        /* julia seed */
        px0 = spu_add(px0, g_cvec_x);  px1 = spu_add(px1, g_cvec_x);
        py0 = spu_add(py0, g_cvec_y);  py1 = spu_add(py1, g_cvec_y);
        pz0 = spu_add(pz0, g_cvec_z);  pz1 = spu_add(pz1, g_cvec_z);
    }

    /* basic shape, scaled by accumulated DE factor. SIGNED (Reflectoids
     * drops the abs wrapper - interior rays carry negative DE). df is
     * always positive here (k >= 1). */
    {
        vfloat s0 = d_pzshape4(spu_sub(px0, g_off_x), spu_sub(py0, g_off_y), spu_sub(pz0, g_off_z));
        vfloat s1 = d_pzshape4(spu_sub(px1, g_off_x), spu_sub(py1, g_off_y), spu_sub(pz1, g_off_z));
        *de0 = spu_msub(spu_mul(g_dist_mult, s0), recip4(df0), g_de_offset);
        *de1 = spu_msub(spu_mul(g_dist_mult, s1), recip4(df1), g_de_offset);
    }
}

/* single-group wrapper for the shading paths, which are not the hot loop */
static vfloat d_pklein4(vfloat px, vfloat py, vfloat pz)
{
    vfloat de0, de1;
    d_pklein8(px, py, pz, px, py, pz, &de0, &de1);
    return de0;
}

/* All FOUR march groups through ONE fold loop. The two-group body
 * issues ~61 even-pipe ops under the ~85-cycle recurrence (the recip4
 * Newton alone is ~29 of it) - ~75% occupancy, and spu-gcc compiles
 * two adjacent d_pklein8 calls as two SEQUENTIAL loops, it never jams
 * them (verified in the disassembly). Four groups issue ~122+ ops and
 * saturate the pipe. */
static inline __attribute__((always_inline))
void d_pklein16(vfloat px0, vfloat py0, vfloat pz0, vfloat px1, vfloat py1, vfloat pz1, vfloat px2, vfloat py2, vfloat pz2, vfloat px3, vfloat py3, vfloat pz3, vfloat *de0, vfloat *de1, vfloat *de2, vfloat *de3)
{
    vfloat df0 = spu_splats(1.0f), df1 = df0, df2 = df0, df3 = df0;
    vfloat two = spu_splats(2.0f);
    vfloat one = spu_splats(1.0f);
    int    i;

    for (i = 0; i < g_iters; i++) {
        px0 = spu_msub(two, clamp_sym4(px0, g_csize_x), px0);
        px1 = spu_msub(two, clamp_sym4(px1, g_csize_x), px1);
        px2 = spu_msub(two, clamp_sym4(px2, g_csize_x), px2);
        px3 = spu_msub(two, clamp_sym4(px3, g_csize_x), px3);
        py0 = spu_msub(two, clamp_sym4(py0, g_csize_y), py0);
        py1 = spu_msub(two, clamp_sym4(py1, g_csize_y), py1);
        py2 = spu_msub(two, clamp_sym4(py2, g_csize_y), py2);
        py3 = spu_msub(two, clamp_sym4(py3, g_csize_y), py3);
        pz0 = spu_msub(two, clamp_sym4(pz0, g_csize_z), pz0);
        pz1 = spu_msub(two, clamp_sym4(pz1, g_csize_z), pz1);
        pz2 = spu_msub(two, clamp_sym4(pz2, g_csize_z), pz2);
        pz3 = spu_msub(two, clamp_sym4(pz3, g_csize_z), pz3);

        {
            vfloat r20 = spu_madd(pz0, pz0, spu_madd(py0, py0, spu_mul(px0, px0)));
            vfloat r21 = spu_madd(pz1, pz1, spu_madd(py1, py1, spu_mul(px1, px1)));
            vfloat r22 = spu_madd(pz2, pz2, spu_madd(py2, py2, spu_mul(px2, px2)));
            vfloat r23 = spu_madd(pz3, pz3, spu_madd(py3, py3, spu_mul(px3, px3)));
            /* no r2==0 guard: SPU SP has no inf/nan, frest saturates,
             * and a measure-zero degenerate lane goes bogus instead of
             * poisoning anything (same property sqrt4 leans on) */
            vfloat k0  = spu_mul(g_size, recip4(r20));
            vfloat k1  = spu_mul(g_size, recip4(r21));
            vfloat k2  = spu_mul(g_size, recip4(r22));
            vfloat k3  = spu_mul(g_size, recip4(r23));
            k0 = spu_sel(one, k0, spu_cmpgt(k0, one));
            k1 = spu_sel(one, k1, spu_cmpgt(k1, one));
            k2 = spu_sel(one, k2, spu_cmpgt(k2, one));
            k3 = spu_sel(one, k3, spu_cmpgt(k3, one));
            px0 = spu_mul(px0, k0);  px1 = spu_mul(px1, k1);
            px2 = spu_mul(px2, k2);  px3 = spu_mul(px3, k3);
            py0 = spu_mul(py0, k0);  py1 = spu_mul(py1, k1);
            py2 = spu_mul(py2, k2);  py3 = spu_mul(py3, k3);
            pz0 = spu_mul(pz0, k0);  pz1 = spu_mul(pz1, k1);
            pz2 = spu_mul(pz2, k2);  pz3 = spu_mul(pz3, k3);
            df0 = spu_mul(df0, k0);  df1 = spu_mul(df1, k1);
            df2 = spu_mul(df2, k2);  df3 = spu_mul(df3, k3);
        }

        px0 = spu_add(px0, g_cvec_x);  px1 = spu_add(px1, g_cvec_x);
        px2 = spu_add(px2, g_cvec_x);  px3 = spu_add(px3, g_cvec_x);
        py0 = spu_add(py0, g_cvec_y);  py1 = spu_add(py1, g_cvec_y);
        py2 = spu_add(py2, g_cvec_y);  py3 = spu_add(py3, g_cvec_y);
        pz0 = spu_add(pz0, g_cvec_z);  pz1 = spu_add(pz1, g_cvec_z);
        pz2 = spu_add(pz2, g_cvec_z);  pz3 = spu_add(pz3, g_cvec_z);
    }

    {
        vfloat s0 = d_pzshape4(spu_sub(px0, g_off_x), spu_sub(py0, g_off_y), spu_sub(pz0, g_off_z));
        vfloat s1 = d_pzshape4(spu_sub(px1, g_off_x), spu_sub(py1, g_off_y), spu_sub(pz1, g_off_z));
        vfloat s2 = d_pzshape4(spu_sub(px2, g_off_x), spu_sub(py2, g_off_y), spu_sub(pz2, g_off_z));
        vfloat s3 = d_pzshape4(spu_sub(px3, g_off_x), spu_sub(py3, g_off_y), spu_sub(pz3, g_off_z));
        *de0 = spu_msub(spu_mul(g_dist_mult, s0), recip4(df0), g_de_offset);
        *de1 = spu_msub(spu_mul(g_dist_mult, s1), recip4(df1), g_de_offset);
        *de2 = spu_msub(spu_mul(g_dist_mult, s2), recip4(df2), g_de_offset);
        *de3 = spu_msub(spu_mul(g_dist_mult, s3), recip4(df3), g_de_offset);
    }
}

/* log2(min_dist) for the fog blend */
static float  g_log2_mindist;
/* pastel trap palette (PKColor/ColRatio), driven by the hue control */
static float  g_colratio, g_pkcol_r, g_pkcol_g, g_pkcol_b;

static void calc_color8(vfloat px0, vfloat py0, vfloat pz0, vfloat px1, vfloat py1, vfloat pz1, vfloat *cr0, vfloat *cg0, vfloat *cb0, vfloat *cr1, vfloat *cg1, vfloat *cb1)
{
    /* Reflectoids colouring: rmin starts huge (pure orbit minimum), the
     * palette is mix(vec3(sqrt(rmin)), 0.5+0.5*sin(col.z*PKColor),
     * ColRatio) - grey base with the sin palette on top. Only the z
     * fold-distance accumulates. Two independent groups share the fold
     * loop (chain-depth rule, same as d_pklein8). */
    vfloat colb0 = VZERO, colb1 = VZERO;
    vfloat rmin0 = spu_splats(10000.0f), rmin1 = rmin0;
    vfloat two = spu_splats(2.0f);
    vfloat one = spu_splats(1.0f);
    int    i;

    for (i = 0; i < (int)ls_params.color_iters; i++) {
        vfloat nx0 = spu_msub(two, clamp_sym4(px0, g_csize_x), px0);
        vfloat nx1 = spu_msub(two, clamp_sym4(px1, g_csize_x), px1);
        vfloat ny0 = spu_msub(two, clamp_sym4(py0, g_csize_y), py0);
        vfloat ny1 = spu_msub(two, clamp_sym4(py1, g_csize_y), py1);
        vfloat nz0 = spu_msub(two, clamp_sym4(pz0, g_csize_z), pz0);
        vfloat nz1 = spu_msub(two, clamp_sym4(pz1, g_csize_z), pz1);
        colb0 = spu_add(colb0, abs4(spu_sub(pz0, nz0)));
        colb1 = spu_add(colb1, abs4(spu_sub(pz1, nz1)));
        px0 = nx0; py0 = ny0; pz0 = nz0;
        px1 = nx1; py1 = ny1; pz1 = nz1;

        {
            vfloat r20 = spu_madd(pz0, pz0, spu_madd(py0, py0, spu_mul(px0, px0)));
            vfloat r21 = spu_madd(pz1, pz1, spu_madd(py1, py1, spu_mul(px1, px1)));
            vfloat k0 = spu_mul(g_size, recip4(r20));
            vfloat k1 = spu_mul(g_size, recip4(r21));
            k0 = spu_sel(one, k0, spu_cmpgt(k0, one));
            k1 = spu_sel(one, k1, spu_cmpgt(k1, one));
            px0 = spu_mul(px0, k0);  px1 = spu_mul(px1, k1);
            py0 = spu_mul(py0, k0);  py1 = spu_mul(py1, k1);
            pz0 = spu_mul(pz0, k0);  pz1 = spu_mul(pz1, k1);
        }
        px0 = spu_add(px0, g_cvec_x);  px1 = spu_add(px1, g_cvec_x);
        py0 = spu_add(py0, g_cvec_y);  py1 = spu_add(py1, g_cvec_y);
        pz0 = spu_add(pz0, g_cvec_z);  pz1 = spu_add(pz1, g_cvec_z);

        {
            vfloat r20 = spu_madd(pz0, pz0, spu_madd(py0, py0, spu_mul(px0, px0)));
            vfloat r21 = spu_madd(pz1, pz1, spu_madd(py1, py1, spu_mul(px1, px1)));
            rmin0 = spu_sel(r20, rmin0, spu_cmpgt(r20, rmin0));
            rmin1 = spu_sel(r21, rmin1, spu_cmpgt(r21, rmin1));
        }
    }

    {
        vfloat half = spu_splats(0.5f);
        /* hue rotates the palette phases */
        vfloat hph = spu_splats(ls_params.hue * 6.2831853f);
        vfloat cr_ = spu_splats(g_colratio);
        vfloat grey0 = sqrt4(rmin0), grey1 = sqrt4(rmin1);
        vfloat tr0 = spu_madd(sin4(spu_madd(colb0, spu_splats(g_pkcol_r), hph)), half, half);
        vfloat tr1 = spu_madd(sin4(spu_madd(colb1, spu_splats(g_pkcol_r), hph)), half, half);
        vfloat tg0 = spu_madd(sin4(spu_madd(colb0, spu_splats(g_pkcol_g), hph)), half, half);
        vfloat tg1 = spu_madd(sin4(spu_madd(colb1, spu_splats(g_pkcol_g), hph)), half, half);
        vfloat tb0 = spu_madd(sin4(spu_madd(colb0, spu_splats(g_pkcol_b), hph)), half, half);
        vfloat tb1 = spu_madd(sin4(spu_madd(colb1, spu_splats(g_pkcol_b), hph)), half, half);
        *cr0 = spu_madd(spu_sub(tr0, grey0), cr_, grey0);
        *cr1 = spu_madd(spu_sub(tr1, grey1), cr_, grey1);
        *cg0 = spu_madd(spu_sub(tg0, grey0), cr_, grey0);
        *cg1 = spu_madd(spu_sub(tg1, grey1), cr_, grey1);
        *cb0 = spu_madd(spu_sub(tb0, grey0), cr_, grey0);
        *cb1 = spu_madd(spu_sub(tb1, grey1), cr_, grey1);
    }
}

/* coarse log2 for the dist_to_color fog blend: exponent + linear
 * mantissa, ~0.09 max error - invisible inside a clamped colour mix */
static inline vfloat log2_approx4(vfloat x)
{
    vuint  bits = (vuint)x;
    vfloat e = spu_convtf((vint)spu_sub((vint)spu_and(spu_rlmask(bits, -23), spu_splats(0xffu)), spu_splats(127)), 0);
    vfloat m = (vfloat)spu_or(spu_and(bits, spu_splats(0x007fffffu)), spu_splats(0x3f800000u));
    return spu_add(e, spu_sub(m, spu_splats(1.0f)));
}

static inline vfloat clamp01_4(vfloat x)
{
    x = spu_sel(x, VZERO, spu_cmpgt(VZERO, x));
    x = spu_sel(x, spu_splats(1.0f), spu_cmpgt(x, spu_splats(1.0f)));
    return x;
}

static inline vuint pack_argb4(vfloat r, vfloat g, vfloat b)
{
    /* gamma-2 encode (sqrt): the display expects gamma-encoded values;
     * writing linear crushed the midtones into neon saturation, which
     * is most of why the old render looked nothing like boxplorer2 on
     * an sRGB monitor */
    vfloat scale = spu_splats(255.0f);
    vuint  ir = spu_convtu(spu_mul(sqrt4(clamp01_4(r)), scale), 0);
    vuint  ig = spu_convtu(spu_mul(sqrt4(clamp01_4(g)), scale), 0);
    vuint  ib = spu_convtu(spu_mul(sqrt4(clamp01_4(b)), scale), 0);
    return spu_or(spu_splats(0xff000000u), spu_or(spu_sl(ir, spu_splats(16u)), spu_or(spu_sl(ig, spu_splats(8u)), ib)));
}

/* per-pixel dither in [0,1) - Reflectoids jitters the initial step and
 * the glow by a hash of the fragment coordinate */
static inline float noise1(uint32_t x, uint32_t y)
{
    uint32_t h = x * 2654435761u ^ (y * 40503u + 0x9e3779b9u);
    h ^= h >> 13; h *= 0x85ebca6bu; h ^= h >> 16;
    return (float)(h & 0xFFFFFFu) * (1.0f / 16777216.0f);
}

#define KLEIN_ULP   5.96046448e-8f

/* over-relaxed sphere tracing (Keinert et al.): march by W = OMEGA * D
 * but keep the unrelaxed D for convergence/shading; a step whose new
 * sphere no longer overlaps the previous one rolls back to the previous
 * sphere's boundary and re-evaluates there. Glow is compensated by
 * OMEGA so the reduced step counts don't thin the haze. */
#define KW_OMEGA 1.4f

/* NO iteration LoD: dropping fold iterations once the pixel cone
 * (proportional to ray t) exceeds their detail scale looks free, but
 * the fused 16-wide loop runs ONE trip count and compaction refills a
 * retired lane with a fresh t~0 ray constantly - a young lane vetoes
 * every call. Measured: avg iters/call = the full count to 2 decimals
 * even with the first threshold at t=0.1. Per-group trip counts would
 * unfuse the fold (a measured 1.14-1.17x). Don't re-try this. */

typedef struct {
    vfloat px, py, pz;      /* ray origin (moves per bounce) */
    vfloat dx, dy, dz;      /* ray dir (reflects per bounce) */
    vfloat totalD, D;
    vfloat noise, refpart;
    vfloat fr, fg, fb;      /* accumulated colour */
    vuint  sb;              /* interior sign bit */
    vuint  cont;            /* lanes still bouncing */
} kray4_t;

/* shade the current stops of TWO 4-ray groups, accumulate their
 * weighted colours, and turn hit lanes into their reflection rays.
 * The AO tap chain and the colour fold are serial per group, so
 * pairing two groups fills their issue gaps the same way the march
 * DE pairs its groups. */
static void shade_bounce8(kray4_t *A, kray4_t *B,
                          vuint steps_a, vuint steps_b, vuint *vde)
{
    const vfloat MAX_DIST = spu_splats(10.0f);
    vfloat min_dist = spu_splats(ls_params.min_dist);
    vfloat bg_r = spu_splats(0.07f), bg_g = spu_splats(0.06f), bg_b = spu_splats(0.16f);
    vfloat glow_r = spu_splats(0.03f), glow_g = spu_splats(0.4f), glow_b = spu_splats(0.4f);
    vfloat cra = bg_r, cga = bg_g, cba = bg_b;
    vfloat crb = bg_r, cgb = bg_g, cbb = bg_b;
    vfloat tpda = spu_add(A->totalD, A->D);
    vfloat tpdb = spu_add(B->totalD, B->D);
    vfloat hxpa = spu_madd(A->dx, tpda, A->px);
    vfloat hypa = spu_madd(A->dy, tpda, A->py);
    vfloat hzpa = spu_madd(A->dz, tpda, A->pz);
    vfloat hxpb = spu_madd(B->dx, tpdb, B->px);
    vfloat hypb = spu_madd(B->dy, tpdb, B->py);
    vfloat hzpb = spu_madd(B->dz, tpdb, B->pz);
    vuint  hita = spu_and(A->cont, spu_cmpgt(MAX_DIST, A->totalD));
    vuint  hitb = spu_and(B->cont, spu_cmpgt(MAX_DIST, B->totalD));
    uint32_t hits = spu_extract(spu_gather(spu_or(hita, hitb)), 0);

    if (hits) {
        vfloat D1a = spu_mul(spu_mul(min_dist, spu_splats(0.5f)), A->totalD);
        vfloat D1b = spu_mul(spu_mul(min_dist, spu_splats(0.5f)), B->totalD);
        vfloat epsf = spu_splats(256.0f * KLEIN_ULP);
        vfloat epsa = spu_sel(epsf, D1a, spu_cmpgt(D1a, epsf));
        vfloat epsb = spu_sel(epsf, D1b, spu_cmpgt(D1b, epsf));
        vfloat ta0, ta1, ta2, ta3, tb0, tb1, tb2, tb3;

        /* tetrahedral normals: 4 taps per group instead of 6 central
         * differences, packed as two SATURATED 16-wide calls (was 6
         * half-occupied 8-wide ones). The one deviation from
         * boxplorer2's math - indistinguishable after shading.
         * Taps: (+,-,-) (-,+,-) (-,-,+) (+,+,+). */
        d_pklein16(spu_add(hxpa, epsa), spu_sub(hypa, epsa), spu_sub(hzpa, epsa), spu_sub(hxpa, epsa), spu_add(hypa, epsa), spu_sub(hzpa, epsa), spu_add(hxpb, epsb), spu_sub(hypb, epsb), spu_sub(hzpb, epsb), spu_sub(hxpb, epsb), spu_add(hypb, epsb), spu_sub(hzpb, epsb), &ta0, &ta1, &tb0, &tb1);
        d_pklein16(spu_sub(hxpa, epsa), spu_sub(hypa, epsa), spu_add(hzpa, epsa), spu_add(hxpa, epsa), spu_add(hypa, epsa), spu_add(hzpa, epsa), spu_sub(hxpb, epsb), spu_sub(hypb, epsb), spu_add(hzpb, epsb), spu_add(hxpb, epsb), spu_add(hypb, epsb), spu_add(hzpb, epsb), &ta2, &ta3, &tb2, &tb3);
        *vde = spu_add(*vde, spu_add(spu_and(hita, spu_splats(4u)), spu_and(hitb, spu_splats(4u))));

        {
            vfloat nxa = spu_add(spu_sub(ta0, ta1), spu_sub(ta3, ta2));
            vfloat nya = spu_add(spu_sub(ta1, ta0), spu_sub(ta3, ta2));
            vfloat nza = spu_add(spu_sub(ta2, ta0), spu_sub(ta3, ta1));
            vfloat nxb = spu_add(spu_sub(tb0, tb1), spu_sub(tb3, tb2));
            vfloat nyb = spu_add(spu_sub(tb1, tb0), spu_sub(tb3, tb2));
            vfloat nzb = spu_add(spu_sub(tb2, tb0), spu_sub(tb3, tb1));
            vfloat lena = sqrt4(spu_madd(nza, nza, spu_madd(nya, nya, spu_mul(nxa, nxa))));
            vfloat lenb = sqrt4(spu_madd(nzb, nzb, spu_madd(nyb, nyb, spu_mul(nxb, nxb))));
            vfloat inva = recip4(lena), invb = recip4(lenb);
            inva = spu_sel(VZERO, inva, spu_cmpgt(lena, VZERO));
            invb = spu_sel(VZERO, invb, spu_cmpgt(lenb, VZERO));
            nxa = spu_mul(nxa, inva); nya = spu_mul(nya, inva); nza = spu_mul(nza, inva);
            nxb = spu_mul(nxb, invb); nyb = spu_mul(nyb, invb); nzb = spu_mul(nzb, invb);
            /* interior rays flip the normal */
            nxa = (vfloat)spu_xor((vuint)nxa, A->sb);
            nya = (vfloat)spu_xor((vuint)nya, A->sb);
            nza = (vfloat)spu_xor((vuint)nza, A->sb);
            nxb = (vfloat)spu_xor((vuint)nxb, B->sb);
            nyb = (vfloat)spu_xor((vuint)nyb, B->sb);
            nzb = (vfloat)spu_xor((vuint)nzb, B->sb);

            {
                vfloat sra, sga, sba2, srb, sgb, sbb2;
                calc_color8(hxpa, hypa, hzpa, hxpb, hypb, hzpb, &sra, &sga, &sba2, &srb, &sgb, &sbb2);

                /* blinn-phong: light = normalize(1.0, 0.5, 0.7), view = -dir */
                {
                    vfloat linv = spu_splats(0.75955453f);
                    vfloat lx = spu_mul(spu_splats(1.0f), linv);
                    vfloat ly = spu_mul(spu_splats(0.5f), linv);
                    vfloat lz = spu_mul(spu_splats(0.7f), linv);
                    vfloat hvxa = spu_sub(lx, A->dx), hvya = spu_sub(ly, A->dy), hvza = spu_sub(lz, A->dz);
                    vfloat hvxb = spu_sub(lx, B->dx), hvyb = spu_sub(ly, B->dy), hvzb = spu_sub(lz, B->dz);
                    vfloat hla = sqrt4(spu_madd(hvza, hvza, spu_madd(hvya, hvya, spu_mul(hvxa, hvxa))));
                    vfloat hlb = sqrt4(spu_madd(hvzb, hvzb, spu_madd(hvyb, hvyb, spu_mul(hvxb, hvxb))));
                    vfloat hinva = recip4(hla), hinvb = recip4(hlb);
                    hinva = spu_sel(VZERO, hinva, spu_cmpgt(hla, VZERO));
                    hinvb = spu_sel(VZERO, hinvb, spu_cmpgt(hlb, VZERO));
                    hvxa = spu_mul(hvxa, hinva); hvya = spu_mul(hvya, hinva); hvza = spu_mul(hvza, hinva);
                    hvxb = spu_mul(hvxb, hinvb); hvyb = spu_mul(hvyb, hinvb); hvzb = spu_mul(hvzb, hinvb);

                    {
                        vfloat ndha = spu_madd(nza, hvza, spu_madd(nya, hvya, spu_mul(nxa, hvxa)));
                        vfloat ndhb = spu_madd(nzb, hvzb, spu_madd(nyb, hvyb, spu_mul(nxb, hvxb)));
                        vfloat spea, speb;
                        ndha = spu_sel(ndha, VZERO, spu_cmpgt(VZERO, ndha));
                        ndhb = spu_sel(ndhb, VZERO, spu_cmpgt(VZERO, ndhb));
                        /* pow(ndh, 32) = square 5 times */
                        spea = ndha;
                        spea = spu_mul(spea, spea);
                        spea = spu_mul(spea, spea);
                        spea = spu_mul(spea, spea);
                        spea = spu_mul(spea, spea);
                        spea = spu_mul(spea, spea);
                        speb = ndhb;
                        speb = spu_mul(speb, speb);
                        speb = spu_mul(speb, speb);
                        speb = spu_mul(speb, speb);
                        speb = spu_mul(speb, speb);
                        speb = spu_mul(speb, speb);

                        {
                            vfloat ndla = spu_madd(nza, lz, spu_madd(nya, ly, spu_mul(nxa, lx)));
                            vfloat ndlb = spu_madd(nzb, lz, spu_madd(nyb, ly, spu_mul(nxb, lx)));
                            vfloat difa = spu_madd(ndla, spu_splats(0.5f), spu_splats(0.75f));
                            vfloat difb = spu_madd(ndlb, spu_splats(0.5f), spu_splats(0.75f));
                            cra = spu_madd(sra,  difa, spu_mul(spu_splats(1.0f), spea));
                            cga = spu_madd(sga,  difa, spu_mul(spu_splats(0.8f), spea));
                            cba = spu_madd(sba2, difa, spu_mul(spu_splats(0.4f), spea));
                            crb = spu_madd(srb,  difb, spu_mul(spu_splats(1.0f), speb));
                            cgb = spu_madd(sgb,  difb, spu_mul(spu_splats(0.8f), speb));
                            cbb = spu_madd(sbb2, difb, spu_mul(spu_splats(0.4f), speb));
                        }
                    }
                }

                /* reference 5-tap fake AO, radius D1 * ao_eps / min_dist.
                 * The tap DISTANCES are the fixed sequence
                 * (2,3,5,9,17)*ao_ed - independent of the DE results -
                 * so the "serial chain" is really 10 independent evals:
                 * two saturated 16-wide calls plus one 8-wide. */
                {
                    vfloat aok = spu_splats(ls_params.ao_eps / ls_params.min_dist);
                    vfloat ao_eda = spu_mul(D1a, aok);
                    vfloat ao_edb = spu_mul(D1b, aok);
                    vfloat aoa = spu_splats(1.0f), aob = spu_splats(1.0f);
                    vfloat wa = spu_mul(spu_splats(ls_params.ao_strength), recip4(ao_eda));
                    vfloat wb = spu_mul(spu_splats(ls_params.ao_strength), recip4(ao_edb));
                    vfloat ssidea = spu_sel(spu_splats(1.0f), spu_splats(-1.0f), A->sb);
                    vfloat ssideb = spu_sel(spu_splats(1.0f), spu_splats(-1.0f), B->sb);
                    vfloat da0 = spu_mul(spu_splats(2.0f),  ao_eda);
                    vfloat da1 = spu_mul(spu_splats(3.0f),  ao_eda);
                    vfloat da2 = spu_mul(spu_splats(5.0f),  ao_eda);
                    vfloat da3 = spu_mul(spu_splats(9.0f),  ao_eda);
                    vfloat da4 = spu_mul(spu_splats(17.0f), ao_eda);
                    vfloat db0 = spu_mul(spu_splats(2.0f),  ao_edb);
                    vfloat db1 = spu_mul(spu_splats(3.0f),  ao_edb);
                    vfloat db2 = spu_mul(spu_splats(5.0f),  ao_edb);
                    vfloat db3 = spu_mul(spu_splats(9.0f),  ao_edb);
                    vfloat db4 = spu_mul(spu_splats(17.0f), ao_edb);
                    vfloat ra0, ra1, ra2, ra3, ra4, rb0, rb1, rb2, rb3, rb4;

#define KAO_P(nc, hc, dv) spu_madd(nc, dv, hc)
                    d_pklein16(KAO_P(nxa, hxpa, da0), KAO_P(nya, hypa, da0), KAO_P(nza, hzpa, da0), KAO_P(nxa, hxpa, da1), KAO_P(nya, hypa, da1), KAO_P(nza, hzpa, da1), KAO_P(nxb, hxpb, db0), KAO_P(nyb, hypb, db0), KAO_P(nzb, hzpb, db0), KAO_P(nxb, hxpb, db1), KAO_P(nyb, hypb, db1), KAO_P(nzb, hzpb, db1), &ra0, &ra1, &rb0, &rb1);
                    d_pklein16(KAO_P(nxa, hxpa, da2), KAO_P(nya, hypa, da2), KAO_P(nza, hzpa, da2), KAO_P(nxa, hxpa, da3), KAO_P(nya, hypa, da3), KAO_P(nza, hzpa, da3), KAO_P(nxb, hxpb, db2), KAO_P(nyb, hypb, db2), KAO_P(nzb, hzpb, db2), KAO_P(nxb, hxpb, db3), KAO_P(nyb, hypb, db3), KAO_P(nzb, hzpb, db3), &ra2, &ra3, &rb2, &rb3);
                    d_pklein8(KAO_P(nxa, hxpa, da4), KAO_P(nya, hypa, da4), KAO_P(nza, hzpa, da4), KAO_P(nxb, hxpb, db4), KAO_P(nyb, hypb, db4), KAO_P(nzb, hzpb, db4), &ra4, &rb4);
#undef KAO_P

                    aoa = spu_sub(aoa, spu_mul(spu_sub(da0, spu_mul(ssidea, ra0)), wa)); wa = spu_mul(wa, spu_splats(0.5f));
                    aob = spu_sub(aob, spu_mul(spu_sub(db0, spu_mul(ssideb, rb0)), wb)); wb = spu_mul(wb, spu_splats(0.5f));
                    aoa = spu_sub(aoa, spu_mul(spu_sub(da1, spu_mul(ssidea, ra1)), wa)); wa = spu_mul(wa, spu_splats(0.5f));
                    aob = spu_sub(aob, spu_mul(spu_sub(db1, spu_mul(ssideb, rb1)), wb)); wb = spu_mul(wb, spu_splats(0.5f));
                    aoa = spu_sub(aoa, spu_mul(spu_sub(da2, spu_mul(ssidea, ra2)), wa)); wa = spu_mul(wa, spu_splats(0.5f));
                    aob = spu_sub(aob, spu_mul(spu_sub(db2, spu_mul(ssideb, rb2)), wb)); wb = spu_mul(wb, spu_splats(0.5f));
                    aoa = spu_sub(aoa, spu_mul(spu_sub(da3, spu_mul(ssidea, ra3)), wa)); wa = spu_mul(wa, spu_splats(0.5f));
                    aob = spu_sub(aob, spu_mul(spu_sub(db3, spu_mul(ssideb, rb3)), wb)); wb = spu_mul(wb, spu_splats(0.5f));
                    aoa = spu_sub(aoa, spu_mul(spu_sub(da4, spu_mul(ssidea, ra4)), wa));
                    aob = spu_sub(aob, spu_mul(spu_sub(db4, spu_mul(ssideb, rb4)), wb));

                    *vde = spu_add(*vde, spu_add(spu_and(hita, spu_splats(5u)), spu_and(hitb, spu_splats(5u))));
                    aoa = clamp01_4(aoa);
                    aob = clamp01_4(aob);
                    cra = spu_mul(cra, aoa); cga = spu_mul(cga, aoa); cba = spu_mul(cba, aoa);
                    crb = spu_mul(crb, aob); cgb = spu_mul(cgb, aob); cbb = spu_mul(cbb, aob);
                }
            }

            /* soft background mix for rays that stopped un-converged */
            {
                vfloat ulpv = spu_splats(KLEIN_ULP);
                vfloat ln2dtc = spu_splats(0.6931472f * ls_params.dist_to_color);
                vfloat aDa = abs4(A->D), aDb = abs4(B->D);
                vfloat thra = spu_mul(A->totalD, spu_splats(8192.0f * KLEIN_ULP));
                vfloat thrb = spu_mul(B->totalD, spu_splats(8192.0f * KLEIN_ULP));
                vfloat mixa, mixb;
                thra = spu_sel(ulpv, thra, spu_cmpgt(thra, ulpv));
                thrb = spu_sel(ulpv, thrb, spu_cmpgt(thrb, ulpv));
                mixa = spu_mul(spu_sub(log2_approx4(aDa), spu_splats(g_log2_mindist)), ln2dtc);
                mixb = spu_mul(spu_sub(log2_approx4(aDb), spu_splats(g_log2_mindist)), ln2dtc);
                mixa = clamp01_4(mixa);
                mixb = clamp01_4(mixb);
                mixa = (vfloat)spu_and((vuint)mixa, spu_cmpgt(aDa, thra));
                mixb = (vfloat)spu_and((vuint)mixb, spu_cmpgt(aDb, thrb));
                cra = spu_madd(spu_sub(bg_r, cra), mixa, cra);
                cga = spu_madd(spu_sub(bg_g, cga), mixa, cga);
                cba = spu_madd(spu_sub(bg_b, cba), mixa, cba);
                crb = spu_madd(spu_sub(bg_r, crb), mixb, crb);
                cgb = spu_madd(spu_sub(bg_g, cgb), mixb, cgb);
                cbb = spu_madd(spu_sub(bg_b, cbb), mixb, cbb);
            }

            /* reflect the hit lanes and restart them just behind the
             * surface with a dither-kicked step; totalD is kept so the
             * min_dist relaxation keeps growing with path length */
            {
                vfloat dna = spu_madd(A->dz, nza, spu_madd(A->dy, nya, spu_mul(A->dx, nxa)));
                vfloat dnb = spu_madd(B->dz, nzb, spu_madd(B->dy, nyb, spu_mul(B->dx, nxb)));
                vfloat m2a = spu_mul(spu_splats(-2.0f), dna);
                vfloat m2b = spu_mul(spu_splats(-2.0f), dnb);
                vfloat ndxa = spu_madd(m2a, nxa, A->dx);
                vfloat ndya = spu_madd(m2a, nya, A->dy);
                vfloat ndza = spu_madd(m2a, nza, A->dz);
                vfloat ndxb = spu_madd(m2b, nxb, B->dx);
                vfloat ndyb = spu_madd(m2b, nyb, B->dy);
                vfloat ndzb = spu_madd(m2b, nzb, B->dz);
                vfloat npxa = spu_nmsub(ndxa, tpda, hxpa);
                vfloat npya = spu_nmsub(ndya, tpda, hypa);
                vfloat npza = spu_nmsub(ndza, tpda, hzpa);
                vfloat npxb = spu_nmsub(ndxb, tpdb, hxpb);
                vfloat npyb = spu_nmsub(ndyb, tpdb, hypb);
                vfloat npzb = spu_nmsub(ndzb, tpdb, hzpb);
                vfloat nDa  = spu_mul(spu_add(spu_splats(9.0f), A->noise), D1a);
                vfloat nDb  = spu_mul(spu_add(spu_splats(9.0f), B->noise), D1b);
                A->dx = spu_sel(A->dx, ndxa, hita);
                A->dy = spu_sel(A->dy, ndya, hita);
                A->dz = spu_sel(A->dz, ndza, hita);
                A->px = spu_sel(A->px, npxa, hita);
                A->py = spu_sel(A->py, npya, hita);
                A->pz = spu_sel(A->pz, npza, hita);
                A->D  = spu_sel(A->D,  nDa,  hita);
                B->dx = spu_sel(B->dx, ndxb, hitb);
                B->dy = spu_sel(B->dy, ndyb, hitb);
                B->dz = spu_sel(B->dz, ndzb, hitb);
                B->px = spu_sel(B->px, npxb, hitb);
                B->py = spu_sel(B->py, npyb, hitb);
                B->pz = spu_sel(B->pz, npzb, hitb);
                B->D  = spu_sel(B->D,  nDb,  hitb);
            }
        }

        /* miss lanes keep the background */
        cra = spu_sel(bg_r, cra, hita);
        cga = spu_sel(bg_g, cga, hita);
        cba = spu_sel(bg_b, cba, hita);
        crb = spu_sel(bg_r, crb, hitb);
        cgb = spu_sel(bg_g, cgb, hitb);
        cbb = spu_sel(bg_b, cbb, hitb);
    }

    /* glow by (dithered) step ratio, then accumulate this bounce.
     * OMEGA compensates the relaxed march's lower step counts so the
     * haze intensity matches the reference march; steps arrive with the
     * prepass cone-step bias already added (glow only - clamp to the
     * step budget like a reference march would saturate at). */
    {
        vfloat gk = spu_splats(ls_params.glow_strength * KW_OMEGA / (float)ls_params.max_steps);
        vfloat vms = spu_splats((float)ls_params.max_steps);
        vfloat sa = spu_convtf((vint)steps_a, 0);
        vfloat sb_ = spu_convtf((vint)steps_b, 0);
        vfloat gfa, gfb;
        sa  = spu_sel(sa,  vms, spu_cmpgt(sa,  vms));
        sb_ = spu_sel(sb_, vms, spu_cmpgt(sb_, vms));
        gfa = spu_mul(spu_add(sa,  A->noise), gk);
        gfb = spu_mul(spu_add(sb_, B->noise), gk);
        vfloat iga = spu_sub(spu_splats(1.0f), gfa);
        vfloat igb = spu_sub(spu_splats(1.0f), gfb);
        cra = spu_madd(cra, iga, spu_mul(glow_r, gfa));
        cga = spu_madd(cga, iga, spu_mul(glow_g, gfa));
        cba = spu_madd(cba, iga, spu_mul(glow_b, gfa));
        crb = spu_madd(crb, igb, spu_mul(glow_r, gfb));
        cgb = spu_madd(cgb, igb, spu_mul(glow_g, gfb));
        cbb = spu_madd(cbb, igb, spu_mul(glow_b, gfb));
    }
    {
        vfloat wra = spu_mul(A->refpart, cra);
        vfloat wga = spu_mul(A->refpart, cga);
        vfloat wba = spu_mul(A->refpart, cba);
        vfloat wrb = spu_mul(B->refpart, crb);
        vfloat wgb = spu_mul(B->refpart, cgb);
        vfloat wbb = spu_mul(B->refpart, cbb);
        A->fr = spu_add(A->fr, (vfloat)spu_and((vuint)wra, A->cont));
        A->fg = spu_add(A->fg, (vfloat)spu_and((vuint)wga, A->cont));
        A->fb = spu_add(A->fb, (vfloat)spu_and((vuint)wba, A->cont));
        B->fr = spu_add(B->fr, (vfloat)spu_and((vuint)wrb, B->cont));
        B->fg = spu_add(B->fg, (vfloat)spu_and((vuint)wgb, B->cont));
        B->fb = spu_add(B->fb, (vfloat)spu_and((vuint)wbb, B->cont));
    }
    A->refpart = spu_mul(A->refpart, spu_splats(ls_params.refactor));
    B->refpart = spu_mul(B->refpart, spu_splats(ls_params.refactor));
    A->cont = hita;
    B->cont = hitb;
}

/* ---- ray-compacted wavefront -------------------------------------
 *
 * 16 lanes march as four named-register groups (a struct array would
 * spill to the stack). A lane that terminates raises an event: its
 * group is dumped to LS, the lane is pushed on the shade queue and the
 * slot refilled from the reflection queue or the next strip pixel, and
 * the group reloads. The shade queue flushes 8 real terminations at a
 * time through shade_bounce8, so shading lanes are full as well; hit
 * lanes come back as reflection rays through the refill queue.
 *
 * Cold per-ray state (colour accumulator, bounce count, pixel id) lives
 * in LS arrays so the march loop's register set stays lean. */

typedef union {
    vfloat   v[12];
    float    f[12][4];
    uint32_t u[12][4];
} kgrp_dump_t;

typedef union { vfloat v; vuint uv; float f[4]; uint32_t u[4]; } lanevec_t;

#define RQ_CAP 32u

static float    ln_noise[16], ln_refpart[16], ln_fr[16], ln_fg[16], ln_fb[16];
static uint32_t ln_pid[16], ln_b[16];
/* prepass cone-march step count: biases ONLY the glow (keeps it
 * block-continuous), never the march budget or the counters */
static uint32_t ln_st0[16];

static lanevec_t sq_px[2], sq_py[2], sq_pz[2], sq_dx[2], sq_dy[2], sq_dz[2];
static lanevec_t sq_td[2], sq_D[2], sq_st[2], sq_st0[2];
static lanevec_t sq_noise[2], sq_refpart[2], sq_fr[2], sq_fg[2], sq_fb[2];
static uint32_t  sq_pid[8], sq_b[8], sq_n;

static float    rq_px[RQ_CAP], rq_py[RQ_CAP], rq_pz[RQ_CAP];
static float    rq_dx[RQ_CAP], rq_dy[RQ_CAP], rq_dz[RQ_CAP];
static float    rq_td[RQ_CAP], rq_D[RQ_CAP];
static float    rq_noise[RQ_CAP], rq_refpart[RQ_CAP];
static float    rq_fr[RQ_CAP], rq_fg[RQ_CAP], rq_fb[RQ_CAP];
static uint32_t rq_pid[RQ_CAP], rq_b[RQ_CAP], rq_n;

static uint32_t *g_strip_ptr;
static float    *g_depth_ptr;
static uint32_t  g_strip_yabs, g_prim_x, g_prim_y, g_prim_rows;
static float     g_invW, g_invH, g_aD_cam;
static vuint     g_sb;
static vuint     g_vde;
static uint64_t  g_steps_total;
static uint32_t  g_shade_ticks;   /* decrementer spent in flush_shade */
static uint32_t  g_dma_ticks;     /* decrementer spent in DMA waits */

static const vuint LANE_IDX = { 0u, 1u, 2u, 3u };

static uint32_t pack1(float r, float g, float b)
{
    return spu_extract(pack_argb4(spu_splats(r), spu_splats(g), spu_splats(b)), 0);
}

/* shade the queued terminations two groups at a time; hit lanes with
 * bounces left go to the refill queue, finished rays write their pixel */
static void flush_shade(void)
{
    kray4_t A, B;
    lanevec_t dpx[2], dpy[2], dpz[2], ddx[2], ddy[2], ddz[2];
    lanevec_t dtd[2], dD[2], drp[2], dfr[2], dfg[2], dfb[2];
    uint32_t hb[2];
    uint32_t n = sq_n, na, nb, i;
    uint32_t dec_a;

    if (!n)
        return;
    dec_a = spu_readch(SPU_RdDec);
    na = n < 4u ? n : 4u;
    nb = n > 4u ? n - 4u : 0u;
    A.px = sq_px[0].v; A.py = sq_py[0].v; A.pz = sq_pz[0].v;
    A.dx = sq_dx[0].v; A.dy = sq_dy[0].v; A.dz = sq_dz[0].v;
    A.totalD = sq_td[0].v; A.D = sq_D[0].v;
    A.noise = sq_noise[0].v; A.refpart = sq_refpart[0].v;
    A.fr = sq_fr[0].v; A.fg = sq_fg[0].v; A.fb = sq_fb[0].v;
    A.sb = g_sb;
    A.cont = spu_cmpgt(spu_splats(na), LANE_IDX);
    B.px = sq_px[1].v; B.py = sq_py[1].v; B.pz = sq_pz[1].v;
    B.dx = sq_dx[1].v; B.dy = sq_dy[1].v; B.dz = sq_dz[1].v;
    B.totalD = sq_td[1].v; B.D = sq_D[1].v;
    B.noise = sq_noise[1].v; B.refpart = sq_refpart[1].v;
    B.fr = sq_fr[1].v; B.fg = sq_fg[1].v; B.fb = sq_fb[1].v;
    B.sb = g_sb;
    B.cont = spu_cmpgt(spu_splats(nb), LANE_IDX);
    shade_bounce8(&A, &B, spu_add(sq_st[0].uv, sq_st0[0].uv), spu_add(sq_st[1].uv, sq_st0[1].uv), &g_vde);

    hb[0] = spu_extract(spu_gather(A.cont), 0);
    hb[1] = spu_extract(spu_gather(B.cont), 0);
    dpx[0].v = A.px; dpy[0].v = A.py; dpz[0].v = A.pz;
    ddx[0].v = A.dx; ddy[0].v = A.dy; ddz[0].v = A.dz;
    dtd[0].v = A.totalD; dD[0].v = A.D; drp[0].v = A.refpart;
    dfr[0].v = A.fr; dfg[0].v = A.fg; dfb[0].v = A.fb;
    dpx[1].v = B.px; dpy[1].v = B.py; dpz[1].v = B.pz;
    ddx[1].v = B.dx; ddy[1].v = B.dy; ddz[1].v = B.dz;
    dtd[1].v = B.totalD; dD[1].v = B.D; drp[1].v = B.refpart;
    dfr[1].v = B.fr; dfg[1].v = B.fg; dfb[1].v = B.fb;
    for (i = 0; i < n; i++) {
        uint32_t g = i >> 2, s = i & 3u;
        /* primary-hit distance for the DoF post pass: every pixel's
         * first bounce terminates exactly once */
        if (sq_b[i] == 0u)
            g_depth_ptr[sq_pid[i]] = (hb[g] & (8u >> s)) ? (sq_td[g].f[s] + sq_D[g].f[s]) : 10.0f;
        if ((hb[g] & (8u >> s)) && sq_b[i] + 1u < ls_params.refiter) {
            uint32_t j = rq_n++;
            rq_px[j] = dpx[g].f[s]; rq_py[j] = dpy[g].f[s]; rq_pz[j] = dpz[g].f[s];
            rq_dx[j] = ddx[g].f[s]; rq_dy[j] = ddy[g].f[s]; rq_dz[j] = ddz[g].f[s];
            rq_td[j] = dtd[g].f[s]; rq_D[j]  = dD[g].f[s];
            rq_noise[j]   = sq_noise[g].f[s];
            rq_refpart[j] = drp[g].f[s];
            rq_fr[j] = dfr[g].f[s]; rq_fg[j] = dfg[g].f[s]; rq_fb[j] = dfb[g].f[s];
            rq_pid[j] = sq_pid[i];
            rq_b[j]   = sq_b[i] + 1u;
        } else {
            g_strip_ptr[sq_pid[i]] = pack1(dfr[g].f[s], dfg[g].f[s], dfb[g].f[s]);
        }
    }
    sq_n = 0u;
    g_shade_ticks += dec_a - spu_readch(SPU_RdDec);
}

static void push_shade(const kgrp_dump_t *d, int s, uint32_t L)
{
    uint32_t i = sq_n, g = i >> 2, e = i & 3u;
    sq_px[g].f[e] = d->f[0][s]; sq_py[g].f[e] = d->f[1][s]; sq_pz[g].f[e] = d->f[2][s];
    sq_dx[g].f[e] = d->f[3][s]; sq_dy[g].f[e] = d->f[4][s]; sq_dz[g].f[e] = d->f[5][s];
    sq_td[g].f[e] = d->f[6][s]; sq_D[g].f[e]  = d->f[7][s];
    sq_st[g].u[e] = d->u[8][s];
    sq_st0[g].u[e] = ln_st0[L];
    sq_noise[g].f[e]   = ln_noise[L];
    sq_refpart[g].f[e] = ln_refpart[L];
    sq_fr[g].f[e] = ln_fr[L]; sq_fg[g].f[e] = ln_fg[L]; sq_fb[g].f[e] = ln_fb[L];
    sq_pid[i] = ln_pid[L]; sq_b[i] = ln_b[L];
    g_steps_total += (uint64_t)d->u[8][s];
    if (++sq_n == 8u)
        flush_shade();
}

/* put the next ray (reflection first, then fresh pixel) into lane slot
 * s of a dumped group; fails only when the strip is out of work */
static int refill_lane(kgrp_dump_t *d, int s, uint32_t L)
{
    if (rq_n) {
        uint32_t i = --rq_n;
        d->f[0][s] = rq_px[i]; d->f[1][s] = rq_py[i]; d->f[2][s] = rq_pz[i];
        d->f[3][s] = rq_dx[i]; d->f[4][s] = rq_dy[i]; d->f[5][s] = rq_dz[i];
        d->f[6][s] = rq_td[i]; d->f[7][s] = rq_D[i];
        d->u[8][s] = 0u; d->u[9][s] = 0xffffffffu;
        d->f[10][s] = rq_D[i];   /* first advance unrelaxed, no prev sphere */
        d->f[11][s] = 0.0f;
        ln_noise[L] = rq_noise[i]; ln_refpart[L] = rq_refpart[i];
        ln_fr[L] = rq_fr[i]; ln_fg[L] = rq_fg[i]; ln_fb[L] = rq_fb[i];
        ln_pid[L] = rq_pid[i]; ln_b[L] = rq_b[i];
        ln_st0[L] = 0u;   /* bounces glow on their own steps only */
        return 1;
    }
    if (g_prim_y < g_prim_rows) {
        uint32_t x = g_prim_x, y = g_prim_y;
        float t0 = 0.0f;
        float nse = noise1(x, g_strip_yabs + y);
        float dither = g_aD_cam;
        uint32_t st0 = 0u;
        if (g_pre_on) {
            /* byte-packed ARGB8 distance: t = 10 * (R*255 + G) / 65025,
             * B = cone-march step count for the glow/budget offset */
            uint32_t px = ((const uint32_t *)pre_map)[(((g_strip_yabs + y) >> 2) - g_pre_row0) * ls_params.pre_w + (x >> 2)];
            t0 = (float)(((px >> 16) & 0xffu) * 255u + ((px >> 8) & 0xffu))
               * (10.0f / 65025.0f) * g_pre_safety;
            st0 = px & 0xffu;
            /* a ray starting at the map distance sits within the cone
             * margin of the surface - the camera-ball dither would punch
             * straight through it (per-pixel speckle noise). Dither only
             * inside the margin band instead. */
            if (t0 > 0.0f)
                dither = 1.5e-4f;
            else
                st0 = 0u;
        }
        float nx = ((float)x + 0.5f) * g_invW - 1.0f;
        float ny = 1.0f - ((float)(g_strip_yabs + y) + 0.5f) * g_invH;
        float sx = ls_params.cam_fwd[0] + nx * ls_params.cam_right[0] + ny * ls_params.cam_up[0];
        float sy = ls_params.cam_fwd[1] + nx * ls_params.cam_right[1] + ny * ls_params.cam_up[1];
        float sz = ls_params.cam_fwd[2] + nx * ls_params.cam_right[2] + ny * ls_params.cam_up[2];
        float l2 = sx * sx + sy * sy + sz * sz;
        float inv = 0.0f;
        if (l2 > 0.0f)
            inv = spu_extract(recip4(sqrt4(spu_splats(l2))), 0);
        d->f[0][s] = ls_params.cam_pos[0];
        d->f[1][s] = ls_params.cam_pos[1];
        d->f[2][s] = ls_params.cam_pos[2];
        d->f[3][s] = sx * inv; d->f[4][s] = sy * inv; d->f[5][s] = sz * inv;
        d->f[6][s] = t0;
        d->f[7][s] = nse * dither;
        d->u[8][s] = 0u; d->u[9][s] = 0xffffffffu;
        ln_st0[L] = st0;
        d->f[10][s] = nse * dither;   /* first advance unrelaxed, no prev sphere */
        d->f[11][s] = 0.0f;
        ln_noise[L] = nse; ln_refpart[L] = 1.0f;
        ln_fr[L] = 0.0f; ln_fg[L] = 0.0f; ln_fb[L] = 0.0f;
        ln_pid[L] = y * ls_params.width + x;
        ln_b[L] = 0u;
        if (++g_prim_x == ls_params.width) { g_prim_x = 0u; g_prim_y++; }
        return 1;
    }
    return 0;
}

static void handle_events(kgrp_dump_t *d, uint32_t bits, uint32_t base)
{
    int s;
    for (s = 0; s < 4; s++) {
        if (!(bits & (8u >> s)))
            continue;
        push_shade(d, s, base + (uint32_t)s);
        /* on failure the slot's alive word is already 0 (drain) */
        (void)refill_lane(d, s, base + (uint32_t)s);
    }
}

#define KW_DECL(n) \
    vfloat px##n, py##n, pz##n, dx##n, dy##n, dz##n, totalD##n, D##n, W##n, pD##n; \
    vuint  st##n, alive##n

#define KW_DUMP(n) \
    do { d_.v[0] = px##n; d_.v[1] = py##n; d_.v[2] = pz##n; \
         d_.v[3] = dx##n; d_.v[4] = dy##n; d_.v[5] = dz##n; \
         d_.v[6] = totalD##n; d_.v[7] = D##n; \
         d_.v[8] = (vfloat)st##n; d_.v[9] = (vfloat)alive##n; \
         d_.v[10] = W##n; d_.v[11] = pD##n; } while (0)

#define KW_LOAD(n) \
    do { px##n = d_.v[0]; py##n = d_.v[1]; pz##n = d_.v[2]; \
         dx##n = d_.v[3]; dy##n = d_.v[4]; dz##n = d_.v[5]; \
         totalD##n = d_.v[6]; D##n = d_.v[7]; \
         st##n = (vuint)d_.v[8]; alive##n = (vuint)d_.v[9]; \
         W##n = d_.v[10]; pD##n = d_.v[11]; } while (0)

#define KW_ADVANCE(n) \
    totalD##n = spu_sel(totalD##n, spu_add(totalD##n, W##n), alive##n)

/* eval consumed -> new unrelaxed D, overlap-checked relaxed advance W,
 * rollback on sphere gap, then termination - one macro so the fail
 * mask stays local */
#define KW_STEP(n, de) \
    do { vfloat sde_ = (vfloat)spu_xor((vuint)(de), g_sb); \
         vfloat nD_ = spu_mul(spu_nmsub(totalD##n, min_dist, sde_), mdm); \
         vfloat aD_ = abs4(nD_); \
         vuint  fail_ = spu_and(alive##n, spu_cmpgt(W##n, spu_add(pD##n, aD_))); \
         vfloat D1_ = spu_sel(D##n, nD_, alive##n); \
         vfloat W1_ = spu_sel(W##n, spu_mul(vomega, nD_), alive##n); \
         vfloat p1_ = spu_sel(pD##n, aD_, alive##n); \
         totalD##n = spu_sel(totalD##n, spu_sub(totalD##n, spu_sub(W##n, pD##n)), fail_); \
         D##n  = spu_sel(D1_, D##n, fail_); \
         W##n  = spu_sel(W1_, VZERO, fail_); \
         pD##n = spu_sel(p1_, VZERO, fail_); \
         st##n = spu_sub(st##n, alive##n); \
         { vfloat thr_ = spu_mul(totalD##n, v8192ulp); \
           vuint keep_; \
           thr_ = spu_sel(vulp, thr_, spu_cmpgt(thr_, vulp)); \
           keep_ = spu_or(spu_cmpgt(abs4(D##n), thr_), fail_); \
           alive##n = spu_and(alive##n, spu_and(keep_, spu_cmpgt(MAX_DIST, totalD##n))); \
           alive##n = spu_and(alive##n, spu_cmpgt(vmaxsteps, st##n)); } } while (0)

#define KW_EVENTS(n) \
    do { uint32_t tb_ = spu_extract(spu_gather(spu_andc(prev##n, alive##n)), 0); \
         if (tb_) { KW_DUMP(n); handle_events(&d_, tb_, (n) * 4u); KW_LOAD(n); } } while (0)

#define KW_REVIVE(n) \
    do { uint32_t ab_ = spu_extract(spu_gather(alive##n), 0); \
         if (ab_ != 0x0Fu) { int s_; KW_DUMP(n); \
             for (s_ = 0; s_ < 4; s_++) \
                 if (!(ab_ & (8u >> s_)) && \
                     refill_lane(&d_, s_, (n) * 4u + (uint32_t)s_)) got = 1; \
             KW_LOAD(n); } } while (0)

static void render_strip(void)
{
    const vfloat MAX_DIST = spu_splats(10.0f);
    vfloat min_dist = spu_splats(ls_params.min_dist);
    vfloat mdm = recip4(spu_add(spu_splats(1.0f), min_dist));
    vfloat vulp = spu_splats(KLEIN_ULP);
    vfloat v8192ulp = spu_splats(8192.0f * KLEIN_ULP);
    vuint  vmaxsteps = spu_splats(ls_params.max_steps);
    vuint  vone = spu_splats(1u);
    vuint  vde = spu_splats(0u);
    vfloat vomega = spu_splats(KW_OMEGA);
    KW_DECL(0); KW_DECL(1); KW_DECL(2); KW_DECL(3);

    px0 = py0 = pz0 = dx0 = dy0 = dz0 = totalD0 = D0 = W0 = pD0 = VZERO;
    px1 = py1 = pz1 = dx1 = dy1 = dz1 = totalD1 = D1 = W1 = pD1 = VZERO;
    px2 = py2 = pz2 = dx2 = dy2 = dz2 = totalD2 = D2 = W2 = pD2 = VZERO;
    px3 = py3 = pz3 = dx3 = dy3 = dz3 = totalD3 = D3 = W3 = pD3 = VZERO;
    st0 = st1 = st2 = st3 = spu_splats(0u);
    alive0 = alive1 = alive2 = alive3 = spu_splats(0u);

    {
        int got = 0;
        kgrp_dump_t d_;
        KW_REVIVE(0); KW_REVIVE(1); KW_REVIVE(2); KW_REVIVE(3);
        if (!got)
            return;
    }

    for (;;) {
        vuint prev0, prev1, prev2, prev3;

        prev0 = alive0; prev1 = alive1; prev2 = alive2; prev3 = alive3;
        KW_ADVANCE(0); KW_ADVANCE(1); KW_ADVANCE(2); KW_ADVANCE(3);
        {
            vfloat dea, deb, dec, ded;
            d_pklein16(spu_madd(dx0, totalD0, px0), spu_madd(dy0, totalD0, py0), spu_madd(dz0, totalD0, pz0), spu_madd(dx1, totalD1, px1), spu_madd(dy1, totalD1, py1), spu_madd(dz1, totalD1, pz1), spu_madd(dx2, totalD2, px2), spu_madd(dy2, totalD2, py2), spu_madd(dz2, totalD2, pz2), spu_madd(dx3, totalD3, px3), spu_madd(dy3, totalD3, py3), spu_madd(dz3, totalD3, pz3), &dea, &deb, &dec, &ded);
            vde = spu_add(vde, spu_add(spu_add(spu_and(alive0, vone), spu_and(alive1, vone)),spu_add(spu_and(alive2, vone), spu_and(alive3, vone))));
            KW_STEP(0, dea);
            KW_STEP(1, deb);
            KW_STEP(2, dec);
            KW_STEP(3, ded);
        }

        /* lanes only die here, so the drain checks live inside the
         * (rare) event branch and the steady state pays one branch */
        {
            vuint t01 = spu_or(spu_andc(prev0, alive0), spu_andc(prev1, alive1));
            vuint t23 = spu_or(spu_andc(prev2, alive2), spu_andc(prev3, alive3));
            if (__builtin_expect(spu_extract(spu_gather(spu_or(t01, t23)), 0) != 0u, 0)) {
                {
                    kgrp_dump_t d_;
                    KW_EVENTS(0); KW_EVENTS(1); KW_EVENTS(2); KW_EVENTS(3);
                }
                /* reflections queued while lanes sat dead go back in */
                if (rq_n) {
                    vuint aall = spu_and(spu_and(alive0, alive1), spu_and(alive2, alive3));
                    if (spu_extract(spu_gather(aall), 0) != 0x0Fu) {
                        int got = 0;
                        kgrp_dump_t d_;
                        KW_REVIVE(0); KW_REVIVE(1); KW_REVIVE(2); KW_REVIVE(3);
                        (void)got;
                    }
                }
                {
                    vuint aany = spu_or(spu_or(alive0, alive1), spu_or(alive2, alive3));
                    if (spu_extract(spu_gather(aany), 0) == 0u) {
                        int got = 0;
                        kgrp_dump_t d_;
                        flush_shade();
                        KW_REVIVE(0); KW_REVIVE(1); KW_REVIVE(2); KW_REVIVE(3);
                        if (!got)
                            break;
                    }
                }
            }
        }
    }

    g_vde = spu_add(g_vde, vde);
}

int main(uint64_t arg_ea, uint64_t a2, uint64_t a3, uint64_t a4)
{
    uint32_t i;
    uint32_t dec_start, dec_end;
    uint64_t frame_ea;
    (void)a2; (void)a3; (void)a4;

    mfc_get(&ls_params, arg_ea, sizeof(klein_params_t), TAG_PARAMS, 0, 0);
    dma_wait(TAG_PARAMS);

    for (i = 0; i < sizeof(ls_result); i++)
        ((uint8_t *)&ls_result)[i] = 0u;

    /* hoist fractal params */
    g_csize_x   = spu_splats(ls_params.csize[0]);
    g_csize_y   = spu_splats(ls_params.csize[1]);
    g_csize_z   = spu_splats(ls_params.csize[2]);
    g_cvec_x    = spu_splats(ls_params.cvector[0]);
    g_cvec_y    = spu_splats(ls_params.cvector[1]);
    g_cvec_z    = spu_splats(ls_params.cvector[2]);
    g_off_x     = spu_splats(ls_params.offset[0]);
    g_off_y     = spu_splats(ls_params.offset[1]);
    g_off_z     = spu_splats(ls_params.offset[2]);
    g_size      = spu_splats(ls_params.size);
    g_de_offset = spu_splats(ls_params.de_offset);
    g_dist_mult = spu_splats(ls_params.dist_mult);
    g_pz_par    = spu_splats(ls_params.pz_par);
    g_iters     = (int)ls_params.iters;

    g_log2_mindist = logf(ls_params.min_dist) * 1.4426950f;

    /* Reflectoids palette straight from params; the D-pad hue rotates
     * the sin phases (hue 0 == the reference cfg exactly) */
    g_colratio = ls_params.colratio;
    g_pkcol_r  = ls_params.pkcol[0];
    g_pkcol_g  = ls_params.pkcol[1];
    g_pkcol_b  = ls_params.pkcol[2];

    g_invW = 2.0f / (float)ls_params.width;
    g_invH = 2.0f / (float)ls_params.height;
    g_steps_total = 0u;
    g_vde = spu_splats(0u);
    g_shade_ticks = 0u;
    g_dma_ticks = 0u;
    sq_n = 0u;
    rq_n = 0u;

    /* frame constants: all primary rays share the camera origin, so the
     * interior sign and the dithered first-step scale are per-frame */
    {
        vfloat Dc = d_pklein4(spu_splats(ls_params.cam_pos[0]), spu_splats(ls_params.cam_pos[1]), spu_splats(ls_params.cam_pos[2]));
        vfloat mdm = recip4(spu_add(spu_splats(1.0f), spu_splats(ls_params.min_dist)));
        g_sb = spu_and((vuint)Dc, spu_splats(0x80000000u));
        g_aD_cam = spu_extract(spu_mul(abs4(Dc), mdm), 0);
    }

    frame_ea = ls_params.ea_frame + (uint64_t)ls_params.row_start * (uint64_t)ls_params.row_bytes;

    /* RSX cone-march map: fetch only this SPE's tile rows */
    g_pre_on = 0;
    if (ls_params.ea_prepass != 0u && ls_params.pre_w <= KPRE_MAX_W) {
        uint32_t r0 = ls_params.row_start >> 2;
        uint32_t r1 = (ls_params.row_start + ls_params.row_count + 3u) >> 2;
        if (r1 > ls_params.pre_h) r1 = ls_params.pre_h;
        if (r1 - r0 <= KPRE_TILE_H) {
            uint32_t total = (r1 - r0) * ls_params.pre_w * 4u;
            uint32_t base  = r0 * ls_params.pre_w * 4u;
            uint32_t off = 0;
            while (off < total) {
                uint32_t chunk = (total - off > 16384u) ? 16384u : (total - off);
                mfc_get((uint8_t *)pre_map + off, ls_params.ea_prepass + base + off, chunk, TAG_PARAMS, 0, 0);
                off += chunk;
            }
            dma_wait(TAG_PARAMS);
            g_pre_row0 = r0;
            g_pre_safety = ls_params.pre_safety;
            g_pre_on = 1;
        }
    }

    spu_writech(SPU_WrDec, 0xFFFFFFFFu);
    dec_start = spu_readch(SPU_RdDec);

    {
        uint32_t strip0 = 0u, rows_left = ls_params.row_count;
        uint32_t put_pending[2] = { 0u, 0u };
        uint32_t sel = 0u;

        while (rows_left) {
            uint32_t srows = rows_left < KSTRIP_ROWS ? rows_left : KSTRIP_ROWS;

            if (put_pending[sel]) {
                uint32_t da = spu_readch(SPU_RdDec);
                mfc_write_tag_mask(1u << (TAG_ROW + sel));
                (void)mfc_read_tag_status_all();
                g_dma_ticks += da - spu_readch(SPU_RdDec);
            }
            g_strip_ptr  = strip_buf[sel];
            g_depth_ptr  = depth_strip[sel];
            g_strip_yabs = ls_params.row_start + strip0;
            g_prim_x = 0u;
            g_prim_y = 0u;
            g_prim_rows = srows;
            render_strip();

            /* 8-row strips exceed the 16 KB DMA element limit - chunk */
            {
                uint32_t bytes = srows * ls_params.row_bytes, off = 0;
                uint64_t cea = frame_ea + (uint64_t)strip0 * (uint64_t)ls_params.row_bytes;
                uint64_t dea = ls_params.ea_depth + (uint64_t)(ls_params.row_start + strip0) * (uint64_t)ls_params.row_bytes;
                while (off < bytes) {
                    uint32_t chunk = (bytes - off > 16384u) ? 16384u : (bytes - off);
                    mfc_put((uint8_t *)strip_buf[sel] + off, cea + off, chunk, TAG_ROW + sel, 0, 0);
                    if (ls_params.ea_depth != 0u)
                        mfc_put((uint8_t *)depth_strip[sel] + off, dea + off, chunk, TAG_ROW + sel, 0, 0);
                    off += chunk;
                }
            }
            put_pending[sel] = 1u;
            sel ^= 1u;
            strip0 += srows;
            rows_left -= srows;
        }

        if (put_pending[0] || put_pending[1]) {
            uint32_t da = spu_readch(SPU_RdDec);
            mfc_write_tag_mask((1u << TAG_ROW) | (1u << TAG_ROW2));
            (void)mfc_read_tag_status_all();
            g_dma_ticks += da - spu_readch(SPU_RdDec);
        }
    }

    dec_end = spu_readch(SPU_RdDec);

    ls_result.dec_ticks  = dec_start - dec_end;
    ls_result.rays_done  = ls_params.row_count * ls_params.width;
    ls_result.shade_ticks = g_shade_ticks;
    ls_result.dma_ticks   = g_dma_ticks;
    ls_result.steps_done = g_steps_total;
    ls_result.de_evals   = (uint64_t)spu_extract(g_vde, 0) + (uint64_t)spu_extract(g_vde, 1) + (uint64_t)spu_extract(g_vde, 2) + (uint64_t)spu_extract(g_vde, 3) + 1u;

    {
        uint64_t res_ea = ls_params.ea_results + (uint64_t)ls_params.spe_index * sizeof(klein_result_t);
        mfc_put(&ls_result, res_ea, sizeof(klein_result_t), TAG_PARAMS, 0, 0);
        dma_wait(TAG_PARAMS);
    }
    return 0;
}
