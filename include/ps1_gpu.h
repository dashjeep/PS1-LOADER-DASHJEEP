#ifndef PS1_GPU_H
#define PS1_GPU_H

#include <stdint.h>

#define PS1_VRAM_WIDTH   1024
#define PS1_VRAM_HEIGHT  512

void ps1_gpu_init(void);
void ps1_gpu_write_gp0(uint32_t val);
void ps1_gpu_write_gp1(uint32_t val);
uint32_t ps1_gpu_read_gpuread(void);
uint32_t ps1_gpu_read_gpustat(void);
void ps1_gpu_vblank(void);

uint32_t ps1_gpu_get_gp0_count(void);
uint32_t ps1_gpu_get_gp1_count(void);
int ps1_gpu_is_display_disabled(void);
void ps1_gpu_blit_to_gs512x256(uint16_t *dst_512x256, int *out_w, int *out_h);

#endif
