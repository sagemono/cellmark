// parts of this benchmark are derrived of others' work, see LICENSE under this directory
// https://github.com/mschilder123/boxplorer2

#include <stdio.h>
#include <string.h>

#include <cell/gcm.h>

#include "gcm.h"
#include "kleinian_benchmark.h"

extern const char _binary_klein_post_vp_vpo_start[];
extern const char _binary_klein_post_fp_fpo_start[];
extern const char _binary_klein_pre8_fp_fpo_start[];
extern const char _binary_klein_pre11_fp_fpo_start[];

#define KLEIN_RSX_LABEL 128

typedef struct __attribute__((aligned(16))) { float x, y; } kr_vert_t;
static const kr_vert_t KR_TRI[3] = {
    { -1.0f, -1.0f },
    {  3.0f, -1.0f },
    { -1.0f,  3.0f },
};

static int        g_ok = 0;
static CGprogram  g_vp = NULL;
static void      *g_vp_ucode = NULL;
static uint32_t   g_vp_pos_index = 0;
static kr_vert_t *g_vbuf = NULL;
static uint32_t   g_vbuf_offset = 0;
static uint32_t   g_label_seq = 0;

static CGprogram   g_fp[3]        = { NULL, NULL, NULL };
static void       *g_fp_ucode[3]  = { NULL, NULL, NULL };
static uint32_t    g_fp_offset[3] = { 0, 0, 0 };

static CGparameter g_post_texel, g_post_dof;
static CGparameter g_pre_campos[2], g_pre_camfwd[2], g_pre_camright[2], g_pre_camup[2];
static CGparameter g_pre_deparam[2], g_pre_mparam[2];

static int load_fp(int idx, CGprogram prog)
{
    void    *ucode = NULL;
    uint32_t size  = 0;

    cellGcmCgInitProgram(prog);
    cellGcmCgGetUCode(prog, &ucode, &size);
    g_fp_ucode[idx] = gcm_local_heap_alloc(size, 64);
    if (!g_fp_ucode[idx]) {
        printf("[klein_rsx] FP[%d] local alloc failed (%u bytes)\n", idx, (unsigned)size);
        return -1;
    }
    memcpy(g_fp_ucode[idx], ucode, size);
    cellGcmAddressToOffset(g_fp_ucode[idx], &g_fp_offset[idx]);

    {
        uint32_t mask = cellGcmCgGetAttribOutputMask(prog);
        mask &= ~(CELL_GCM_ATTRIB_OUTPUT_MASK_BACKDIFFUSE | CELL_GCM_ATTRIB_OUTPUT_MASK_BACKSPECULAR | CELL_GCM_ATTRIB_OUTPUT_MASK_FOG | CELL_GCM_ATTRIB_OUTPUT_MASK_POINTSIZE);
        cellGcmCgSetAttribOutputMask(prog, mask);
    }

    g_fp[idx] = prog;
    return 0;
}

int klein_rsx_shaders_ok(void) { return g_ok; }

int klein_rsx_init_shaders(void)
{
    int v;

    if (g_ok) return 0;

    g_vp = (CGprogram)(void *)_binary_klein_post_vp_vpo_start;
    cellGcmCgInitProgram(g_vp);
    {
        uint32_t vp_size = 0;
        cellGcmCgGetUCode(g_vp, &g_vp_ucode, &vp_size);
    }
    {
        CGparameter pPos = cellGcmCgGetNamedParameter(g_vp, "position");
        g_vp_pos_index   = cellGcmCgGetParameterResource(g_vp, pPos) - CG_ATTR0;
    }

    if (load_fp(0, (CGprogram)(void *)_binary_klein_post_fp_fpo_start) != 0) return -1;
    if (load_fp(1, (CGprogram)(void *)_binary_klein_pre8_fp_fpo_start) != 0) return -1;
    if (load_fp(2, (CGprogram)(void *)_binary_klein_pre11_fp_fpo_start) != 0) return -1;

    g_post_texel = cellGcmCgGetNamedParameter(g_fp[0], "texel");
    g_post_dof   = cellGcmCgGetNamedParameter(g_fp[0], "dof");
    if (!g_post_texel || !g_post_dof) {
        printf("[klein_rsx] post FP params missing\n");
        return -1;
    }
    for (v = 0; v < 2; v++) {
        CGprogram p = g_fp[1 + v];
        g_pre_campos[v]   = cellGcmCgGetNamedParameter(p, "camPos");
        g_pre_camfwd[v]   = cellGcmCgGetNamedParameter(p, "camFwd");
        g_pre_camright[v] = cellGcmCgGetNamedParameter(p, "camRight");
        g_pre_camup[v]    = cellGcmCgGetNamedParameter(p, "camUp");
        g_pre_deparam[v]  = cellGcmCgGetNamedParameter(p, "deParam");
        g_pre_mparam[v]   = cellGcmCgGetNamedParameter(p, "mParam");
        if (!g_pre_campos[v] || !g_pre_camfwd[v] || !g_pre_camright[v] ||
            !g_pre_camup[v] || !g_pre_deparam[v] || !g_pre_mparam[v]) {
            printf("[klein_rsx] prepass FP[%d] params missing\n", v);
            return -1;
        }
    }

    g_vbuf = (kr_vert_t *)gcm_local_heap_alloc(sizeof(KR_TRI), 128);
    if (!g_vbuf) return -1;
    memcpy(g_vbuf, KR_TRI, sizeof(KR_TRI));
    cellGcmAddressToOffset(g_vbuf, &g_vbuf_offset);

    g_ok = 1;
    printf("[klein_rsx] shaders loaded (post/pre8/pre11, VB @ 0x%08x)\n", (unsigned)g_vbuf_offset);
    return 0;
}

static void set_viewport(CellGcmContextData *ctx, uint32_t w, uint32_t h)
{
    float scale[4]  = { (float)w * 0.5f, (float)h * -0.5f, 0.5f, 0.0f };
    float offset[4] = { (float)w * 0.5f, (float)h *  0.5f, 0.5f, 0.0f };
    cellGcmSetViewport(ctx, 0, 0, w, h, 0.0f, 1.0f, scale, offset);
    cellGcmSetScissor(ctx, 0, 0, w, h);
}

static void set_common_state(CellGcmContextData *ctx)
{
    cellGcmSetDepthTestEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetDepthMask(ctx, CELL_GCM_FALSE);
    cellGcmSetBlendEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetCullFaceEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetFrontPolygonMode(ctx, CELL_GCM_POLYGON_MODE_FILL);
}

static void draw_tri(CellGcmContextData *ctx, CGprogram fp, uint32_t fp_off)
{
    cellGcmSetVertexProgram(ctx, g_vp, g_vp_ucode);
    cellGcmSetFragmentProgram(ctx, fp, fp_off);
    cellGcmSetVertexDataArray(ctx, g_vp_pos_index, 0, sizeof(kr_vert_t), 2, CELL_GCM_VERTEX_F, CELL_GCM_LOCATION_LOCAL, g_vbuf_offset);
    cellGcmSetDrawArrays(ctx, CELL_GCM_PRIMITIVE_TRIANGLES, 0, 3);
}

void klein_rsx_prepass_kick(const klein_params_t *p, uint32_t pre_io, uint32_t pre_w, uint32_t pre_h, uint32_t iters, float cone_k, float margin)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    int v = (iters <= 8u) ? 0 : 1;
    CGprogram fp = g_fp[1 + v];
    uint32_t fp_off = g_fp_offset[1 + v];

    if (!g_ok) return;

    {
        CellGcmSurface sf;
        memset(&sf, 0, sizeof(sf));
        sf.type             = CELL_GCM_SURFACE_PITCH;
        sf.antialias        = CELL_GCM_SURFACE_CENTER_1;
        sf.colorFormat      = CELL_GCM_SURFACE_A8R8G8B8;
        sf.colorTarget      = CELL_GCM_SURFACE_TARGET_0;
        sf.colorLocation[0] = CELL_GCM_LOCATION_MAIN;
        sf.colorOffset[0]   = pre_io;
        sf.colorPitch[0]    = pre_w * 4u;
        sf.colorLocation[1] = CELL_GCM_LOCATION_LOCAL;
        sf.colorOffset[1]   = 0;
        sf.colorPitch[1]    = 64;
        sf.colorLocation[2] = CELL_GCM_LOCATION_LOCAL;
        sf.colorOffset[2]   = 0;
        sf.colorPitch[2]    = 64;
        sf.colorLocation[3] = CELL_GCM_LOCATION_LOCAL;
        sf.colorOffset[3]   = 0;
        sf.colorPitch[3]    = 64;
        sf.depthFormat      = CELL_GCM_SURFACE_Z24S8;
        sf.depthLocation    = CELL_GCM_LOCATION_LOCAL;
        sf.depthOffset      = gcm_scanout_depth_offset();
        sf.depthPitch       = screen_width * 4u;
        sf.width            = pre_w;
        sf.height           = pre_h;
        sf.x                = 0;
        sf.y                = 0;
        cellGcmSetSurface(ctx, &sf);
    }

    set_viewport(ctx, pre_w, pre_h);
    set_common_state(ctx);
    cellGcmSetColorMask(ctx, CELL_GCM_COLOR_MASK_R | CELL_GCM_COLOR_MASK_G | CELL_GCM_COLOR_MASK_B | CELL_GCM_COLOR_MASK_A);
    cellGcmSetClearColor(ctx, 0xff102040u);
    cellGcmSetClearSurface(ctx, CELL_GCM_CLEAR_R | CELL_GCM_CLEAR_G | CELL_GCM_CLEAR_B | CELL_GCM_CLEAR_A);

    {
        float campos[4]  = { p->cam_pos[0],   p->cam_pos[1],   p->cam_pos[2],   0.0f };
        float camfwd[4]  = { p->cam_fwd[0],   p->cam_fwd[1],   p->cam_fwd[2],   0.0f };
        float camright[4]= { p->cam_right[0], p->cam_right[1], p->cam_right[2], 0.0f };
        float camup[4]   = { p->cam_up[0],    p->cam_up[1],    p->cam_up[2],    0.0f };
        float deparam[4] = { p->csize[0], p->csize[1], p->csize[2], p->size };
        float mparam[4]  = { p->pz_par, p->dist_mult, cone_k, margin };
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_campos[v],   campos,   fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_camfwd[v],   camfwd,   fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_camright[v], camright, fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_camup[v],    camup,    fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_deparam[v],  deparam,  fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, g_pre_mparam[v],   mparam,   fp_off);
        cellGcmSetUpdateFragmentProgramParameter(ctx, fp_off);
    }

    draw_tri(ctx, fp, fp_off);
    set_render_target();

    g_label_seq++;
    cellGcmSetWriteBackEndLabel(ctx, KLEIN_RSX_LABEL, g_label_seq);
    cellGcmFlush(ctx);
}

int klein_rsx_prepass_ready(void)
{
    volatile uint32_t *label = cellGcmGetLabelAddress(KLEIN_RSX_LABEL);
    uint32_t spin = 0;
    if (!g_ok || g_label_seq == 0) return 0;
    while (*label != g_label_seq) {
        if (++spin > 200000000u) {
            printf("[klein_rsx] prepass label timeout (seq %u, label %u)\n", (unsigned)g_label_seq, (unsigned)*label);
            return 0;
        }
    }
    return 1;
}

static void bind_texture(CellGcmContextData *ctx, int unit, uint32_t io, uint32_t w, uint32_t h, uint32_t pitch, uint32_t fmt, uint8_t filter)
{
    CellGcmTexture tex;
    memset(&tex, 0, sizeof(tex));
    tex.format    = (uint8_t)(fmt | CELL_GCM_TEXTURE_LN | CELL_GCM_TEXTURE_NR);
    tex.mipmap    = 1;
    tex.dimension = CELL_GCM_TEXTURE_DIMENSION_2;
    tex.cubemap   = CELL_GCM_FALSE;
    tex.remap     = CELL_GCM_TEXTURE_REMAP_REMAP << 14 |
                    CELL_GCM_TEXTURE_REMAP_REMAP << 12 |
                    CELL_GCM_TEXTURE_REMAP_REMAP << 10 |
                    CELL_GCM_TEXTURE_REMAP_REMAP << 8 |
                    CELL_GCM_TEXTURE_REMAP_FROM_B << 6 |
                    CELL_GCM_TEXTURE_REMAP_FROM_G << 4 |
                    CELL_GCM_TEXTURE_REMAP_FROM_R << 2 |
                    CELL_GCM_TEXTURE_REMAP_FROM_A;
    tex.width     = (uint16_t)w;
    tex.height    = (uint16_t)h;
    tex.depth     = 1;
    tex.pitch     = pitch;
    tex.location  = CELL_GCM_LOCATION_MAIN;
    tex.offset    = io;
    cellGcmSetTexture(ctx, (uint8_t)unit, &tex);
    cellGcmSetTextureControl(ctx, (uint8_t)unit, CELL_GCM_TRUE, 0, 12 << 8, CELL_GCM_TEXTURE_MAX_ANISO_1);
    cellGcmSetTextureFilter(ctx, (uint8_t)unit, 0, filter, filter, CELL_GCM_TEXTURE_CONVOLUTION_QUINCUNX);
    cellGcmSetTextureAddress(ctx, (uint8_t)unit, CELL_GCM_TEXTURE_CLAMP_TO_EDGE, CELL_GCM_TEXTURE_CLAMP_TO_EDGE, CELL_GCM_TEXTURE_CLAMP_TO_EDGE, CELL_GCM_TEXTURE_UNSIGNED_REMAP_NORMAL, CELL_GCM_TEXTURE_ZFUNC_NEVER, 0);
}


void klein_rsx_post(uint32_t color_io, uint32_t depth_io, uint32_t src_w, uint32_t src_h, float focus, float strength, int dof_on)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;

    if (!g_ok) return;

    set_viewport(ctx, screen_width, screen_height);
    set_common_state(ctx);

    bind_texture(ctx, 0, color_io, src_w, src_h, src_w * 4u, CELL_GCM_TEXTURE_A8R8G8B8, CELL_GCM_TEXTURE_LINEAR);
    bind_texture(ctx, 1, depth_io, src_w, src_h, src_w * 4u, CELL_GCM_TEXTURE_X32_FLOAT, CELL_GCM_TEXTURE_NEAREST);

    {
        float texel[4] = { 1.0f / (float)src_w, 1.0f / (float)src_h, (float)src_w, (float)src_h };
        float dof[4]   = { focus, strength, dof_on ? 1.0f : 0.0f, 6.0f };
        cellGcmSetFragmentProgramParameter(ctx, g_fp[0], g_post_texel, texel, g_fp_offset[0]);
        cellGcmSetFragmentProgramParameter(ctx, g_fp[0], g_post_dof,   dof,   g_fp_offset[0]);
        cellGcmSetUpdateFragmentProgramParameter(ctx, g_fp_offset[0]);
    }

    draw_tri(ctx, g_fp[0], g_fp_offset[0]);
}
