#ifndef CELLMARK_AUTOBENCH_H
#define CELLMARK_AUTOBENCH_H

#include <stdint.h>

void autobench_init(void);
int  autobench_active(void);
int  autobench_tick(uint64_t tb_freq);

#endif /* CELLMARK_AUTOBENCH_H */
