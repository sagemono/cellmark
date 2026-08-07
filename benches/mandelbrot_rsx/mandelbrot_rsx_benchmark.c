#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <cell/gcm.h>
#include <cell/pad/pad_codes.h>
#include <sys/time_util.h>

#include "bench.h"
#include "stress_common.h"
#include "gcm.h"
#include "cellmark.h"
#include "mandelbrot_rsx_benchmark.h"

extern const char _binary_mandelbrot_vp_vpo_start[];
extern const char _binary_mandelbrot_fp_fpo_start[];
extern const char _binary_mandelbrot_fixed_fp_fpo_start[];

typedef struct __attribute__((aligned(16))) {
    float x, y;
} mandel_vert_t;

static const mandel_vert_t FULLSCREEN_TRI[3] = {
    { -1.0f, -1.0f },
    {  3.0f, -1.0f },
    { -1.0f,  3.0f },
};

static uint64_t g_tb_freq     = 0;
static int      g_initialized = 0;

static CGprogram g_vp_prog   = NULL;
static void     *g_vp_ucode  = NULL;

static CGprogram g_fp_prog[2]   = { NULL, NULL };
static void     *g_fp_ucode[2]  = { NULL, NULL };
static uint32_t  g_fp_offset[2] = { 0, 0 };
static uint32_t  g_fp_variant   = 0;

static mandel_vert_t *g_vbuf       = NULL;
static uint32_t       g_vbuf_offset = 0;

static CGparameter g_p_center[2];
static CGparameter g_p_halfSize[2];
static CGparameter g_p_palPhases[2];
static CGparameter g_p_palAmps[2];
static uint32_t    g_vp_pos_index;

static double   g_center_re = -0.75;
static double   g_center_im =  0.0;
static double   g_half_w    =  1.75;
static double   g_half_h    =  0.984375;
static uint32_t g_max_iter  =  256;
static uint32_t g_palette_id = 0;
static float    g_hue_offset = 0.0f;

static int      g_autopilot = 0;
static uint32_t g_ap_frame  = 0;

static double   g_cached_re = 0.0, g_cached_im = 0.0;
static double   g_cached_hw = 0.0, g_cached_hh = 0.0;
static uint32_t g_cached_iter = 0, g_cached_palette = 0;
static uint32_t g_cached_variant = 0;
static float    g_cached_hue = 0.0f;
static int      g_cache_valid = 0;
static int      g_stale_buffers = 2;

static mandel_rsx_summary_t g_summary;

typedef struct { float pr, pg, pb, ar, ag, ab; } palette_def_t;
static const palette_def_t PALETTES[5] = {
    { 0.0f, 1.0f/3.0f, 2.0f/3.0f,   1.0f, 1.0f, 1.0f  },     
    { 0.0f, 0.08f, 0.16f,           1.0f, 0.65f, 0.20f },   
    { 0.55f, 0.62f, 0.70f,          0.30f, 0.70f, 1.0f },   
    { 0.0f, 0.0f, 0.0f,             1.0f, 1.0f, 1.0f  },
    { 0.0f, 0.5f, 0.0f,             1.0f, 0.0f, 1.0f  },
};

static const char *palette_name(uint32_t id)
{
    switch (id) {
        case 0: return "rainbow";
        case 1: return "fire";
        case 2: return "ocean";
        case 3: return "grayscale";
        case 4: return "electric";
        default: return "?";
    }
}

static void reset_view(void)
{
    extern uint32_t screen_width, screen_height;
    g_center_re = -0.75;
    g_center_im =  0.0;
    g_half_w    =  1.75;
    g_half_h    =  1.75 * ((double)screen_height / (double)screen_width);
    g_max_iter  =  256;
    g_cache_valid = 0;
}

int mandelbrot_rsx_init(uint64_t tb_freq)
{
    g_tb_freq = tb_freq;
    memset(&g_summary, 0, sizeof(g_summary));
    g_initialized = 1;
    printf("[mandel_rsx] init OK (shader load on first activation)\n");
    return 0;
}

static int load_fp(int v, CGprogram prog)
{
    void    *fp_ucode_main = NULL;
    uint32_t fp_size       = 0;

    cellGcmCgInitProgram(prog);
    cellGcmCgGetUCode(prog, &fp_ucode_main, &fp_size);
    g_fp_ucode[v] = gcm_local_heap_alloc(fp_size, 64);
    if (!g_fp_ucode[v]) {
        printf("[mandel_rsx] FP[%d] ucode local alloc failed (%u bytes)\n", v, (unsigned)fp_size);
        return -1;
    }
    memcpy(g_fp_ucode[v], fp_ucode_main, fp_size);
    cellGcmAddressToOffset(g_fp_ucode[v], &g_fp_offset[v]);

    g_p_center[v]    = cellGcmCgGetNamedParameter(prog, "center");
    g_p_halfSize[v]  = cellGcmCgGetNamedParameter(prog, "halfSize");
    g_p_palPhases[v] = cellGcmCgGetNamedParameter(prog, "palPhases");
    g_p_palAmps[v]   = cellGcmCgGetNamedParameter(prog, "palAmps");
    if (!g_p_center[v] || !g_p_halfSize[v] || !g_p_palPhases[v] || !g_p_palAmps[v]) {
        printf("[mandel_rsx] FP[%d] params missing: center=%p halfSize=%p palPhases=%p palAmps=%p\n", v, g_p_center[v], g_p_halfSize[v], g_p_palPhases[v], g_p_palAmps[v]);
        return -1;
    }

    {
        uint32_t mask = cellGcmCgGetAttribOutputMask(prog);
        mask &= ~(CELL_GCM_ATTRIB_OUTPUT_MASK_BACKDIFFUSE | CELL_GCM_ATTRIB_OUTPUT_MASK_BACKSPECULAR | CELL_GCM_ATTRIB_OUTPUT_MASK_FOG | CELL_GCM_ATTRIB_OUTPUT_MASK_POINTSIZE);
        cellGcmCgSetAttribOutputMask(prog, mask);
    }

    g_fp_prog[v] = prog;
    printf("[mandel_rsx] FP[%d] ucode %u bytes @ local off 0x%08x\n", v, (unsigned)fp_size, (unsigned)g_fp_offset[v]);
    return 0;
}

static int load_shaders(void)
{
    g_vp_prog = (CGprogram)(void *)_binary_mandelbrot_vp_vpo_start;
    cellGcmCgInitProgram(g_vp_prog);
    {
        uint32_t vp_size = 0;
        cellGcmCgGetUCode(g_vp_prog, &g_vp_ucode, &vp_size);
    }

    if (load_fp(0, (CGprogram)(void *)_binary_mandelbrot_fp_fpo_start) != 0)
        return -1;
    if (load_fp(1, (CGprogram)(void *)_binary_mandelbrot_fixed_fp_fpo_start) != 0)
        return -1;

    g_vbuf = (mandel_vert_t *)gcm_local_heap_alloc(sizeof(FULLSCREEN_TRI), 128);
    if (!g_vbuf) {
        printf("[mandel_rsx] vertex buffer local alloc failed\n");
        return -1;
    }
    memcpy(g_vbuf, FULLSCREEN_TRI, sizeof(FULLSCREEN_TRI));
    cellGcmAddressToOffset(g_vbuf, &g_vbuf_offset);

    {
        CGparameter pPos = cellGcmCgGetNamedParameter(g_vp_prog, "position");
        g_vp_pos_index   = cellGcmCgGetParameterResource(g_vp_prog, pPos) - CG_ATTR0;
    }

    printf("[mandel_rsx] shaders loaded (VB @ 0x%08x)\n", (unsigned)g_vbuf_offset);
    return 0;
}

void mandelbrot_rsx_start(void)
{
    extern uint32_t screen_width, screen_height;
    if (!g_initialized) return;
    if (!g_vp_prog) {
        if (load_shaders() != 0) {
            g_summary.disabled = 1;
            return;
        }
        g_half_h = g_half_w * ((double)screen_height / (double)screen_width);
    }
    reset_view();
    g_autopilot = 0;
    g_summary.disabled = 0;
}

void mandelbrot_rsx_stop(void)
{
}

void mandelbrot_rsx_cleanup(void)
{
}

static double analog_axis(uint8_t raw)
{
    int v = (int)raw - 128;
    if (v > -24 && v < 24) return 0.0;
    if (v < 0) v += 24; else v -= 24;
    return (double)v / 103.0;
}

#define AP_TARGET_RE  -0.743643887037151
#define AP_TARGET_IM   0.131825904205330
#define AP_ZOOM_RATE   0.985
#define AP_MIN_HALFW   3.0e-5

static void autopilot_step(void)
{
    extern uint32_t screen_width, screen_height;
    double aspect = (double)screen_height / (double)screen_width;

    if (g_ap_frame == 0 || g_half_w <= AP_MIN_HALFW) {
        g_center_re = -0.75;
        g_center_im =  0.0;
        g_half_w    =  1.75;
        g_ap_frame  =  0;
    }
    g_center_re += (AP_TARGET_RE - g_center_re) * 0.08;
    g_center_im += (AP_TARGET_IM - g_center_im) * 0.08;
    g_half_w    *= AP_ZOOM_RATE;
    g_half_h     = g_half_w * aspect;
    g_ap_frame++;
}

void mandelbrot_rsx_set_autopilot(int on)
{
    g_autopilot = on;
    g_ap_frame  = 0;
    g_cache_valid = 0;
}

void mandelbrot_rsx_set_shader(uint32_t v)
{
    g_fp_variant = v & 1u;
    g_cache_valid = 0;
}

static void apply_held_pad(void)
{
    double aspect   = g_half_h / g_half_w;
    double pan_step = 0.02 * g_half_w;
    double lx, ly;

    if (g_autopilot) { autopilot_step(); return; }

    lx = analog_axis(pad_lx);
    ly = analog_axis(pad_ly);
    g_center_re += pan_step * lx;
    g_center_im -= pan_step * ly * aspect; // stick up, view up

    if (pad_held2 & CELL_PAD_CTRL_CROSS)  { g_half_w *= 0.95; g_half_h *= 0.95; }
    if (pad_held2 & CELL_PAD_CTRL_CIRCLE) { g_half_w /= 0.95; g_half_h /= 0.95; }

    double ry = analog_axis(pad_ry);
    if (ry != 0.0) {
        double factor = 1.0 + ry * 0.06;
        g_half_w *= factor;
        g_half_h *= factor;
    }

    if (pad_held1 & CELL_PAD_CTRL_UP)   g_hue_offset += 0.008f;
    if (pad_held1 & CELL_PAD_CTRL_DOWN) g_hue_offset -= 0.008f;
    if (g_hue_offset >= 1.0f) g_hue_offset -= 1.0f;
    if (g_hue_offset <  0.0f) g_hue_offset += 1.0f;

    if (g_half_w > 4.0) { g_half_w = 4.0; g_half_h = 4.0 * aspect; }
}

static int view_changed(void)
{
    if (!g_cache_valid) return 1;
    return g_center_re  != g_cached_re ||
           g_center_im  != g_cached_im ||
           g_half_w     != g_cached_hw ||
           g_half_h     != g_cached_hh ||
           g_max_iter   != g_cached_iter ||
           g_palette_id != g_cached_palette ||
           g_fp_variant != g_cached_variant ||
           g_hue_offset != g_cached_hue;
}

static void commit_cache(void)
{
    g_cached_re = g_center_re;
    g_cached_im = g_center_im;
    g_cached_hw = g_half_w;
    g_cached_hh = g_half_h;
    g_cached_iter = g_max_iter;
    g_cached_palette = g_palette_id;
    g_cached_variant = g_fp_variant;
    g_cached_hue = g_hue_offset;
    g_cache_valid = 1;
}

void mandelbrot_rsx_tick(uint64_t tb_freq)
{
    static uint64_t prev_tb = 0;
    uint64_t now_tb;
    (void)tb_freq;

    if (g_summary.disabled || !g_initialized) return;

    apply_held_pad();

    if (view_changed()) {
        g_stale_buffers = 2;
    } else if (g_stale_buffers > 0) {
        g_stale_buffers--;
    }
    g_summary.static_view = (g_stale_buffers == 0);

    SYS_TIMEBASE_GET(now_tb);
    if (prev_tb != 0) {
        double secs = (double)(now_tb - prev_tb) / (double)g_tb_freq;
        float ms  = (float)(secs * 1.0e3);
        float fps = (float)(1.0 / secs);
        if (g_summary.frames_rendered == 0u) {
            g_summary.ms_per_frame = ms;
            g_summary.fps          = fps;
        } else {
            g_summary.ms_per_frame = 0.7f * g_summary.ms_per_frame + 0.3f * ms;
            g_summary.fps          = 0.7f * g_summary.fps          + 0.3f * fps;
        }
    }
    prev_tb = now_tb;

    g_summary.frames_rendered++;
    g_summary.max_iter   = g_max_iter;
    g_summary.center_re  = g_center_re;
    g_summary.center_im  = g_center_im;
    g_summary.zoom       = 2.0 * g_half_w;
    g_summary.palette_id = g_palette_id;
    g_summary.hue_offset = g_hue_offset;
    g_summary.shader_variant = g_fp_variant;
    g_summary.autopilot  = (uint32_t)g_autopilot;

    if (!g_summary.static_view) commit_cache();
}

void mandelbrot_rsx_input(uint16_t btns1, uint16_t btns2)
{
    if (btns1 & CELL_PAD_CTRL_LEFT)
        g_palette_id = (g_palette_id + 5 - 1) % 5;
    if (btns1 & CELL_PAD_CTRL_RIGHT)
        g_palette_id = (g_palette_id + 1) % 5;

    if (btns2 & CELL_PAD_CTRL_SQUARE) {
        if      (g_max_iter <=  64u) g_max_iter =  128u;
        else if (g_max_iter <= 128u) g_max_iter =  256u;
        else                         g_max_iter =   64u;
    }
    if (btns2 & CELL_PAD_CTRL_L1) reset_view();
    if (btns1 & (CELL_PAD_CTRL_SELECT | CELL_PAD_CTRL_R3))
        mandelbrot_rsx_set_autopilot(!g_autopilot);
}

const mandel_rsx_summary_t *mandelbrot_rsx_get_summary(void) { return &g_summary; }

CGprogram          mandel_rsx_vp(void)       { return g_vp_prog; }
CGprogram          mandel_rsx_fp(void)       { return g_fp_prog[g_fp_variant]; }
void               *mandel_rsx_vp_ucode(void) { return g_vp_ucode; }
uint32_t           mandel_rsx_fp_offset(void){ return g_fp_offset[g_fp_variant]; }
uint32_t           mandel_rsx_vbuf_offset(void){ return g_vbuf_offset; }
uint32_t           mandel_rsx_vp_pos_index(void){ return g_vp_pos_index; }
CGparameter        mandel_rsx_p_center(void)   { return g_p_center[g_fp_variant]; }
CGparameter        mandel_rsx_p_halfSize(void) { return g_p_halfSize[g_fp_variant]; }
CGparameter        mandel_rsx_p_palPhases(void){ return g_p_palPhases[g_fp_variant]; }
CGparameter        mandel_rsx_p_palAmps(void)  { return g_p_palAmps[g_fp_variant]; }

void mandel_rsx_get_uniforms(float *center, float *halfSize, float palPhases[4], float palAmps[4])
{
    const palette_def_t *p = &PALETTES[g_palette_id < 5 ? g_palette_id : 0];
    center[0]   = (float)g_center_re;
    center[1]   = (float)g_center_im;
    halfSize[0] = (float)g_half_w;
    halfSize[1] = (float)g_half_h;
    palPhases[0] = p->pr; palPhases[1] = p->pg;
    palPhases[2] = p->pb; palPhases[3] = g_hue_offset;
    palAmps[0]   = p->ar; palAmps[1]   = p->ag;
    palAmps[2]   = p->ab; palAmps[3]   = (float)g_max_iter;
}

const char *mandel_rsx_palette_name(uint32_t id) { return palette_name(id); }

const bench_module_t bench_mandelbrot_rsx = {
    .id           = "mandelbrot_rsx",
    .display_name = "Mandelbrot (RSX fragment shader)",
    .category     = "render",
    .kind         = BENCH_KIND_BATCH,
    .init         = mandelbrot_rsx_init,
    .start        = mandelbrot_rsx_start,
    .stop         = mandelbrot_rsx_stop,
    .tick         = mandelbrot_rsx_tick,
    .render       = mandelbrot_rsx_render,
    .input        = mandelbrot_rsx_input,
    .cleanup      = mandelbrot_rsx_cleanup,
};