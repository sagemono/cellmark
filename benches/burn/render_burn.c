#include <stdio.h>

#include <cell/dbgfont.h>

#include "stress_common.h"
#include "gcm.h"
#include "cellmark.h"
#include "burn_benchmark.h"
#include "sysmon.h"
#include "render.h"
#include "cellmark_version.h"

static void bar(char *buf, size_t bufsz, float frac)
{
    const int width = 20;
    int filled, i;
    int pos = 0;
    if (frac < 0.0f) frac = 0.0f;
    filled = (int)(frac * (float)width + 0.5f);
    if (filled > width) filled = width;
    if (pos < (int)bufsz - 1) buf[pos++] = '[';
    for (i = 0; i < width && pos < (int)bufsz - 2; i++)
        buf[pos++] = (i < filled) ? '#' : '.';
    if (pos < (int)bufsz - 1) buf[pos++] = ']';
    buf[pos] = '\0';
}

void render_burn_stats(double elapsed)
{
    const burn_results_summary_t *r = burn_get_results();
    float tb_clock = (float)((double)tb_frequency * 40.0 / 1.0e9);
    int   hours, mins, secs_i;
    char  buf[256];
    char  bar_buf[64];

    (void)elapsed;

    hours  = (int)r->elapsed_sec / 3600;
    mins   = ((int)r->elapsed_sec % 3600) / 60;
    secs_i = (int)r->elapsed_sec % 60;

    cellDbgFontConsoleClear(dbg_console);
    cellDbgFontConsolePrintf(dbg_console, CELLMARK_BANNER "\n");

    snprintf(buf, sizeof(buf), "BURN-IN | %.2f GHz | running %02d:%02d:%02d | %s", tb_clock, hours, mins, secs_i, sysmon_get_status_string());
    cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);

    if (r->last_err_code != 0) {
        cellDbgFontConsolePrintf(dbg_console, "FAIL step=%d code=0x%08x\n", r->last_err_step, (unsigned)r->last_err_code);
        cellDbgFontConsolePrintf(dbg_console, "\nL2/R2:page TRI:log[%s] | SEL+START:exit\n", log_enabled ? "ON" : "off");
        return;
    }

    cellDbgFontConsolePrintf(dbg_console, "inferno: every measured unit at once\n");
    cellDbgFontConsolePrintf(dbg_console, "  6 SPEs : dual-issue FMA + XDR getput + ring-pair getput + atomics\n");
    cellDbgFontConsolePrintf(dbg_console, "  PPE TH0: 20-chain VMX + dcbz/stvx store bursts   TH1: FPU chains\n\n");

    if (!r->running) {
        cellDbgFontConsolePrintf(dbg_console, "(starting...)\n");
        cellDbgFontConsolePrintf(dbg_console, "\nL2/R2:page TRI:log[%s] | SEL+START:exit\n", log_enabled ? "ON" : "off");
        return;
    }

    bar(bar_buf, sizeof(bar_buf), r->spe_compute_util);
    snprintf(buf, sizeof(buf), "SPE compute: %6.1f GFLOPS  %s %5.1f%%  (solo 153.6)", r->spe_compute_gflops, bar_buf, r->spe_compute_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    bar(bar_buf, sizeof(bar_buf), r->xdr_util);
    snprintf(buf, sizeof(buf), "XDR DMA:     %6.2f GB/s    %s %5.1f%%  (solo 22.9)", r->xdr_gbps, bar_buf, r->xdr_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    bar(bar_buf, sizeof(bar_buf), r->eib_util);
    snprintf(buf, sizeof(buf), "EIB LS-pair: %6.1f GB/s    %s %5.1f%%  (solo 92, 4 SPEs)", r->eib_gbps, bar_buf, r->eib_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    bar(bar_buf, sizeof(bar_buf), r->ppe_vmx_util);
    snprintf(buf, sizeof(buf), "PPE VMX:     %6.2f GFLOPS  %s %5.1f%%  (solo 23.5)", r->ppe_vmx_gflops, bar_buf, r->ppe_vmx_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    bar(bar_buf, sizeof(bar_buf), r->ppe_st_util);
    snprintf(buf, sizeof(buf), "PPE store:   %6.2f GB/s    %s %5.1f%%  (solo 5.0 miss-path)", r->ppe_st_gbps, bar_buf, r->ppe_st_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    bar(bar_buf, sizeof(bar_buf), r->ppe_fpu_util);
    snprintf(buf, sizeof(buf), "PPE TH1 FPU: %6.2f GFLOPS  %s %5.1f%%  (solo 5.4)", r->ppe_fpu_gflops, bar_buf, r->ppe_fpu_util * 100.0f);
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    snprintf(buf, sizeof(buf), "Atomics:     %6.2f Mops   (solo FFA 5.33; not scored)", r->atomic_mops);
    cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);

    {
        float frac = r->saturation_score / 100.0f;
        bar(bar_buf, sizeof(bar_buf), frac);
        snprintf(buf, sizeof(buf), "Saturation:  %6.1f       %s  (geomean of 6 utilisations)", r->saturation_score, bar_buf);
        cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);
    }

    cellDbgFontConsolePrintf(dbg_console, "\nL2/R2:page TRI:log[%s] | SEL+START:exit\n", log_enabled ? "ON" : "off");
}