#include <stdio.h>

#include <cell/gcm.h>
#include <cell/dbgfont.h>

#include "cellmark.h"
#include "gcm.h"
#include "mandelbrot_rsx_benchmark.h"

extern CGprogram   mandel_rsx_vp(void);
extern CGprogram   mandel_rsx_fp(void);
extern void       *mandel_rsx_vp_ucode(void);
extern uint32_t    mandel_rsx_fp_offset(void);
extern uint32_t    mandel_rsx_vbuf_offset(void);
extern uint32_t    mandel_rsx_vp_pos_index(void);
extern CGparameter mandel_rsx_p_center(void);
extern CGparameter mandel_rsx_p_halfSize(void);
extern CGparameter mandel_rsx_p_palPhases(void);
extern CGparameter mandel_rsx_p_palAmps(void);
extern void        mandel_rsx_get_uniforms(float *center, float *halfSize, float palPhases[4], float palAmps[4]);
extern const char *mandel_rsx_palette_name(uint32_t id);

typedef struct __attribute__((aligned(16))) { float x, y; } mandel_vert_t;

void mandelbrot_rsx_render(double elapsed)
{
    const mandel_rsx_summary_t *s = mandelbrot_rsx_get_summary();
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    (void)elapsed;

    cellDbgFontConsoleClear(dbg_console);

    if (s->disabled) {
        cellDbgFontConsolePrintf(dbg_console, "mandelbrot_rsx: DISABLED\n");
        cellDbgFontConsolePrintf(dbg_console, "  err 0x%08x\n", (unsigned)s->last_err_code);
        return;
    }

    if (s->static_view) {
        gcm_copy_prev_frame_to_current();
        goto hud;
    }

    {
        float scale[4]  = {(float)screen_width  * 0.5f, (float)screen_height * -0.5f, 0.5f, 0.0f};
        float offset[4] = {(float)screen_width  * 0.5f, (float)screen_height * 0.5f, 0.5f, 0.0f};
        cellGcmSetViewport(ctx, 0, 0, screen_width, screen_height, 0.0f, 1.0f, scale, offset);
        cellGcmSetScissor(ctx, 0, 0, screen_width, screen_height);
    }
    cellGcmSetDepthTestEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetDepthMask(ctx, CELL_GCM_FALSE);
    cellGcmSetBlendEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetCullFaceEnable(ctx, CELL_GCM_FALSE);
    cellGcmSetFrontPolygonMode(ctx, CELL_GCM_POLYGON_MODE_FILL);

    {
        float center[2], halfSize[2];
        float palPhases[4], palAmps[4];
        CGprogram fp = mandel_rsx_fp();
        uint32_t  fp_off = mandel_rsx_fp_offset();

        mandel_rsx_get_uniforms(center, halfSize, palPhases, palAmps);

        cellGcmSetFragmentProgramParameter(ctx, fp, mandel_rsx_p_center(),    center,    fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, mandel_rsx_p_halfSize(),  halfSize,  fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, mandel_rsx_p_palPhases(), palPhases, fp_off);
        cellGcmSetFragmentProgramParameter(ctx, fp, mandel_rsx_p_palAmps(),   palAmps,   fp_off);
        cellGcmSetUpdateFragmentProgramParameter(ctx, fp_off);
    }

    {
        CGprogram vp = mandel_rsx_vp();
        CGprogram fp = mandel_rsx_fp();

        cellGcmSetVertexProgram(ctx, vp, mandel_rsx_vp_ucode());
        cellGcmSetFragmentProgram(ctx, fp, mandel_rsx_fp_offset());

        cellGcmSetVertexDataArray(ctx, mandel_rsx_vp_pos_index(), 0, sizeof(mandel_vert_t), 2, CELL_GCM_VERTEX_F, CELL_GCM_LOCATION_LOCAL, mandel_rsx_vbuf_offset());

        cellGcmSetDrawArrays(ctx, CELL_GCM_PRIMITIVE_TRIANGLES, 0, 3);
    }

hud:
    if (s->frames_rendered == 0u) {
        cellDbgFontConsolePrintf(dbg_console, "mandelbrot (RSX fragment shader)\n\n");
        cellDbgFontConsolePrintf(dbg_console, "  (warming up...)\n");
        return;
    }

    cellDbgFontConsolePrintf(dbg_console, "Mandelbrot RSX:  %.1f fps   %.2f ms/frame   %s%s%s\n", s->fps, s->ms_per_frame, s->shader_variant ? "[FIXED-ITER]" : "[EARLY-OUT]", s->autopilot ? " [AUTO]" : "", s->static_view ? " [STATIC]" : "");
    cellDbgFontConsolePrintf(dbg_console, "  center  ( %+.6f , %+.6f )   zoom %.3e   max_iter %u   frames %u\n", s->center_re, s->center_im, s->zoom, (unsigned)s->max_iter, (unsigned)s->frames_rendered);
    cellDbgFontConsolePrintf(dbg_console, "  palette: %s  hue: %.2f\n", mandel_rsx_palette_name(s->palette_id), s->hue_offset);
    cellDbgFontConsolePrintf(dbg_console, "  L-stick pan   R-stick Y zoom   X/O zoom   D-LR palette   D-UD hue   Square iter   L1 reset\n");
}