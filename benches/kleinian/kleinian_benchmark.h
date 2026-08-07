// parts of this benchmark are derrived of others' work, see LICENSE under this directory
// https://github.com/mschilder123/boxplorer2

/*
 * DE (per fractal iteration, knighty's PKlein):
 *   p = 2*clamp(p, -CSize, CSize) - p     // box fold
 *   r2 = dot(p,p); k = max(Size/r2, 1)
 *   p *= k                                 // sphere inversion
 *   p += CVector                           // julia seed
 */
#ifndef KLEINIAN_BENCHMARK_H
#define KLEINIAN_BENCHMARK_H

#include <stdint.h>

#define KLEIN_MAX_W        960u
#define KLEIN_MAX_H        540u
#define KLEIN_NUM_SPES       6u
#define KLEIN_PIXEL_BYTES    4u
#define KLEIN_MAX_ROW_BYTES  (KLEIN_MAX_W * KLEIN_PIXEL_BYTES)

#define KLEIN_QUALITY_COUNT  3u

typedef struct {
    uint32_t spe_index;
    uint32_t total_spes;
    uint32_t row_start;     // first scanline this SPE owns
    uint32_t row_count;
    uint32_t width;         // render width (<= KLEIN_MAX_W)
    uint32_t height;        // full render height
    uint32_t row_bytes;     // width * 4
    uint32_t max_steps;     // raymarch step cap
    uint32_t iters;         // fractal DE iterations
    uint32_t color_iters;   // coloring iterations
    uint32_t pad0[2];
    uint64_t ea_frame;      // XDR ARGB output base
    uint64_t ea_results;    // per-SPE results array
    uint64_t ea_depth;      // primary-hit distance buffer (float/px), 0 = off
    uint64_t ea_prepass;    // RSX cone-march conservative map, 0 = off
    uint32_t pre_w, pre_h;  // prepass dims (RT-pitch-aligned width)
    float    pre_safety;    // scale applied to prepass distances
    uint32_t pad1;

    float    cam_pos[4];    // xyz origin, w unused */
    float    cam_fwd[4];    // forward (view dir) */
    float    cam_right[4];  // right, pre-scaled by tan(fovx/2) */
    float    cam_up[4];     // up, pre-scaled by tan(fovy/2) */

    // fractal params (knighty PKlein, from pklein-0.cfg)
    float    csize[4];      // box-fold cell half-extent (xyz)
    float    cvector[4];    // julia seed (xyz)
    float    offset[4];     // basic-shape translation (xyz)
    float    size;          // inversion sphere radius^2
    float    de_offset;     // small value added to the DE
    float    dist_mult;     // DIST_MULTIPLIER
    float    pz_par;        // par[9].y - Z-tube radius
    float    min_dist;      // raymarch stop distance
    float    glow_strength;
    float    hue;           // color rotation 0..1
    float    ao_eps;        // AO base radius factor (cfg ao_eps)
    float    ao_strength;
    float    dist_to_color; // soft background mix on near-miss hits
    float    colratio;      // grey<->sin-palette mix (par7.x)
    float    pkcol[3];      // sin palette frequencies (par6.y, par6.x, par7.y)
    float    refactor;      // per-bounce contribution falloff (par8.z)
    uint32_t refiter;       // reflection bounces (par9.z)
} __attribute__((aligned(128))) klein_params_t;

typedef struct {
    uint32_t dec_ticks;     // SPU decrementer delta
    uint32_t rays_done;     // pixels marched
    uint64_t steps_done;    // total raymarch steps (for Mstep/sec)
    uint64_t de_evals;      // total DE evaluations (march + shading)
    uint32_t shade_ticks;   // decrementer ticks inside flush_shade
    uint32_t dma_ticks;     // ticks in strip-put waits + prepass get
    uint32_t pad[24];
} __attribute__((aligned(128))) klein_result_t;

typedef struct {
    float    fps;
    float    ms_per_frame;
    float    msteps_per_sec;   // million raymarch steps / sec
    float    mde_per_sec;      // million DE evaluations / sec
    uint32_t frames_rendered;
    uint32_t render_w;
    uint32_t render_h;
    uint32_t quality;          // 0..KLEIN_QUALITY_COUNT-1
    uint32_t max_steps;
    uint32_t iters;
    double   cam_x, cam_y, cam_z;
    float    hue;
    uint32_t prepass;          // RSX cone-march prepass active
    uint32_t dof;              // RSX depth-of-field active
    float    focus;            // DoF focus distance (centre EMA)
    float    shade_pct;        // SPE time inside shading (worst SPE)
    float    dma_pct;          // SPE time waiting on DMA (worst SPE)
    uint32_t static_view;
    int      last_err_step;
    int      last_err_code;
    int      disabled;
} klein_summary_t;

#ifndef __SPU__
int  kleinian_init(uint64_t tb_freq);
void kleinian_set_autopilot(int on);   // deterministic keyframe flight for benchmarking
void kleinian_set_quality(uint32_t q);
void kleinian_set_prepass(int on);     // RSX cone march accel

int  klein_rsx_shaders_ok(void);
int  klein_rsx_init_shaders(void);
void klein_rsx_prepass_kick(const klein_params_t *p, uint32_t pre_io, uint32_t pre_w, uint32_t pre_h, uint32_t iters, float cone_k, float margin);
int  klein_rsx_prepass_ready(void);
void kleinian_prepass_kick_next(void);
void klein_rsx_post(uint32_t color_io, uint32_t depth_io, uint32_t src_w, uint32_t src_h, float focus, float strength, int dof_on);
void kleinian_start(void);
void kleinian_stop(void);
void kleinian_tick(uint64_t tb_freq);
void kleinian_render(double elapsed);
void kleinian_input(uint16_t btns1, uint16_t btns2);
void kleinian_cleanup(void);
const klein_summary_t *kleinian_get_summary(void);
#endif

#endif /* KLEINIAN_BENCHMARK_H */
