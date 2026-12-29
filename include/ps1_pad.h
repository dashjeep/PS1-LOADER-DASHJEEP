#ifndef PS1_PAD_H
#define PS1_PAD_H

#include <stdint.h>

void ps1_pad_init(void);
void ps1_pad_set_buttons(uint16_t pressed_mask);
void ps1_pad_tick(uint32_t cycles);

uint8_t  ps1_pad_read8(uint32_t addr);
uint16_t ps1_pad_read16(uint32_t addr);
uint32_t ps1_pad_read32(uint32_t addr);

void ps1_pad_write8(uint32_t addr, uint8_t val);
void ps1_pad_write16(uint32_t addr, uint16_t val);
void ps1_pad_write32(uint32_t addr, uint32_t val);

#endif
