#include <stdio.h>

#include <cell/dbgfont.h>

#include "stress_common.h"
#include "gcm.h"
#include "cellmark.h"
#include "dma_benchmark.h"
#include "sysmon.h"
#include "render.h"
#include "cellmark_version.h"

// xdr dram bus ceiling, single channel. agg ceiling for the 6-SPE batch
#define XDR_PEAK_GBPS   25.6f

// distinct banks a fixed stride walks
// 16 / gcd(stride/128, 16)
static uint32_t gcd_u32(uint32_t a, uint32_t b)
{
    while (b) { uint32_t t = a % b; a = b; b = t; }
    return a ? a : 1u;
}

void render_dma_stats(double elapsed)
{
    const dma_results_summary_t *r = dma_get_results();
    float tb_clock = (float)((double)tb_frequency * 40.0 / 1.0e9);
    int   hours, mins, secs_i;
    char  buf[256];
    int   i;
    static const char *bench_names[DMA_BENCH_COUNT] = {
        "GET (XDR -> LS)",
        "PUT (LS -> XDR)",
        "Size sweep (256 B .. 16 KB)",
        "Saturation (get/put/both vs SPE count)",
        "Working set (MFC TLB reach, 6 SPEs)",
        "Page size (64K vs 1M backing, 6 SPEs)",
        "Stride (XDR bank conflict, 128 B DMAs)"
    };
    static const char *sat_dir_names[DMA_SAT_DIRS] = { "Get", "Put", "Get+Put" };

    hours  = (int)elapsed / 3600;
    mins   = ((int)elapsed % 3600) / 60;
    secs_i = (int)elapsed % 60;

    cellDbgFontConsoleClear(dbg_console);
    cellDbgFontConsolePrintf(dbg_console, CELLMARK_BANNER "\n");

    snprintf(buf, sizeof(buf), "Cell DMA BW | %.2f GHz | %02d:%02d:%02d | %s", tb_clock, hours, mins, secs_i, sysmon_get_status_string());
    cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);

    if (r->get_runs > 0) {
        float gbps = r->get_mbps / 1000.0f;
        snprintf(buf, sizeof(buf), "GET (XDR -> LS):  %6.2f GB/s  (%.1f%% of %.1f GB/s)  runs=%u", gbps, gbps / XDR_PEAK_GBPS * 100.0f, XDR_PEAK_GBPS, r->get_runs);
    } else {
        snprintf(buf, sizeof(buf), "GET (XDR -> LS):  ---");
    }
    cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);

    if (r->put_runs > 0) {
        float gbps = r->put_mbps / 1000.0f;
        snprintf(buf, sizeof(buf), "PUT (LS -> XDR):  %6.2f GB/s  (%.1f%% of %.1f GB/s)  runs=%u", gbps, gbps / XDR_PEAK_GBPS * 100.0f, XDR_PEAK_GBPS, r->put_runs);
    } else {
        snprintf(buf, sizeof(buf), "PUT (LS -> XDR):  ---");
    }
    cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);

    cellDbgFontConsolePrintf(dbg_console, "  6 SPEs * 1 MB XDR slice  /  16 KB MFC chunks, 8-deep ring per SPE\n");
    cellDbgFontConsolePrintf(dbg_console, "  256 MB transferred per SPE per batch\n\n");

    {
        const dma_sweep_summary_t *sw = dma_get_sweep_summary();
        int any = 0;
        for (i = 0; i < DMA_SWEEP_COUNT; i++) if (sw->runs[i]) { any = 1; break; }
        if (any) {
            cellDbgFontConsolePrintf(dbg_console, "  GET chunk-size sweep:\n");
            cellDbgFontConsolePrintf(dbg_console, "    chunk    GB/s   %%XDR  runs\n");
            for (i = 0; i < DMA_SWEEP_COUNT; i++) {
                uint32_t cs = dma_sweep_chunk_sizes[i];
                char     cs_label[16];
                if (cs < 1024u) snprintf(cs_label, sizeof(cs_label), "%4u B", (unsigned)cs);
                else            snprintf(cs_label, sizeof(cs_label), "%4u KB", (unsigned)(cs / 1024u));

                if (sw->runs[i] > 0) {
                    float gbps = sw->mbps[i] / 1000.0f;
                    snprintf(buf, sizeof(buf), "    %-6s %6.2f  %4.0f%%  %u%s", cs_label, gbps, gbps / XDR_PEAK_GBPS * 100.0f, sw->runs[i], i == sw->active_idx && current_dma_bench == DMA_BENCH_SIZESWEEP ? "  <-" : "");
                } else {
                    snprintf(buf, sizeof(buf), "    %-6s   ---     ---  -%s", cs_label, i == sw->active_idx && current_dma_bench == DMA_BENCH_SIZESWEEP ? "  <-" : "");
                }
                cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
            }
            cellDbgFontConsolePrintf(dbg_console, "\n");
        }
    }
    {
        const dma_sat_summary_t *sa = dma_get_sat_summary();
        int any = 0, d, n;
        for (d = 0; d < DMA_SAT_DIRS && !any; d++)
            for (n = 0; n < DMA_SAT_MAX_SPES; n++) if (sa->runs[d][n]) { any = 1; break; }
        if (any) {
            cellDbgFontConsolePrintf(dbg_console, "  Saturation, 16 KB, no completion wait, SPE-timed:\n");
            cellDbgFontConsolePrintf(dbg_console, "    SPEs      Get      Put  Get+Put\n");
            for (n = 0; n < DMA_SAT_MAX_SPES; n++) {
                int pos = snprintf(buf, sizeof(buf), "    %4d", n + 1);
                for (d = 0; d < DMA_SAT_DIRS; d++) {
                    if (sa->runs[d][n] > 0)
                        pos += snprintf(buf + pos, sizeof(buf) - pos, " %8.2f", sa->mbps[d][n] / 1000.0f);
                    else
                        pos += snprintf(buf + pos, sizeof(buf) - pos, "      ---");
                }
                if (n == sa->active_spes && current_dma_bench == DMA_BENCH_SATURATE)
                    snprintf(buf + pos, sizeof(buf) - pos, "  <- %s", sat_dir_names[sa->active_dir]);
                cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
            }
            cellDbgFontConsolePrintf(dbg_console, "\n");
        }
    }
    if (current_dma_bench == DMA_BENCH_WSET) {
        const dma_wset_summary_t *w = dma_get_wset_summary();
        cellDbgFontConsolePrintf(dbg_console, "  Per-SPE working set, 6 SPEs (TLB reach = 256 entries * 64K = 16 MB):\n");
        cellDbgFontConsolePrintf(dbg_console, "    window      Get      Put\n");
        for (i = 0; i < DMA_WSET_COUNT; i++) {
            uint32_t wb = dma_wset_windows[i];
            char     wl[16];
            if (wb < 1024u * 1024u) snprintf(wl, sizeof(wl), "%3u KB", (unsigned)(wb / 1024u));
            else
                snprintf(wl, sizeof(wl), "%3u MB", (unsigned)(wb / (1024u * 1024u)));
            if (w->runs[i] > 0)
                snprintf(buf, sizeof(buf), "    %-6s %8.2f %8.2f%s", wl, w->get_mbps[i] / 1000.0f, w->put_mbps[i] / 1000.0f, i == w->active_idx ? "  <-" : "");
            else
                snprintf(buf, sizeof(buf), "    %-6s      ---      ---%s", wl, i == w->active_idx ? "  <-" : "");
            cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
        }
        cellDbgFontConsolePrintf(dbg_console, "\n");
    }
    if (current_dma_bench == DMA_BENCH_PGSZ) {
        const dma_pgsz_summary_t *pg = dma_get_pgsz_summary();
        cellDbgFontConsolePrintf(dbg_console, "  8 MB region, 1 MB window/SPE, 16 KB DMAs, 6 SPEs:\n");
        if (pg->runs > 0) {
            snprintf(buf, sizeof(buf), "    64K pages:  get %6.2f  put %6.2f  GB/s", pg->get64k / 1000.0f, pg->put64k / 1000.0f);
            cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
            snprintf(buf, sizeof(buf), "    1M  pages:  get %6.2f  put %6.2f  GB/s", pg->get1m / 1000.0f, pg->put1m / 1000.0f);
            cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
            snprintf(buf, sizeof(buf), "    1M/64K:         %6.3fx      %6.3fx   runs=%u",
                     pg->get64k > 0.0f ? pg->get1m / pg->get64k : 0.0f,
                     pg->put64k > 0.0f ? pg->put1m / pg->put64k : 0.0f, pg->runs);
            cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
        } else {
            cellDbgFontConsolePrintf(dbg_console, "    ---\n");
        }
        cellDbgFontConsolePrintf(dbg_console, "\n");
    }
    if (current_dma_bench == DMA_BENCH_STRIDE) {
        const dma_stride_summary_t *sd = dma_get_stride_summary();
        cellDbgFontConsolePrintf(dbg_console, "  128 B DMAs, 6 SPEs. bank = (addr/128) %% 16:\n");
        cellDbgFontConsolePrintf(dbg_console, "    stride  banks      Get      Put\n");
        for (i = 0; i < DMA_STRIDE_COUNT; i++) {
            uint32_t st = dma_stride_values[i];
            uint32_t nb = 16u / gcd_u32(st / 128u, 16u);
            int pos = snprintf(buf, sizeof(buf), "    %5u B %5u", (unsigned)st, (unsigned)nb);
            if (sd->runs[i] > 0)
                pos += snprintf(buf + pos, sizeof(buf) - pos, " %8.2f %8.2f", sd->get_mbps[i] / 1000.0f, sd->put_mbps[i] / 1000.0f);
            else
                pos += snprintf(buf + pos, sizeof(buf) - pos, "      ---      ---");
            if (i == sd->active_idx) snprintf(buf + pos, sizeof(buf) - pos, "  <-");
            cellDbgFontConsolePrintf(dbg_console, "%s\n", buf);
        }
        cellDbgFontConsolePrintf(dbg_console, "\n");
    }
    {
        pmu_summary_t s;
        const pmu_profile_t *pp = dma_get_pmu_profile();
        dma_get_pmu_summary(&s);
        if (s.ok && pp) {
            int j;
            int pos = snprintf(buf, sizeof(buf), "PMU SPE0 n=%d ~%llums", s.sample_count, (unsigned long long)(s.med_window_us / 1000));
            for (j = 0; j < pp->count && j < PMU_MAX_EVENTS && pos < (int)sizeof(buf); j++) {
                pos += snprintf(buf + pos, sizeof(buf) - pos, "  %s=%u", pp->events[j].label, s.med[j]);
            }
            cellDbgFontConsolePrintf(dbg_console, "%s\n\n", buf);
        }
    }

    for (i = 0; i < DMA_BENCH_COUNT; i++) {
        cellDbgFontConsolePrintf(dbg_console, "%s %s\n", i == current_dma_bench ? "->" : "  ", bench_names[i]);
    }

    cellDbgFontConsolePrintf(dbg_console, "\nL2/R2:page L1/R1:bench TRI:log[%s] | SEL+START:exit\n", log_enabled ? "ON" : "off");
}