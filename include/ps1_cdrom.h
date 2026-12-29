#ifndef PS1_CDROM_H
#define PS1_CDROM_H

#include <stdint.h>

void ps1_cdrom_init(void);
int ps1_cdrom_open_cue(const char *cue_path);
void ps1_cdrom_close(void);

int ps1_cdrom_load_psx_exe(uint32_t exe_lba, uint8_t *ps1_ram, uint32_t ram_size,
                           uint32_t *out_pc, uint32_t *out_gp, uint32_t *out_sp);

void ps1_cdrom_tick(uint32_t cycles);
uint8_t ps1_cdrom_read8(uint32_t addr);
void ps1_cdrom_write8(uint32_t addr, uint8_t val);
uint32_t ps1_cdrom_read_data_word(void);

uint32_t ps1_cdrom_get_read_count(void);
uint32_t ps1_cdrom_get_cmd_count(void);
uint8_t ps1_cdrom_get_last_cmd(void);

#endif
