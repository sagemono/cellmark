// parts of this benchmark are derrived of others' work, see LICENSE under this directory
// https://github.com/mschilder123/boxplorer2

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include <sys/spu_image.h>
#include <sys/spu_thread.h>
#include <sys/spu_thread_group.h>
#include <sys/time_util.h>
#include <cell/pad/pad_codes.h>

#include "bench.h"
#include "stress_common.h"
#include "gcm.h"
#include "cellmark.h"
#include "kleinian_benchmark.h"

#define ERR_IMG_IMPORT   1
#define ERR_GRP_CREATE   2
#define ERR_THR_INIT     3
#define ERR_GRP_START    4
#define ERR_GRP_JOIN     5
#define ERR_DEC_ZERO     6
#define ERR_FRAME_ALLOC  7
#define ERR_GCM_MAP      8

extern const char _binary_spu_kleinian_elf_start[];

static uint64_t g_tb_freq     = 0;
static int      g_initialized = 0;

static sys_spu_image_t g_spu_img;
static int             g_image_loaded = 0;

static void     *g_frame_buf       = NULL;
static uint32_t  g_frame_buf_size  = 0;
static uint32_t  g_frame_io_offset = 0;

static uint32_t  g_render_w   = 640;
static uint32_t  g_render_h   = 360;
static uint32_t  g_row_bytes  = 640 * 4;
static uint32_t  g_rows_per_spe = 60;

static uint32_t  g_depth_off  = 0;    // byte offset of depth buffer
static uint32_t  g_pre_off    = 0;    // byte offset of prepass map
static uint32_t  g_pre_w      = 0;    // RT-pitch-aligned texel width
static uint32_t  g_pre_h      = 0;

static int       g_prepass    = 0;
static int       g_pre_valid  = 0;    // a map for the upcoming frame is queued
static int       g_dof        = 0;    // L3 toggles
static float     g_focus      = 2.0f; // DoF autofocus EMA

static double g_cam_x, g_cam_y, g_cam_z;
static double g_yaw, g_pitch;
static float  g_hue = 0.0f;
static uint32_t g_quality = 1;   // 0 = fast, 1 = default, 2 = quality

static int      g_autopilot = 0;
static uint32_t g_ap_frame  = 0;

static const struct { uint32_t iters, color_iters, max_steps, refiter; } QUALITY[KLEIN_QUALITY_COUNT] = {
    {  8, 4,  64, 1 },   // fast - no reflections
    { 11, 7,  96, 2 },   // default - one bounce of reflection
    { 11, 7, 137, 3 },   // quality - the full reference
};

static klein_params_t g_params [KLEIN_NUM_SPES] __attribute__((aligned(128)));
static klein_result_t g_results[KLEIN_NUM_SPES] __attribute__((aligned(128)));
static klein_summary_t g_summary;

static double g_c_x, g_c_y, g_c_z, g_c_yaw, g_c_pitch;
static float  g_c_hue;
static uint32_t g_c_quality;
static int    g_cache_valid = 0;

static void reset_camera(void)
{
    // reflectoids/default.cfg: position (-0.476, -3.325, 0.098), direction (0.956, 0.286, 0.059). Z-up: pitch tilts toward +Z
    g_cam_x = -0.475886;
    g_cam_y = -3.32459;
    g_cam_z =  0.0983495;
    {
        double dx = 0.956488, dy = 0.285832, dz = 0.0585688;
        g_pitch = asin(dz);
        g_yaw   = atan2(dx, dy);
    }
    g_cache_valid = 0;
}

static void record_failure(int step, int code)
{
    g_summary.last_err_step = step;
    g_summary.last_err_code = code;
    g_summary.disabled = 1;
    printf("[kleinian] FAIL step=%d code=0x%08x\n", step, (unsigned)code);
}

int kleinian_init(uint64_t tb_freq)
{
    g_tb_freq = tb_freq;
    memset(&g_summary, 0, sizeof(g_summary));
    reset_camera();
    g_initialized = 1;
    printf("[kleinian] init OK (lazy alloc on first activation)\n");
    return 0;
}

static const struct { uint32_t w, h; } KLEIN_RES_TRY[] = {
    { 640, 360 },
    { 480, 270 },
    { 384, 216 },
    { 320, 180 },
};
#define KLEIN_RES_TRY_N (sizeof(KLEIN_RES_TRY)/sizeof(KLEIN_RES_TRY[0]))

static int allocate_frame_buffer(void)
{
    extern uint32_t screen_width, screen_height;
    unsigned t;
    for (t = 0; t < KLEIN_RES_TRY_N; t++) {
        uint32_t tw = KLEIN_RES_TRY[t].w;
        uint32_t th = KLEIN_RES_TRY[t].h;
        uint32_t row_bytes, frame_bytes, size;
        void *buf; uint32_t io;

        uint32_t depth_off, pre_off, pre_w, pre_h;

        if (tw > screen_width || th > screen_height) continue;
        tw &= ~1u;
        th -= (th % KLEIN_NUM_SPES);
        if (tw == 0 || th == 0) continue;

        row_bytes   = tw * KLEIN_PIXEL_BYTES;
        frame_bytes = row_bytes * th;

        depth_off = (frame_bytes + 1023u) & ~1023u;
        pre_w = ((tw / 4u) + 15u) & ~15u;
        pre_h = (th + 3u) / 4u;
        pre_off = (depth_off + frame_bytes + 1023u) & ~1023u;
        size = (pre_off + pre_w * pre_h * 4u + (1u << 20) - 1u) & ~((1u << 20) - 1u);

        buf = memalign(1024 * 1024, size);
        if (!buf) {
            printf("[kleinian] %ux%u alloc failed, trying smaller\n", tw, th);
            continue;
        }
        memset(buf, 0, size);
        io = gcm_map_main_buffer(buf, size);
        if (io == 0) { free(buf); continue; }

        g_render_w = tw; g_render_h = th;
        g_row_bytes = row_bytes;
        g_rows_per_spe = th / KLEIN_NUM_SPES;
        g_frame_buf = buf; g_frame_buf_size = size; g_frame_io_offset = io;
        g_depth_off = depth_off; g_pre_off = pre_off;
        g_pre_w = pre_w; g_pre_h = pre_h;
        printf("[kleinian] %ux%u, %u rows/SPE, %u MB buf, io=0x%08x, pre %ux%u\n", tw, th, g_rows_per_spe, size/(1024*1024), io, pre_w, pre_h);
        return 0;
    }
    return -1;
}

static void release_frame_buffer(void)
{
    if (g_frame_io_offset) { gcm_unmap_main_buffer(g_frame_io_offset); g_frame_io_offset = 0; }
    if (g_frame_buf) { free(g_frame_buf); g_frame_buf = NULL; }
    g_frame_buf_size = 0;
    g_cache_valid = 0;
}

void kleinian_start(void)
{
    if (!g_initialized) return;
    g_autopilot = 0;
    if (klein_rsx_init_shaders() != 0)
        printf("[kleinian] RSX shaders unavailable, falling back to blit\n");
    if (g_frame_buf) return;
    if (allocate_frame_buffer() != 0) { record_failure(ERR_FRAME_ALLOC, 0); return; }
    reset_camera();
    g_summary.disabled = 0;
}

void kleinian_stop(void)    { release_frame_buffer(); }
void kleinian_cleanup(void) { release_frame_buffer(); }

static double analog_axis(uint8_t raw)
{
    int v = (int)raw - 128;
    if (v > -24 && v < 24) return 0.0;
    if (v < 0) v += 24; else v -= 24;
    return (double)v / 103.0;
}

/* Z-up basis from yaw/pitch. */
static void camera_axes(double *fx, double *fy, double *fz, double *rx, double *ry, double *rz, double *ux, double *uy, double *uz)
{
    double cy = cos(g_yaw), sy = sin(g_yaw);
    double cp = cos(g_pitch), sp = sin(g_pitch);
    *fx = cp*sy;  *fy = cp*cy;  *fz = sp;      // forward
    *rx = cy;     *ry = -sy;    *rz = 0.0;     // right
    *ux = -sy*sp; *uy = -cy*sp; *uz = cp;      // up = right x forward
}

typedef struct { float px, py, pz, dx, dy, dz; } klein_key_t;
static const klein_key_t KLEIN_PATH[] = {
    { 0.00456264f, -3.22998f, 0.0870265f,  0.0479935f, 0.321968f, -0.945533f },
    { -0.0068089f, -3.22604f, -0.000567084f,  -0.209868f, -0.522238f, -0.826573f },
    { -0.039786f, -3.21509f, -0.00284366f,  -0.852786f, -0.405454f, -0.329185f },
    { 0.154786f, -3.15589f, 0.0195536f,  -0.94033f, -0.263952f, -0.214729f },
    { 0.122125f, -3.02948f, 0.0311959f,  -0.418817f, -0.8146f, 0.401273f },
    { 0.0451053f, -2.91851f, 0.0517434f,  -0.0289254f, -0.995737f, 0.0875841f },
    { -0.150479f, -2.91426f, 0.0543293f,  0.683447f, -0.7287f, -0.0435419f },
    { -0.346111f, -3.04934f, 0.0496718f,  0.809023f, -0.485251f, 0.331682f },
    { -0.462413f, -3.58213f, 0.10853f,  0.824793f, 0.55661f, -0.099507f },
    { -0.172903f, -4.05452f, 0.350764f,  0.137335f, 0.913945f, -0.381894f },
    { 0.477854f, -3.96367f, 0.12608f,  -0.532705f, 0.66698f, -0.520925f },
    { 0.671771f, -3.60229f, 0.097487f,  -0.943648f, 0.218165f, -0.248861f },
    { 0.616544f, -3.43696f, 0.0353766f,  -0.828089f, -0.128447f, -0.545683f },
    { 0.567564f, -3.42771f, 0.00874003f,  -0.918382f, 0.38889f, -0.0730626f },
    { 0.528843f, -3.41045f, 0.00764268f,  -0.948205f, 0.314829f, 0.0423148f },
    { 0.35976f, -3.34447f, 0.0245307f,  -0.918612f, 0.388249f, -0.0735841f },
    { 0.31139f, -3.31256f, 0.0156934f,  -0.832475f, 0.531077f, -0.157932f },
    { 0.245197f, -3.27979f, 0.0231455f,  -0.88696f, 0.341052f, 0.311425f },
    { 0.203001f, -3.26578f, 0.0676334f,  -0.381403f, -0.0141436f, 0.924301f },
    { 0.196967f, -3.28762f, 0.106264f,  -0.294403f, -0.55847f, 0.775524f },
    { 0.186204f, -3.31076f, 0.127943f,  -0.198752f, -0.829133f, 0.522529f },
    { 0.200965f, -3.3266f, 0.145965f,  0.0794761f, -0.978653f, 0.189532f },
    { 0.34737f, -3.31308f, 0.163532f,  -0.24999f, -0.930063f, -0.269235f },
    { 0.456991f, -3.31639f, 0.236238f,  -0.50264f, -0.456188f, -0.734333f },
    { 0.670403f, -3.76816f, 0.526114f,  -0.688306f, 0.564153f, -0.456033f },
    { 0.547834f, -3.8102f, 0.670097f,  -0.693308f, 0.385133f, -0.609096f },
    { 0.244495f, -3.47788f, 0.472801f,  -0.539597f, 0.512057f, -0.668306f },
    { 0.126147f, -3.35645f, 0.346559f,  -0.581394f, 0.631079f, -0.513537f },
    { 0.104181f, -3.3265f, 0.31368f,  -0.485165f, 0.552416f, -0.677829f },
    { 0.153374f, -3.19634f, 0.243053f,  -0.829432f, -0.246449f, -0.501303f },
    { 0.152517f, -3.11375f, 0.168368f,  -0.838165f, -0.493788f, -0.23163f },
    { 0.0971644f, -3.08132f, 0.182198f,  -0.459151f, -0.164637f, -0.872969f },
    { -0.0407727f, -3.04412f, 0.181049f,  0.795118f, -0.46413f, -0.390347f },
    { -0.108238f, -3.11972f, 0.192353f,  0.702185f, -0.489801f, -0.51675f },
    { -0.170827f, -3.23951f, 0.218469f,  0.832477f, 0.114641f, -0.542069f },
    { -0.118816f, -3.37714f, 0.165676f,  0.581052f, 0.749478f, -0.317272f },
    { -0.0822389f, -3.32222f, 0.145023f,  0.639143f, 0.724864f, -0.257038f },
    { -0.073899f, -3.31155f, 0.145799f,  0.45481f, 0.724306f, 0.518197f },
    { -0.0718115f, -3.29705f, 0.157324f,  -0.0670778f, 0.850366f, 0.521899f },
    { -0.0633421f, -3.26745f, 0.168767f,  0.534695f, 0.83623f, 0.121742f },
    { -0.0234504f, -3.24438f, 0.164568f,  0.969507f, 0.163967f, -0.182127f },
    { 0.0219885f, -3.25416f, 0.156189f,  0.058206f, 0.0307615f, -0.997831f },
    { 0.0166863f, -3.26023f, 0.139555f,  -0.623287f, -0.42886f, -0.653905f },
    { 0.00700304f, -3.26143f, 0.129233f,  -0.244532f, 0.354837f, -0.902383f },
    { 0.00351775f, -3.22776f, 0.11638f,  -0.16501f, -0.246708f, -0.954938f },
    { -0.000575357f, -3.21416f, 0.105418f,  0.311592f, 0.18004f, -0.933004f },
};
#define KLEIN_PATH_N   ((int)(sizeof(KLEIN_PATH)/sizeof(KLEIN_PATH[0])))
#define KLEIN_SEG_FRAMES 90

static double catmull(double p0, double p1, double p2, double p3, double t)
{
    double t2 = t*t, t3 = t2*t;
    return 0.5*((2.0*p1) + (-p0 + p2)*t + (2.0*p0 - 5.0*p1 + 4.0*p2 - p3)*t2 + (-p0 + 3.0*p1 - 3.0*p2 + p3)*t3);
}

static void path_camera_at(uint32_t frame, double *cx, double *cy, double *cz, double *yaw, double *pitch)
{
    int seg = (int)(frame / KLEIN_SEG_FRAMES) % KLEIN_PATH_N;
    double t = (double)(frame % KLEIN_SEG_FRAMES) / (double)KLEIN_SEG_FRAMES;
    const klein_key_t *k0 = &KLEIN_PATH[(seg + KLEIN_PATH_N - 1) % KLEIN_PATH_N];
    const klein_key_t *k1 = &KLEIN_PATH[seg];
    const klein_key_t *k2 = &KLEIN_PATH[(seg + 1) % KLEIN_PATH_N];
    const klein_key_t *k3 = &KLEIN_PATH[(seg + 2) % KLEIN_PATH_N];
    double dx, dy, dz, len;

    *cx = catmull(k0->px, k1->px, k2->px, k3->px, t);
    *cy = catmull(k0->py, k1->py, k2->py, k3->py, t);
    *cz = catmull(k0->pz, k1->pz, k2->pz, k3->pz, t);

    dx = catmull(k0->dx, k1->dx, k2->dx, k3->dx, t);
    dy = catmull(k0->dy, k1->dy, k2->dy, k3->dy, t);
    dz = catmull(k0->dz, k1->dz, k2->dz, k3->dz, t);
    len = sqrt(dx*dx + dy*dy + dz*dz);
    if (len > 1e-9) { dx /= len; dy /= len; dz /= len; }
    if (dz >  0.999) dz =  0.999;
    if (dz < -0.999) dz = -0.999;
    *pitch = asin(dz);
    *yaw   = atan2(dx, dy);
}

static void autopilot_step(void)
{
    path_camera_at(g_ap_frame, &g_cam_x, &g_cam_y, &g_cam_z, &g_yaw, &g_pitch);
    g_ap_frame++;
}

static double de_at_camera(void)
{
    double x = g_cam_x, y = g_cam_y, z = g_cam_z;
    double dfac = 1.0;
    int i;
    for (i = 0; i < 11; i++) {
        double cx = (x < -0.808001) ? -0.808001 : (x > 0.808001 ? 0.808001 : x);
        double cy = (y < -0.808)    ? -0.808    : (y > 0.808    ? 0.808    : y);
        double cz = (z < -1.167)    ? -1.167    : (z > 1.167    ? 1.167    : z);
        x = 2.0*cx - x;
        y = 2.0*cy - y;
        z = 2.0*cz - z;
        {
            double r2 = x*x + y*y + z*z;
            double k  = (r2 > 1e-12) ? (1.0 / r2) : 1e12;   // Size=1
            if (k < 1.0) k = 1.0;
            x *= k; y *= k; z *= k; dfac *= k;
        }
        // julia seed is zero
    }
    {
        double lxy   = sqrt(x*x + y*y);
        double rxy   = lxy - 10.892;
        double denom = sqrt(x*x + y*y + z*z);
        double shape = (denom > 1e-12) ? fabs(lxy * z) / denom : 0.0;
        double d     = (rxy > shape) ? rxy : shape;
        d = 0.763001 * d / dfac;
        return fabs(d);
    }
}

static void apply_input(void)
{
    double move = de_at_camera() * 0.5;
    double turn = 0.03;
    double fx, fy, fz, rx, ry, rz, ux, uy, uz;

    if (move < 0.0008) move = 0.0008;
    if (move > 0.05)   move = 0.05;

    if (g_autopilot) { autopilot_step(); return; }

    camera_axes(&fx, &fy, &fz, &rx, &ry, &rz, &ux, &uy, &uz);

    {
        double ls_x = analog_axis(pad_lx);
        double ls_y = analog_axis(pad_ly);
        g_cam_x += (rx*ls_x - fx*ls_y) * move;
        g_cam_y += (ry*ls_x - fy*ls_y) * move;
        g_cam_z += (rz*ls_x - fz*ls_y) * move;
    }

    if (pad_held2 & CELL_PAD_CTRL_CROSS)  g_cam_z += move;
    if (pad_held2 & CELL_PAD_CTRL_CIRCLE) g_cam_z -= move;

    g_yaw   += analog_axis(pad_rx) * turn;
    g_pitch -= analog_axis(pad_ry) * turn;
    if (g_pitch >  1.5) g_pitch =  1.5;
    if (g_pitch < -1.5) g_pitch = -1.5;

    if (pad_held1 & CELL_PAD_CTRL_RIGHT) g_hue += 0.008f;
    if (pad_held1 & CELL_PAD_CTRL_LEFT)  g_hue -= 0.008f;
    if (g_hue >= 1.0f) g_hue -= 1.0f;
    if (g_hue <  0.0f) g_hue += 1.0f;
}

void kleinian_set_autopilot(int on)
{
    g_autopilot = on;
    g_ap_frame  = 0;
    g_pre_valid = 0;
    g_cache_valid = 0;
}

void kleinian_set_quality(uint32_t q)
{
    g_quality = q % KLEIN_QUALITY_COUNT;
    g_pre_valid = 0;
    g_cache_valid = 0;
}

static int view_changed(void)
{
    if (!g_cache_valid) return 1;
    return g_cam_x != g_c_x || g_cam_y != g_c_y || g_cam_z != g_c_z || g_yaw != g_c_yaw || g_pitch != g_c_pitch || g_hue != g_c_hue || g_quality != g_c_quality;
}

static void commit_cache(void)
{
    g_c_x = g_cam_x; g_c_y = g_cam_y; g_c_z = g_cam_z;
    g_c_yaw = g_yaw; g_c_pitch = g_pitch;
    g_c_hue = g_hue; g_c_quality = g_quality;
    g_cache_valid = 1;
}

static void build_camera_basis(klein_params_t *p)
{
    extern uint32_t screen_width, screen_height;
    double fx, fy, fz, rx, ry, rz, ux, uy, uz;
    camera_axes(&fx, &fy, &fz, &rx, &ry, &rz, &ux, &uy, &uz);

    double tan_hx = 1.0;                 // tan(45deg)
    double aspect = (double)g_render_h / (double)g_render_w;
    double tan_hy = tan_hx * aspect;
    (void)screen_width; (void)screen_height;

    p->cam_pos[0] = (float)g_cam_x; p->cam_pos[1] = (float)g_cam_y; p->cam_pos[2] = (float)g_cam_z; p->cam_pos[3] = 0;
    p->cam_fwd[0] = (float)fx; p->cam_fwd[1] = (float)fy; p->cam_fwd[2] = (float)fz; p->cam_fwd[3] = 0;
    p->cam_right[0] = (float)(rx*tan_hx); p->cam_right[1] = (float)(ry*tan_hx); p->cam_right[2] = (float)(rz*tan_hx); p->cam_right[3] = 0;
    p->cam_up[0] = (float)(ux*tan_hy); p->cam_up[1] = (float)(uy*tan_hy); p->cam_up[2] = (float)(uz*tan_hy); p->cam_up[3] = 0;
}

static void fill_fractal_params(klein_params_t *p)
{
    /* knighty Reflectoids/default.cfg - the multi-bounce reflective
     * PKlein. Its shader maps params differently from Pkleinian:
     * CSize=(par1.y,par1.x,par2.y), C=(par2.x,par3.y,par3.x)=0,
     * ZHole=par9.y, DIST_MULT=par9.x, REFACTOR=par8.z, REFITER=par9.z,
     * PKColor=(par6.y,par6.x,par7.y), ColRatio=par7.x. */
    p->csize[0] = 0.808001f; p->csize[1] = 0.808f; p->csize[2] = 1.167f; p->csize[3] = 0.0f;
    p->cvector[0] = 0.0f; p->cvector[1] = 0.0f; p->cvector[2] = 0.0f; p->cvector[3] = 0.0f;
    p->offset[0] = 0.0f; p->offset[1] = 0.0f; p->offset[2] = 0.0f; p->offset[3] = 0.0f;
    p->size      = 1.0f;         /* par[0].y */
    p->de_offset = 0.0f;         /* par[0].x */
    p->dist_mult = 0.763001f;    /* par[9].x */
    p->pz_par    = 10.892f;      /* ZHole, par[9].y */
    p->min_dist  = 0.000794328f;
    p->glow_strength = 0.499999f;
    p->ao_eps        = 0.0499998f;
    p->ao_strength   = 0.149624f;
    p->dist_to_color = 0.200951f;
    p->colratio  = 0.543f;
    p->pkcol[0]  = 0.647f;
    p->pkcol[1]  = -1.072f;
    p->pkcol[2]  = 1.0f;
    p->refactor  = 0.5f;
    p->refiter   = QUALITY[g_quality].refiter;
    p->hue       = g_hue;
}

void kleinian_tick(uint64_t tb_freq)
{
    sys_spu_thread_group_t           grp;
    sys_spu_thread_t                 th[KLEIN_NUM_SPES];
    sys_spu_thread_group_attribute_t gattr;
    sys_spu_thread_attribute_t       tattr;
    sys_spu_thread_argument_t        targ;
    int ret, cause, status, i;
    uint32_t max_dec = 0;
    uint64_t steps_total = 0, de_total = 0;
    (void)tb_freq;

    if (g_summary.disabled || !g_initialized) return;

    apply_input();

    if (!view_changed()) { g_summary.static_view = 1; return; }
    g_summary.static_view = 0;

    if (!g_image_loaded) {
        ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_kleinian_elf_start, SYS_SPU_IMAGE_PROTECT);
        if (ret != CELL_OK)
            ret = sys_spu_image_import(&g_spu_img, (const void *)_binary_spu_kleinian_elf_start, SYS_SPU_IMAGE_DIRECT);
        if (ret != CELL_OK) { record_failure(ERR_IMG_IMPORT, ret); return; }
        g_image_loaded = 1;
    }

    sys_spu_thread_group_attribute_initialize(gattr);
    sys_spu_thread_group_attribute_name(gattr, "kleinian");
    ret = sys_spu_thread_group_create(&grp, KLEIN_NUM_SPES, 100, &gattr);
    if (ret != CELL_OK) { record_failure(ERR_GRP_CREATE, ret); return; }

    memset(g_params, 0, sizeof(g_params));
    memset(g_results, 0, sizeof(g_results));
    for (i = 0; i < (int)KLEIN_NUM_SPES; i++) {
        klein_params_t *p = &g_params[i];
        p->spe_index  = (uint32_t)i;
        p->total_spes = KLEIN_NUM_SPES;
        p->row_start  = (uint32_t)i * g_rows_per_spe;
        p->row_count  = g_rows_per_spe;
        p->width      = g_render_w;
        p->height     = g_render_h;
        p->row_bytes  = g_row_bytes;
        p->max_steps  = QUALITY[g_quality].max_steps;
        p->iters      = QUALITY[g_quality].iters;
        p->color_iters= QUALITY[g_quality].color_iters;
        p->ea_frame   = (uint64_t)(uintptr_t)g_frame_buf;
        p->ea_results = (uint64_t)(uintptr_t)g_results;
        p->ea_depth   = (uint64_t)(uintptr_t)((uint8_t *)g_frame_buf + g_depth_off);
        p->ea_prepass = 0;
        p->pre_w      = g_pre_w;
        p->pre_h      = g_pre_h;
        p->pre_safety = 0.98f;
        build_camera_basis(p);
        fill_fractal_params(p);
    }

    if (g_prepass && g_autopilot && g_pre_valid &&
        klein_rsx_shaders_ok() && klein_rsx_prepass_ready()) {
        for (i = 0; i < (int)KLEIN_NUM_SPES; i++)
            g_params[i].ea_prepass = (uint64_t)(uintptr_t)((uint8_t *)g_frame_buf + g_pre_off);
    }
    g_pre_valid = 0;

    for (i = 0; i < (int)KLEIN_NUM_SPES; i++) {
        sys_spu_thread_attribute_initialize(tattr);
        sys_spu_thread_attribute_name(tattr, "klein_spe");
        memset(&targ, 0, sizeof(targ));
        targ.arg1 = (uint64_t)(uintptr_t)&g_params[i];
        ret = sys_spu_thread_initialize(&th[i], grp, i, &g_spu_img, &tattr, &targ);
        if (ret != CELL_OK) { record_failure(ERR_THR_INIT, ret); goto fail; }
    }

    ret = sys_spu_thread_group_start(grp);
    if (ret != CELL_OK) { record_failure(ERR_GRP_START, ret); goto fail; }
    ret = sys_spu_thread_group_join(grp, &cause, &status);
    if (ret != CELL_OK) { record_failure(ERR_GRP_JOIN, ret); goto fail; }
    sys_spu_thread_group_destroy(grp);

    {
        int worst = 0;
        for (i = 0; i < (int)KLEIN_NUM_SPES; i++) {
            if (g_results[i].dec_ticks > max_dec) { max_dec = g_results[i].dec_ticks; worst = i; }
            steps_total += g_results[i].steps_done;
            de_total    += g_results[i].de_evals;
        }
        if (max_dec != 0u) {
            float sp = 100.0f * (float)g_results[worst].shade_ticks / (float)max_dec;
            float dp = 100.0f * (float)g_results[worst].dma_ticks   / (float)max_dec;
            if (g_summary.frames_rendered == 0u) { g_summary.shade_pct = sp; g_summary.dma_pct = dp; }
            else {
                g_summary.shade_pct = 0.7f * g_summary.shade_pct + 0.3f * sp;
                g_summary.dma_pct   = 0.7f * g_summary.dma_pct   + 0.3f * dp;
            }
        }
    }
    if (max_dec == 0u) { record_failure(ERR_DEC_ZERO, 0); return; }

    {
        double secs = (double)max_dec / (double)g_tb_freq;
        float ms  = (float)(secs * 1.0e3);
        float fps = (float)(1.0 / secs);
        float mst = (float)((double)steps_total / secs / 1.0e6);
        float mde = (float)((double)de_total / secs / 1.0e6);
        if (g_summary.frames_rendered == 0u) {
            g_summary.ms_per_frame = ms; g_summary.fps = fps;
            g_summary.msteps_per_sec = mst; g_summary.mde_per_sec = mde;
        } else {
            g_summary.ms_per_frame   = 0.7f*g_summary.ms_per_frame   + 0.3f*ms;
            g_summary.fps            = 0.7f*g_summary.fps            + 0.3f*fps;
            g_summary.msteps_per_sec = 0.7f*g_summary.msteps_per_sec + 0.3f*mst;
            g_summary.mde_per_sec    = 0.7f*g_summary.mde_per_sec    + 0.3f*mde;
        }
    }
    g_summary.render_w  = g_render_w;
    g_summary.render_h  = g_render_h;
    g_summary.quality   = g_quality;
    g_summary.max_steps = QUALITY[g_quality].max_steps;
    g_summary.iters     = QUALITY[g_quality].iters;
    g_summary.cam_x = g_cam_x; g_summary.cam_y = g_cam_y; g_summary.cam_z = g_cam_z;
    g_summary.hue   = g_hue;

      // TODO: improve, autofocus is poor and does not match what is infront of the camera and foreground 
    { // this is rlly shit
        float d = *(volatile float *)((uint8_t *)g_frame_buf + g_depth_off + ((g_render_h / 2u) * g_render_w + g_render_w / 2u) * 4u);
        if (d > 0.01f && d < 10.5f)
            g_focus += 0.25f * (d - g_focus);
    }
    g_summary.prepass = (uint32_t)(g_prepass && klein_rsx_shaders_ok());
    g_summary.dof     = (uint32_t)g_dof;
    g_summary.focus   = g_focus;
    g_summary.frames_rendered++;
    commit_cache();
    return;

fail:
    sys_spu_thread_group_destroy(grp);
}

void kleinian_input(uint16_t btns1, uint16_t btns2)
{
    if (btns2 & CELL_PAD_CTRL_SQUARE)
        g_quality = (g_quality + 1u) % KLEIN_QUALITY_COUNT;
    if (btns2 & CELL_PAD_CTRL_L1)
        reset_camera();
    if (btns1 & (CELL_PAD_CTRL_SELECT | CELL_PAD_CTRL_R3))
        kleinian_set_autopilot(!g_autopilot);
    if (btns1 & CELL_PAD_CTRL_UP)
        kleinian_set_prepass(!g_prepass);
    if (btns1 & CELL_PAD_CTRL_L3)
        g_dof = !g_dof;
}

void kleinian_set_prepass(int on)
{
    g_prepass = on;
    g_pre_valid = 0;
    g_cache_valid = 0;
}

void kleinian_prepass_kick_next(void)
{
    klein_params_t pk;
    double sx, sy, sz, syaw, spt;

    if (!g_prepass || !g_autopilot || !klein_rsx_shaders_ok() ||
        g_summary.disabled || !g_frame_buf ||
        g_pre_w > 160u || g_pre_h > 92u)
        return;

    sx = g_cam_x; sy = g_cam_y; sz = g_cam_z; syaw = g_yaw; spt = g_pitch;
    path_camera_at(g_ap_frame, &g_cam_x, &g_cam_y, &g_cam_z, &g_yaw, &g_pitch);
    memset(&pk, 0, sizeof(pk));
    build_camera_basis(&pk);
    fill_fractal_params(&pk);
    g_cam_x = sx; g_cam_y = sy; g_cam_z = sz; g_yaw = syaw; g_pitch = spt;

    {
        float cone_k = 1.7f * 4.0f / (float)g_render_w; // produces horrible quantization... TODO? 
        float margin = 3.0e-4f;
        klein_rsx_prepass_kick(&pk, g_frame_io_offset + g_pre_off, g_pre_w, g_pre_h, QUALITY[g_quality].iters, cone_k, margin);
    }
    g_pre_valid = 1;
}

uint32_t klein_depth_io_offset(void) { return g_frame_io_offset ? g_frame_io_offset + g_depth_off : 0; }

const klein_summary_t *kleinian_get_summary(void) { return &g_summary; }

uint32_t mandel_klein_io_offset(void)  { return g_frame_io_offset; }
uint32_t mandel_klein_render_w(void)   { return g_render_w; }
uint32_t mandel_klein_render_h(void)   { return g_render_h; }
uint32_t mandel_klein_row_bytes(void)  { return g_row_bytes; }

const bench_module_t bench_kleinian = {
    .id           = "kleinian",
    .display_name = "Kleinian (SPE raymarch 3D fractal)",
    .category     = "render",
    .kind         = BENCH_KIND_BATCH,
    .init         = kleinian_init,
    .start        = kleinian_start,
    .stop         = kleinian_stop,
    .tick         = kleinian_tick,
    .render       = kleinian_render,
    .input        = kleinian_input,
    .cleanup      = kleinian_cleanup,
};