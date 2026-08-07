#include <spu_intrinsics.h>
#include <stdint.h>

#include "nbody_benchmark.h"

typedef vector float vfloat;

extern float nbody_xj[NBODY_N];
extern float nbody_yj[NBODY_N];
extern float nbody_zj[NBODY_N];
extern float nbody_mj[NBODY_N];

extern float nbody_ax[NBODY_BODIES_PER_SPE];
extern float nbody_ay[NBODY_BODIES_PER_SPE];
extern float nbody_az[NBODY_BODIES_PER_SPE];

#define SOFTENING_SQ  (0.01f * 0.01f)

// the 4 chains are written stage clustered: 
// 
// deltas+r2 for all four, then the four rsqrt estimates together 
// frsqest+fi, an SP op cannot issue the cycle after an fi, so grouping the fi's takes that
// hazard once per four chains instead of once per chain), then all the multiplies and accumulations
//
#define NBODY_STAGE1(J, N)                                           \
        vfloat dx##N = spu_sub(vxj[(J)], vxi);                       \
        vfloat dy##N = spu_sub(vyj[(J)], vyi);                       \
        vfloat dz##N = spu_sub(vzj[(J)], vzi);                       \
        vfloat r2##N = spu_madd(dx##N, dx##N, vsoft);                \
        r2##N = spu_madd(dy##N, dy##N, r2##N);                       \
        r2##N = spu_madd(dz##N, dz##N, r2##N)

#define NBODY_STAGE3(J, N, AX, AY, AZ)                               \
        do {                                                         \
            vfloat riq = spu_mul(ri##N, ri##N);                      \
            vfloat mr3 = spu_mul(spu_mul(vmj[(J)], riq), ri##N);     \
            AX = spu_madd(mr3, dx##N, AX);                           \
            AY = spu_madd(mr3, dy##N, AY);                           \
            AZ = spu_madd(mr3, dz##N, AZ);                           \
        } while (0)

void nbody_compute_one_iter(uint32_t i_start)
{
    uint32_t i, jv;
    const vfloat *vxj = (const vfloat *)nbody_xj;
    const vfloat *vyj = (const vfloat *)nbody_yj;
    const vfloat *vzj = (const vfloat *)nbody_zj;
    const vfloat *vmj = (const vfloat *)nbody_mj;
    const uint32_t nj_vec = NBODY_N / 4u;
    const vfloat vsoft  = spu_splats(SOFTENING_SQ);

    for (i = 0; i < NBODY_BODIES_PER_SPE; i++) {
        vfloat vxi = spu_splats(nbody_xj[i_start + i]);
        vfloat vyi = spu_splats(nbody_yj[i_start + i]);
        vfloat vzi = spu_splats(nbody_zj[i_start + i]);

        // 4 independent chains: the ~59-cycle sub->madd->rsqrte->fi->mul->madd dependency path is latency bound with fewer the stock 2x gcc unroll measured 8.7 cyc/pair vs the ~3.3 even pipe floor 
        vfloat ax0 = spu_splats(0.0f), ay0 = ax0, az0 = ax0;
        vfloat ax1 = ax0, ay1 = ax0, az1 = ax0;
        vfloat ax2 = ax0, ay2 = ax0, az2 = ax0;
        vfloat ax3 = ax0, ay3 = ax0, az3 = ax0;

        for (jv = 0; jv < nj_vec; jv += 4) {
            NBODY_STAGE1(jv + 0, 0);
            NBODY_STAGE1(jv + 1, 1);
            NBODY_STAGE1(jv + 2, 2);
            NBODY_STAGE1(jv + 3, 3);
            vfloat ri0 = spu_rsqrte(r20);
            vfloat ri1 = spu_rsqrte(r21);
            vfloat ri2 = spu_rsqrte(r22);
            vfloat ri3 = spu_rsqrte(r23);
            NBODY_STAGE3(jv + 0, 0, ax0, ay0, az0);
            NBODY_STAGE3(jv + 1, 1, ax1, ay1, az1);
            NBODY_STAGE3(jv + 2, 2, ax2, ay2, az2);
            NBODY_STAGE3(jv + 3, 3, ax3, ay3, az3);
        }

        vfloat vax = spu_add(spu_add(ax0, ax1), spu_add(ax2, ax3));
        vfloat vay = spu_add(spu_add(ay0, ay1), spu_add(ay2, ay3));
        vfloat vaz = spu_add(spu_add(az0, az1), spu_add(az2, az3));

        vax = spu_add(vax, (vfloat)spu_rlqwbyte((vector unsigned int)vax, 8));
        vax = spu_add(vax, (vfloat)spu_rlqwbyte((vector unsigned int)vax, 4));
        vay = spu_add(vay, (vfloat)spu_rlqwbyte((vector unsigned int)vay, 8));
        vay = spu_add(vay, (vfloat)spu_rlqwbyte((vector unsigned int)vay, 4));
        vaz = spu_add(vaz, (vfloat)spu_rlqwbyte((vector unsigned int)vaz, 8));
        vaz = spu_add(vaz, (vfloat)spu_rlqwbyte((vector unsigned int)vaz, 4));

        nbody_ax[i] = spu_extract(vax, 0);
        nbody_ay[i] = spu_extract(vay, 0);
        nbody_az[i] = spu_extract(vaz, 0);
    }
}