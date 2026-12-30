#ifndef PS1_BUS_H
#define PS1_BUS_H

#include <stdint.h>

#define PS1_RAM_SIZE       (2U * 1024U * 1024U)
#define PS1_BIOS_ROM_SIZE  (512U * 1024U)

extern uint32_t ps1_i_stat;
extern uint32_t ps1_i_mask;

void ps1_bus_init(const uint8_t *bios_512k);
void ps1_bus_tick(uint32_t cycles);
void ps1_bus_raise_irq(uint32_t bit);

uint8_t       *ps1_bus_get_ram(void);
const uint8_t *ps1_bus_get_bios(void);

uint8_t  ps1_bus_read8(uint32_t addr);
uint16_t ps1_bus_read16(uint32_t addr);
uint32_t ps1_bus_read32(uint32_t addr);

void ps1_bus_write8(uint32_t addr, uint8_t val);
void ps1_bus_write16(uint32_t addr, uint16_t val);
void ps1_bus_write32(uint32_t addr, uint32_t val);

static inline uint32_t ps1_bus_get_istat(void) {
    return ps1_i_stat;
}

static inline uint32_t ps1_bus_get_imask(void) {
    return ps1_i_mask;
}

static inline int ps1_bus_irq_pending(void) {
    return (ps1_i_stat & ps1_i_mask) != 0U;
}

uint8_t  ps1_bus_get_post(void);
uint32_t ps1_bus_get_dma_count(void);
void ps1_bus_tty_putc(char c);
const char *ps1_bus_get_tty(void);

#endif
