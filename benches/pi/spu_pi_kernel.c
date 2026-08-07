#include <stdint.h>

#ifdef __SPU__
#include <spu_intrinsics.h>
#endif

static inline double dfloor_pos(double x)
{
    return (double)(int32_t)x;
}

static inline double dfloor_any(double x)
{
    double f = (double)(int32_t)x;
    return (f > x) ? (f - 1.0) : f;
}

#ifdef __SPU__

// the isa has no dp divide, compare or int conversion instructions

// the portable expressions below each become a libgcc soft float call (~50-200 cycles)
// the native sequences are exact for this kernel's ranges: m < 2^20, products < 2^40, quotients < 2^20

typedef vector double     vdouble;
typedef vector float      vfloat_;
typedef vector signed int vint_;

static inline double d_from_u24(uint32_t u)
{
    vint_   vi = spu_promote((int32_t)u, 0);
    vfloat_ vf = spu_convtf(vi, 0);
    return spu_extract(spu_extend(vf), 0);
}

static inline double drecip_pos(double dm)
{
    vdouble vd = spu_promote(dm, 0);
    vfloat_ fd = spu_roundtf(vd);
    vfloat_ y0 = spu_re(fd);
    vdouble y, e;
    vdouble one = spu_promote(1.0, 0);

    y0 = spu_mul(y0, spu_sub(spu_splats(2.0f), spu_mul(fd, y0)));
    y  = spu_extend(y0);
    e  = spu_nmsub(vd, y, one);
    y  = spu_madd(y, e, y);
    e  = spu_nmsub(vd, y, one);
    y  = spu_madd(y, e, y);
    return spu_extract(y, 0);
}

static inline vdouble dfold_neg(vdouble a, vdouble vdm)
{
    const vector unsigned char dup_w0 = { 0, 1, 2, 3, 0, 1, 2, 3, 8, 9, 10, 11, 8, 9, 10, 11 };
    vint_ sign = spu_rlmaska((vint_)a, -31);
    vint_ mask = spu_shuffle(sign, sign, dup_w0);
    return spu_sel(a, spu_add(a, vdm), (vector unsigned long long)mask);
}

// exact rb mod dm: round the quotient estimate to an integer with the2^52 trick, subtract exactly with dfnms, fold once if negative
// the estimate is within 2^-31 of the true quotient, so the rounded t is floor(q) or floor(q)+1 and one fold restores [0, dm)

static inline double dmod_pos(double rb, double dm, double inv_dm)
{
    const vdouble two52 = { 4503599627370496.0, 4503599627370496.0 };
    vdouble vrb = spu_promote(rb, 0);
    vdouble vdm = spu_promote(dm, 0);
    vdouble q   = spu_mul(vrb, spu_promote(inv_dm, 0));
    vdouble t   = spu_sub(spu_add(q, two52), two52);
    vdouble r   = spu_nmsub(t, vdm, vrb);
    return spu_extract(dfold_neg(r, vdm), 0);
}

/* frac(s) for s in [0, 2): subtract 1, add it back if that went negative */
static inline double dmod1_pos(double s)
{
    vdouble vs  = spu_promote(s, 0);
    vdouble one = spu_promote(1.0, 0);
    vdouble t   = spu_sub(vs, one);
    return spu_extract(dfold_neg(t, one), 0);
}

#else /* !__SPU__ */

static inline double d_from_u24(uint32_t u)  { return (double)u; }
static inline double drecip_pos(double dm)   { return 1.0 / dm; }

static inline double dmod_pos(double rb, double dm, double inv_dm)
{
    return rb - dm * dfloor_pos(rb * inv_dm);
}

static inline double dmod1_pos(double s)
{
    return s - dfloor_pos(s);
}

#endif /* __SPU__ */

static double mod_pow16(uint32_t p, uint32_t m, double dm, double inv_dm)
{
    double r, b;

    if (m <= 1u) return 0.0;

    r = 1.0;
    b = 16.0;

    if (m <= 16u) {
        b = dmod_pos(b, dm, inv_dm);
    }

    while (p) {
        if (p & 1u) {
            r = dmod_pos(r * b, dm, inv_dm);
        }
        b = dmod_pos(b * b, dm, inv_dm);
        p >>= 1;
    }
    return r;
}

static double series_j(uint32_t n, uint32_t j)
{
    double   s = 0.0;
    uint32_t k;

    for (k = 0u; k <= n; k++) {
        uint32_t denom  = 8u * k + j;
        double   dd     = d_from_u24(denom);
        double   inv_dd = drecip_pos(dd);
        double   r      = mod_pow16(n - k, denom, dd, inv_dd);
        s += r * inv_dd;
        s  = dmod1_pos(s);
    }

    {
        double pw = 1.0 / 16.0;
        for (k = n + 1u; k < n + 26u; k++) {
            uint32_t denom = 8u * k + j;
            s += pw * drecip_pos(d_from_u24(denom));
            pw *= (1.0 / 16.0);
        }
    }
    return dmod1_pos(s);
}

uint8_t pi_hex_digit(uint32_t n)
{
    double s1 = series_j(n, 1u);
    double s4 = series_j(n, 4u);
    double s5 = series_j(n, 5u);
    double s6 = series_j(n, 6u);
    double x  = 4.0 * s1 - 2.0 * s4 - s5 - s6;
    x = x - dfloor_any(x);
    if (x < 0.0) x += 1.0;
    return (uint8_t)(16.0 * x);
}
