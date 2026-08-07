// parts of this benchmark are derrived of others' work, see LICENSE under this directory
// https://github.com/mschilder123/boxplorer2

#include <stdio.h>

#include <cell/dbgfont.h>

#include "cellmark.h"
#include "gcm.h"
#include "kleinian_benchmark.h"

extern uint32_t mandel_klein_io_offset(void);
extern uint32_t mandel_klein_render_w(void);
extern uint32_t mandel_klein_render_h(void);
extern uint32_t mandel_klein_row_bytes(void);
extern uint32_t klein_depth_io_offset(void);

static const char *quality_name(uint32_t q)
{
    switch (q) {
        case 0: return "fast";
        case 1: return "default";
        case 2: return "quality";
        default: return "?";
    }
}

void kleinian_render(double elapsed)
{
    const klein_summary_t *s = kleinian_get_summary();
    (void)elapsed;

    cellDbgFontConsoleClear(dbg_console);

    if (s->disabled) {
        cellDbgFontConsolePrintf(dbg_console, "kleinian: DISABLED\n");
        cellDbgFontConsolePrintf(dbg_console, "  err step %d code 0x%08x\n", s->last_err_step, (unsigned)s->last_err_code);
        return;
    }

    // the SPE tile lives in XDR
    
    // v2.5: an FXAA(+DoF) fragment pass samples it as a texture and writes the scanout at native res, replacing the NV3089 stretch blit (which stays as the fallback
    //
    // on a static view tick() skips the SPE batch but the XDR buffers still hold the last frame, so either path is valid every frame
    {
        uint32_t io = mandel_klein_io_offset();
        if (io != 0) {
            if (klein_rsx_shaders_ok())
                klein_rsx_post(io, klein_depth_io_offset(), mandel_klein_render_w(), mandel_klein_render_h(), s->focus, 8.0f, s->dof != 0u);
            else
                gcm_blit_main_to_screen_scaled(io, mandel_klein_row_bytes(), mandel_klein_render_w(), mandel_klein_render_h());
        }
    }

    kleinian_prepass_kick_next();

    if (s->frames_rendered == 0u) {
        cellDbgFontConsolePrintf(dbg_console, "kleinian (SPE raymarched 3D fractal)\n\n");
        cellDbgFontConsolePrintf(dbg_console, "  (warming up...)\n");
        return;
    }

    cellDbgFontConsolePrintf(dbg_console, "Kleinian RM:  %.1f fps   %.1f ms/frame   %.1f Mstep/s   %.1f MDE/s%s\n", s->fps, s->ms_per_frame, s->msteps_per_sec, s->mde_per_sec, s->static_view ? "   [STATIC]" : "");
    cellDbgFontConsolePrintf(dbg_console, "  render %ux%u (%s)   quality: %s   iters %u   max_steps %u   %s%s\n", (unsigned)s->render_w, (unsigned)s->render_h, klein_rsx_shaders_ok() ? "FXAA" : "upscaled", quality_name(s->quality), (unsigned)s->iters, (unsigned)s->max_steps, s->prepass ? "[PRE] " : "", s->dof ? "[DOF]" : "");
    cellDbgFontConsolePrintf(dbg_console, "  cam ( %+.3f , %+.3f , %+.3f )   hue %.2f   focus %.2f   frames %u\n", s->cam_x, s->cam_y, s->cam_z, s->hue, s->focus, (unsigned)s->frames_rendered);
    cellDbgFontConsolePrintf(dbg_console, "  L-stick move   R-stick look   X/O up/down   Square quality   D-LR hue   D-UP prepass   L3 dof   L1 reset\n");
}
