#ifndef MANDELBROT_RSX_BENCHMARK_H
#define MANDELBROT_RSX_BENCHMARK_H

#include <stdint.h>

typedef struct {
    float    fps;
    float    ms_per_frame;
    uint32_t frames_rendered;
    uint32_t max_iter;
    double   center_re;
    double   center_im;
    double   zoom;
    uint32_t palette_id;
    float    hue_offset;
    uint32_t shader_variant;
    uint32_t autopilot;
    uint32_t static_view;
    int      disabled;
    int      last_err_code;
} mandel_rsx_summary_t;

#ifndef __SPU__
int  mandelbrot_rsx_init(uint64_t tb_freq);
void mandelbrot_rsx_start(void);
void mandelbrot_rsx_stop(void);
void mandelbrot_rsx_tick(uint64_t tb_freq);
void mandelbrot_rsx_render(double elapsed);
void mandelbrot_rsx_input(uint16_t btns1, uint16_t btns2);
void mandelbrot_rsx_cleanup(void);
void mandelbrot_rsx_set_autopilot(int on);
void mandelbrot_rsx_set_shader(uint32_t v);
const mandel_rsx_summary_t *mandelbrot_rsx_get_summary(void);
#endif

#endif /* MANDELBROT_RSX_BENCHMARK_H */