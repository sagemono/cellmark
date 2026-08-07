#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <cell/gcm.h>
#include <cell/dbgfont.h>
#include <sysutil/sysutil_sysparam.h>

#include "gcm.h"

#define GCM_HOST_SIZE   (1 * 1024 * 1024)
#define GCM_CB_SIZE     (0x10000)
#define FRAME_COUNT     2

uint32_t screen_width;
uint32_t screen_height;
void    *local_heap_ptr;
CellDbgFontConsoleId dbg_console;

static uint32_t color_pitch;
static uint32_t color_offset[FRAME_COUNT];
static uint32_t depth_offset;
static uint32_t frame_index = 0;

int init_display(void)
{
    CellVideoOutState      video_state;
    CellVideoOutResolution video_res;
    CellGcmConfig          gcm_config;
    void    *host_addr;
    void    *local_heap;
    uint32_t color_size;
    int i;

    cellVideoOutGetState(CELL_VIDEO_OUT_PRIMARY, 0, &video_state);
    cellVideoOutGetResolution(video_state.displayMode.resolutionId, &video_res);
    screen_width  = video_res.width;
    screen_height = video_res.height;
    color_pitch   = screen_width * 4;

    host_addr = memalign(1024 * 1024, GCM_HOST_SIZE);
    if (!host_addr)
        return -1;
    if (cellGcmInit(GCM_CB_SIZE, GCM_HOST_SIZE, host_addr) != CELL_OK)
        return -1;

    cellGcmGetConfiguration(&gcm_config);
    local_heap = gcm_config.localAddress;

    color_size = color_pitch * screen_height;
    for (i = 0; i < FRAME_COUNT; i++) {
        cellGcmAddressToOffset(local_heap, &color_offset[i]);
        cellGcmSetDisplayBuffer(i, color_offset[i], color_pitch, screen_width, screen_height);
        local_heap = (void *)((uintptr_t)local_heap + color_size);
    }

    cellGcmAddressToOffset(local_heap, &depth_offset);
    local_heap = (void *)((uintptr_t)local_heap + color_size);

    local_heap_ptr = local_heap;

    CellVideoOutConfiguration vconfig;
    memset(&vconfig, 0, sizeof(vconfig));
    vconfig.resolutionId = video_state.displayMode.resolutionId;
    vconfig.format = CELL_VIDEO_OUT_BUFFER_COLOR_FORMAT_X8R8G8B8;
    vconfig.pitch  = color_pitch;
    cellVideoOutConfigure(CELL_VIDEO_OUT_PRIMARY, &vconfig, NULL, 0);

    cellGcmSetFlipMode(CELL_GCM_DISPLAY_VSYNC);

    return 0;
}

void set_render_target(void)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    CellGcmSurface sf;
    memset(&sf, 0, sizeof(sf));

    sf.type             = CELL_GCM_SURFACE_PITCH;
    sf.antialias        = CELL_GCM_SURFACE_CENTER_1;
    sf.colorFormat      = CELL_GCM_SURFACE_A8R8G8B8;
    sf.colorTarget      = CELL_GCM_SURFACE_TARGET_0;
    sf.colorLocation[0] = CELL_GCM_LOCATION_LOCAL;
    sf.colorOffset[0]   = color_offset[frame_index];
    sf.colorPitch[0]    = color_pitch;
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
    sf.depthOffset      = depth_offset;
    sf.depthPitch       = color_pitch;
    sf.width            = screen_width;
    sf.height           = screen_height;
    sf.x                = 0;
    sf.y                = 0;

    cellGcmSetSurface(ctx, &sf);
}

int init_dbgfont(void *local_addr, uint32_t *local_used)
{
    CellDbgFontConfigGcm     cfg;
    CellDbgFontConsoleConfig con_cfg;
    int ret;

    uint32_t max_chars   = 90 * 48;
    uint32_t frag_size   = CELL_DBGFONT_FRAGMENT_SIZE;
    uint32_t tex_size    = CELL_DBGFONT_TEXTURE_SIZE;
    uint32_t vertex_size = max_chars * CELL_DBGFONT_VERTEX_SIZE;
    uint32_t local_size  = frag_size + tex_size + vertex_size;

    printf("dbgfont: local addr=%p size=%u (frag=%u tex=%u vtx=%u)\n", local_addr, local_size, frag_size, tex_size, vertex_size);

    memset(&cfg, 0, sizeof(CellDbgFontConfigGcm));
    cfg.localBufAddr = (uint32_t)(uintptr_t)local_addr;
    cfg.localBufSize = local_size;
    cfg.mainBufAddr  = 0;
    cfg.mainBufSize  = 0;
    cfg.screenWidth  = screen_width;
    cfg.screenHeight = screen_height;
    cfg.option       = CELL_DBGFONT_VERTEX_LOCAL | CELL_DBGFONT_TEXTURE_LOCAL | CELL_DBGFONT_SYNC_ON | CELL_DBGFONT_VIEWPORT_ON | CELL_DBGFONT_MINFILTER_LINEAR;

    ret = cellDbgFontInitGcm(&cfg);
    if (ret != CELL_OK) {
        printf("dbgfont: cellDbgFontInitGcm failed: 0x%x\n", ret);
        return ret;
    }
    printf("dbgfont: init ok\n");

    *local_used = local_size;

    memset(&con_cfg, 0, sizeof(con_cfg));
    con_cfg.posLeft   = 0.02f;
    con_cfg.posTop    = 0.02f;
    con_cfg.cnsWidth  = 90;
    con_cfg.cnsHeight = 48;
    con_cfg.scale     = 0.50f;
    con_cfg.color     = 0xffffffff;

    dbg_console = cellDbgFontConsoleOpen(&con_cfg);
    printf("dbgfont: consoleOpen returned %d\n", (int)dbg_console);
    if (dbg_console < 0)
        return dbg_console;

    printf("dbgfont: all ok, console id=%d\n", (int)dbg_console);
    return 0;
}

uint32_t gcm_map_main_buffer(void *addr, uint32_t size)
{
    uint32_t io_offset = 0;
    int ret = cellGcmMapMainMemory(addr, size, &io_offset);
    if (ret != CELL_OK) {
        printf("gcm: cellGcmMapMainMemory(%p, %u) failed: 0x%x\n", addr, (unsigned)size, (unsigned)ret);
        return 0;
    }
    printf("gcm: mapped %u KB at %p -> io_offset 0x%08x\n", (unsigned)(size / 1024), addr, (unsigned)io_offset);
    return io_offset;
}

int gcm_unmap_main_buffer(uint32_t io_offset)
{
    int ret = cellGcmUnmapIoAddress(io_offset);
    if (ret != CELL_OK) {
        printf("gcm: cellGcmUnmapIoAddress(0x%08x) failed: 0x%x\n", (unsigned)io_offset, (unsigned)ret);
    }
    return ret;
}

uint32_t gcm_scanout_depth_offset(void)
{
    return depth_offset;
}

void *gcm_local_heap_alloc(uint32_t size, uint32_t align)
{
    uintptr_t base    = (uintptr_t)local_heap_ptr;
    uintptr_t aligned = (base + (uintptr_t)align - 1) & ~((uintptr_t)align - 1);
    void *result = (void *)aligned;
    local_heap_ptr = (void *)(aligned + size);
    return result;
}

void gcm_blit_main_to_screen(uint32_t src_io_offset, uint32_t src_pitch, uint32_t src_w, uint32_t src_h)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    uint32_t w = (src_w < screen_width)  ? src_w : screen_width;
    uint32_t h = (src_h < screen_height) ? src_h : screen_height;

    cellGcmSetTransferImage(ctx, CELL_GCM_TRANSFER_MAIN_TO_LOCAL, color_offset[frame_index], color_pitch, 0, 0, src_io_offset, src_pitch, 0, 0, w, h, 4);
}

void gcm_blit_main_to_screen_scaled(uint32_t src_io_offset, uint32_t src_pitch, uint32_t src_w, uint32_t src_h)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    CellGcmTransferScale scale;
    CellGcmTransferSurface surf;

    memset(&scale, 0, sizeof(scale));
    scale.conversion = CELL_GCM_TRANSFER_CONVERSION_TRUNCATE;
    scale.format     = CELL_GCM_TRANSFER_SCALE_FORMAT_A8R8G8B8;
    scale.operation  = CELL_GCM_TRANSFER_OPERATION_SRCCOPY;
    scale.clipX      = 0;
    scale.clipY      = 0;
    scale.clipW      = (uint16_t)screen_width;
    scale.clipH      = (uint16_t)screen_height;
    scale.outX       = 0;
    scale.outY       = 0;
    scale.outW       = (uint16_t)screen_width;
    scale.outH       = (uint16_t)screen_height;
    // ratioX/Y = (src / dst) in fixed-point 
    // GetFixedSint32 hides the format
    scale.ratioX     = cellGcmGetFixedSint32((float)src_w / (float)screen_width);
    scale.ratioY     = cellGcmGetFixedSint32((float)src_h / (float)screen_height);
    scale.inW        = (uint16_t)src_w;
    scale.inH        = (uint16_t)src_h;
    scale.pitch      = (uint16_t)src_pitch;
    scale.origin     = CELL_GCM_TRANSFER_ORIGIN_CORNER;
    scale.interp     = CELL_GCM_TRANSFER_INTERPOLATOR_FOH;   /* bilinear */
    scale.offset     = src_io_offset;
    scale.inX        = 0;
    scale.inY        = 0;

    surf.format   = CELL_GCM_TRANSFER_SURFACE_FORMAT_A8R8G8B8;
    surf.pitch    = (uint16_t)color_pitch;
    surf._padding = 0;
    surf.offset   = color_offset[frame_index];

    cellGcmSetTransferScaleMode(ctx, CELL_GCM_TRANSFER_MAIN_TO_LOCAL, CELL_GCM_TRANSFER_SURFACE);
    cellGcmSetTransferScaleSurface(ctx, &scale, &surf);
}

void gcm_copy_prev_frame_to_current(void)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    uint32_t prev_idx = frame_index ^ 1u;
    cellGcmSetTransferImage(ctx, CELL_GCM_TRANSFER_LOCAL_TO_LOCAL, color_offset[frame_index], color_pitch, 0, 0, color_offset[prev_idx], color_pitch, 0, 0, screen_width, screen_height, 4);
}

void flip_frame(void)
{
    CellGcmContextData *ctx = gCellGcmCurrentContext;
    static int first_flip = 1;

    if (!first_flip)
        cellGcmSetWaitFlip(ctx);
    first_flip = 0;

    cellGcmSetFlip(ctx, frame_index);
    cellGcmFlush(ctx);
    cellGcmSetWaitFlip(ctx);

    frame_index ^= 1;
}