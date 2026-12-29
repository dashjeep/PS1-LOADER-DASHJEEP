#include "ps1_bus.h"
#include "ps1_gpu.h"
#include "ps1_cdrom.h"
#include "ps1_pad.h"
#include <stddef.h>
#include <string.h>

#define PS1_SCRATCH_SIZE   1024U
#define PS1_IO_SIZE        0x3000U
#define TTY_BUF_SIZE       64

static uint8_t ps1_ram[PS1_RAM_SIZE] __attribute__((aligned(64)));
static uint8_t ps1_scratch[PS1_SCRATCH_SIZE] __attribute__((aligned(64)));
static const uint8_t *ps1_bios = NULL;
static uint8_t ps1_io[PS1_IO_SIZE];

static uint32_t i_stat = 0;
static uint32_t i_mask = 0;
static uint32_t dma_dpcr = 0x07654321U;
static uint32_t dma_dicr = 0;
static uint32_t dma_madr[7];
static uint32_t dma_bcr[7];
static uint32_t dma_chcr[7];
static uint32_t dma_count = 0;

static uint32_t tmr_val[3];
static uint32_t tmr_mode[3];
static uint32_t tmr_target[3];
static uint32_t hblank_accum = 0;
static uint32_t tmr2_accum = 0;

static uint32_t spu_cnt = 0;
static uint32_t spu_stat = 0;
static uint32_t ram_size_reg = 0x00000B88U;
static uint32_t cache_ctrl = 0;
static uint8_t post_code = 0;

static char tty_buf[TTY_BUF_SIZE];
static int tty_len = 0;

static inline uint32_t read_le32(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint16_t read_le16(const uint8_t *p) {
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void write_le32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static inline void write_le16(uint8_t *p, uint16_t v) {
    memcpy(p, &v, sizeof(v));
}

static inline uint32_t mask_addr(uint32_t addr) {
    return (addr < 0xC0000000U) ? (addr & 0x1FFFFFFFU) : addr;
}

static void dma_update_master_irq(void) {
    uint32_t enables = (dma_dicr >> 16) & 0x7FU;
    uint32_t flags   = (dma_dicr >> 24) & 0x7FU;
    int cond = ((dma_dicr & (1U << 15)) != 0U) ||
               (((dma_dicr & (1U << 23)) != 0U) && ((flags & enables) != 0U));

    if (cond) {
        if (!(dma_dicr & (1U << 31))) {
            i_stat |= (1U << 3);
        }
        dma_dicr |= (1U << 31);
    } else {
        dma_dicr &= ~(1U << 31);
    }
}

static void dma_finish(int ch) {
    dma_chcr[ch] &= ~0x11000000U;
    dma_count++;

    if (dma_dicr & (1U << (16 + ch))) {
        dma_dicr |= (1U << (24 + ch));
    }
    dma_update_master_irq();
}

static void dma_execute(int ch) {
    uint32_t chcr = dma_chcr[ch];
    uint32_t sync_mode = (chcr >> 9) & 3U;
    int32_t step = (chcr & 2U) ? -4 : 4;
    int from_ram = (chcr & 1U) != 0;

    if (ch == 6) {
        uint32_t addr = dma_madr[6] & 0x1FFFFCU;
        uint32_t count = dma_bcr[6] & 0xFFFFU;
        if (count == 0U) count = 0x10000U;

        for (uint32_t i = 0; i < count; i++) {
            uint32_t next = (i == count - 1U) ? 0x00FFFFFFU : ((addr - 4U) & 0x001FFFFCU);
            *(uint32_t *)(ps1_ram + addr) = next;
            addr = (addr - 4U) & 0x1FFFFCU;
        }
        dma_finish(ch);
        return;
    }

    if (ch == 2) {
        if (sync_mode == 2U) {
            uint32_t addr = dma_madr[2] & 0x1FFFFCU;
            uint32_t guard = 0;
            while (guard++ < 65536U) {
                uint32_t header = *(const uint32_t *)(ps1_ram + addr);
                uint32_t words = header >> 24;
                uint32_t next = header & 0x00FFFFFFU;
                for (uint32_t i = 1; i <= words; i++) {
                    uint32_t w = *(const uint32_t *)(ps1_ram + ((addr + i * 4U) & 0x1FFFFCU));
                    ps1_gpu_write_gp0(w);
                }
                if (next & 0x00800000U) break;
                addr = next & 0x1FFFFCU;
            }
            dma_madr[2] = addr;
        } else {
            uint32_t bs = dma_bcr[2] & 0xFFFFU;
            uint32_t ba = (dma_bcr[2] >> 16) & 0xFFFFU;
            uint32_t words = (sync_mode == 0U) ? (bs ? bs : 0x10000U) : (bs * ba);
            uint32_t addr = dma_madr[2] & 0x1FFFFCU;

            for (uint32_t i = 0; i < words; i++) {
                if (from_ram) {
                    ps1_gpu_write_gp0(*(const uint32_t *)(ps1_ram + addr));
                } else {
                    *(uint32_t *)(ps1_ram + addr) = ps1_gpu_read_gpuread();
                }
                addr = (addr + (uint32_t)step) & 0x1FFFFCU;
            }
            dma_madr[2] = addr;
            if (sync_mode == 1U) dma_bcr[2] &= 0x0000FFFFU;
        }
        dma_finish(ch);
        return;
    }

    if (ch == 3 && !from_ram) {
        uint32_t bs = dma_bcr[3] & 0xFFFFU;
        uint32_t ba = (dma_bcr[3] >> 16) & 0xFFFFU;
        uint32_t words = (sync_mode == 0U) ? (bs ? bs : 0x10000U) : (bs * ba);
        uint32_t addr = dma_madr[3] & 0x1FFFFCU;

        for (uint32_t i = 0; i < words; i++) {
            *(uint32_t *)(ps1_ram + addr) = ps1_cdrom_read_data_word();
            addr = (addr + (uint32_t)step) & 0x1FFFFCU;
        }
        dma_madr[3] = addr;
        if (sync_mode == 1U) dma_bcr[3] &= 0x0000FFFFU;
        dma_finish(ch);
        return;
    }

    if (ch == 1 && !from_ram) {
        uint32_t bs = dma_bcr[1] & 0xFFFFU;
        uint32_t ba = (dma_bcr[1] >> 16) & 0xFFFFU;
        uint32_t words = (sync_mode == 0U) ? (bs ? bs : 0x10000U) : (bs * ba);
        uint32_t addr = dma_madr[1] & 0x1FFFFCU;

        for (uint32_t i = 0; i < words; i++) {
            *(uint32_t *)(ps1_ram + addr) = 0U;
            addr = (addr + (uint32_t)step) & 0x1FFFFCU;
        }
        dma_madr[1] = addr;
        dma_finish(ch);
        return;
    }

    dma_finish(ch);
}

void ps1_bus_init(const uint8_t *bios_512k) {
    memset(ps1_ram, 0, sizeof(ps1_ram));
    memset(ps1_scratch, 0, sizeof(ps1_scratch));
    memset(ps1_io, 0, sizeof(ps1_io));
    memset(dma_madr, 0, sizeof(dma_madr));
    memset(dma_bcr, 0, sizeof(dma_bcr));
    memset(dma_chcr, 0, sizeof(dma_chcr));
    memset(tmr_val, 0, sizeof(tmr_val));
    memset(tmr_mode, 0, sizeof(tmr_mode));
    memset(tmr_target, 0, sizeof(tmr_target));
    memset(tty_buf, 0, sizeof(tty_buf));

    ps1_bios = bios_512k;
    i_stat = 0;
    i_mask = 0;
    dma_dpcr = 0x07654321U;
    dma_dicr = 0;
    dma_count = 0;
    hblank_accum = 0;
    tmr2_accum = 0;
    spu_cnt = 0;
    spu_stat = 0;
    ram_size_reg = 0x00000B88U;
    cache_ctrl = 0;
    post_code = 0;
    tty_len = 0;
}

uint8_t *ps1_bus_get_ram(void) {
    return ps1_ram;
}

const uint8_t *ps1_bus_get_bios(void) {
    return ps1_bios;
}

void ps1_bus_tick(uint32_t cycles) {
    hblank_accum += cycles;
    uint32_t hblanks = hblank_accum / 2130U;
    hblank_accum %= 2130U;

    tmr2_accum += cycles;
    uint32_t sys8 = tmr2_accum >> 3;
    tmr2_accum &= 7U;

    for (int t = 0; t < 3; t++) {
        uint32_t inc;
        if (t == 0) {
            inc = cycles;
        } else if (t == 1) {
            inc = (tmr_mode[1] & 0x0100U) ? hblanks : cycles;
        } else {
            inc = (tmr_mode[2] & 0x0200U) ? sys8 : cycles;
        }

        if (inc == 0U) continue;

        uint32_t prev = tmr_val[t];
        tmr_val[t] += inc;

        uint32_t tgt = tmr_target[t] & 0xFFFFU;
        if (tgt > 0U && prev < tgt && tmr_val[t] >= tgt) {
            tmr_mode[t] |= (1U << 11);
            if (tmr_mode[t] & (1U << 4)) {
                i_stat |= (1U << (4 + t));
            }
            if (tmr_mode[t] & 0x08U) {
                tmr_val[t] %= tgt;
            }
        }
        if (tmr_val[t] > 0xFFFFU) {
            tmr_mode[t] |= (1U << 12);
            tmr_val[t] &= 0xFFFFU;
            if (tmr_mode[t] & (1U << 5)) {
                i_stat |= (1U << (4 + t));
            }
        }
    }

    ps1_cdrom_tick(cycles);
    ps1_pad_tick(cycles);
}

void ps1_bus_raise_irq(uint32_t bit) {
    i_stat |= (1U << (bit & 10U));
}

uint32_t ps1_bus_read32(uint32_t addr) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        return *(const uint32_t *)(ps1_ram + (pa & (PS1_RAM_SIZE - 4U)));
    }
    if (pa >= 0x1FC00000U && pa < 0x1FC80000U) {
        if (!ps1_bios) return 0;
        return read_le32(ps1_bios + ((pa - 0x1FC00000U) & (PS1_BIOS_ROM_SIZE - 4U)));
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        return *(const uint32_t *)(ps1_scratch + (pa & (PS1_SCRATCH_SIZE - 4U)));
    }
    if (pa >= 0x1F000000U && pa < 0x1F800000U) {
        return 0xFFFFFFFFU;
    }
    if (pa == 0xFFFE0130U) {
        return cache_ctrl;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) return ps1_pad_read32(pa);
        if (pa == 0x1F801054U) return 0x0005U;
        if (pa == 0x1F801060U) return ram_size_reg;
        if (pa == 0x1F801070U) return i_stat;
        if (pa == 0x1F801074U) return i_mask;
        if (pa == 0x1F8010F0U) return dma_dpcr;
        if (pa == 0x1F8010F4U) return dma_dicr;
        if (pa >= 0x1F801080U && pa < 0x1F8010F0U) {
            int ch = (int)((pa - 0x1F801080U) >> 4);
            uint32_t reg = pa & 0x0FU;
            if (reg == 0U) return dma_madr[ch];
            if (reg == 4U) return dma_bcr[ch];
            if (reg == 8U) return dma_chcr[ch];
        }
        if (pa >= 0x1F801100U && pa < 0x1F801130U) {
            int t = (int)((pa - 0x1F801100U) >> 4);
            uint32_t reg = pa & 0x0FU;
            if (reg == 0U) return tmr_val[t] & 0xFFFFU;
            if (reg == 4U) {
                uint32_t m = tmr_mode[t];
                tmr_mode[t] &= ~((1U << 11) | (1U << 12));
                return m;
            }
            if (reg == 8U) return tmr_target[t] & 0xFFFFU;
        }
        if (pa == 0x1F801802U) return ps1_cdrom_read_data_word();
        if (pa >= 0x1F801800U && pa < 0x1F801804U) {
            uint32_t b0 = ps1_cdrom_read8(pa);
            uint32_t b1 = ps1_cdrom_read8(pa + 1U);
            uint32_t b2 = ps1_cdrom_read8(pa + 2U);
            uint32_t b3 = ps1_cdrom_read8(pa + 3U);
            return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }
        if (pa == 0x1F801810U) return ps1_gpu_read_gpuread();
        if (pa == 0x1F801814U) return ps1_gpu_read_gpustat();
        if (pa == 0x1F801820U) return 0U;
        if (pa == 0x1F801824U) return 0x80040000U;
        if (pa == 0x1F801DAAU) return spu_cnt;
        if (pa == 0x1F801DAEU) return spu_stat;

        return read_le32(&ps1_io[(pa - 0x1F801000U) & ~3U]);
    }
    return 0;
}

uint16_t ps1_bus_read16(uint32_t addr) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        return *(const uint16_t *)(ps1_ram + (pa & (PS1_RAM_SIZE - 2U)));
    }
    if (pa >= 0x1FC00000U && pa < 0x1FC80000U) {
        if (!ps1_bios) return 0;
        return read_le16(ps1_bios + ((pa - 0x1FC00000U) & (PS1_BIOS_ROM_SIZE - 2U)));
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        return *(const uint16_t *)(ps1_scratch + (pa & (PS1_SCRATCH_SIZE - 2U)));
    }
    if (pa >= 0x1F000000U && pa < 0x1F800000U) {
        return 0xFFFFU;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) return ps1_pad_read16(pa);
        if (pa == 0x1F801054U) return 0x0005U;
        if (pa == 0x1F801070U) return (uint16_t)(i_stat & 0xFFFFU);
        if (pa == 0x1F801074U) return (uint16_t)(i_mask & 0xFFFFU);
        if (pa == 0x1F801802U) {
            uint16_t b0 = ps1_cdrom_read8(pa);
            uint16_t b1 = ps1_cdrom_read8(pa);
            return (uint16_t)(b0 | (b1 << 8));
        }
        if (pa >= 0x1F801800U && pa < 0x1F801804U) {
            return (uint16_t)ps1_cdrom_read8(pa);
        }
        if (pa == 0x1F801DAAU) return (uint16_t)(spu_cnt & 0xFFFFU);
        if (pa == 0x1F801DAEU) return (uint16_t)(spu_stat & 0xFFFFU);
        if (pa >= 0x1F801100U && pa < 0x1F801130U) {
            return (uint16_t)(ps1_bus_read32(pa & ~3U) & 0xFFFFU);
        }
        return read_le16(&ps1_io[(pa - 0x1F801000U) & ~1U]);
    }
    return 0;
}

uint8_t ps1_bus_read8(uint32_t addr) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        return ps1_ram[pa & (PS1_RAM_SIZE - 1U)];
    }
    if (pa >= 0x1FC00000U && pa < 0x1FC80000U) {
        if (!ps1_bios) return 0;
        return ps1_bios[(pa - 0x1FC00000U) & (PS1_BIOS_ROM_SIZE - 1U)];
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        return ps1_scratch[pa & (PS1_SCRATCH_SIZE - 1U)];
    }
    if (pa >= 0x1F000000U && pa < 0x1F800000U) {
        return 0xFFU;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) return ps1_pad_read8(pa);
        if (pa >= 0x1F801800U && pa < 0x1F801804U) return ps1_cdrom_read8(pa);
        if (pa == 0x1F802041U) return post_code;
        return ps1_io[pa - 0x1F801000U];
    }
    return 0;
}

void ps1_bus_write32(uint32_t addr, uint32_t val) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        *(uint32_t *)(ps1_ram + (pa & (PS1_RAM_SIZE - 4U))) = val;
        return;
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        *(uint32_t *)(ps1_scratch + (pa & (PS1_SCRATCH_SIZE - 4U))) = val;
        return;
    }
    if (pa == 0xFFFE0130U) {
        cache_ctrl = val;
        return;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) { ps1_pad_write32(pa, val); return; }
        if (pa == 0x1F801060U) { ram_size_reg = val; return; }
        if (pa == 0x1F801070U) { i_stat &= (val & 0x7FFU); return; }
        if (pa == 0x1F801074U) { i_mask = val & 0x7FFU; return; }
        if (pa == 0x1F8010F0U) { dma_dpcr = val; return; }
        if (pa == 0x1F8010F4U) {
            dma_dicr = (dma_dicr & 0x7F000000U) | (val & 0x00FFFFFFU);
            dma_dicr &= ~(val & 0x7F000000U);
            dma_update_master_irq();
            return;
        }
        if (pa >= 0x1F801080U && pa < 0x1F8010F0U) {
            int ch = (int)((pa - 0x1F801080U) >> 4);
            uint32_t reg = pa & 0x0FU;
            if (reg == 0U) dma_madr[ch] = val & 0x00FFFFFFU;
            else if (reg == 4U) dma_bcr[ch] = val;
            else if (reg == 8U) {
                dma_chcr[ch] = val;
                uint32_t sync_mode = (val >> 9) & 3U;
                if ((val & 0x01000000U) && (sync_mode != 0U || (val & 0x10000000U))) {
                    dma_execute(ch);
                }
            }
            return;
        }
        if (pa >= 0x1F801100U && pa < 0x1F801130U) {
            int t = (int)((pa - 0x1F801100U) >> 4);
            uint32_t reg = pa & 0x0FU;
            if (reg == 0U) tmr_val[t] = val & 0xFFFFU;
            else if (reg == 4U) {
                tmr_mode[t] = (val & 0x03FFU) | (1U << 10);
                tmr_val[t] = 0U;
            } else if (reg == 8U) tmr_target[t] = val & 0xFFFFU;
            return;
        }
        if (pa >= 0x1F801800U && pa < 0x1F801804U) {
            ps1_cdrom_write8(pa, (uint8_t)(val & 0xFFU));
            return;
        }
        if (pa == 0x1F801810U) { ps1_gpu_write_gp0(val); return; }
        if (pa == 0x1F801814U) { ps1_gpu_write_gp1(val); return; }
        if (pa == 0x1F801820U || pa == 0x1F801824U) return;
        if (pa == 0x1F801DAAU) {
            spu_cnt = val & 0xFFFFU;
            spu_stat = (spu_stat & ~0x043FU) | (val & 0x3FU);
            return;
        }
        write_le32(&ps1_io[(pa - 0x1F801000U) & ~3U], val);
    }
}

void ps1_bus_write16(uint32_t addr, uint16_t val) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        *(uint16_t *)(ps1_ram + (pa & (PS1_RAM_SIZE - 2U))) = val;
        return;
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        *(uint16_t *)(ps1_scratch + (pa & (PS1_SCRATCH_SIZE - 2U))) = val;
        return;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) { ps1_pad_write16(pa, val); return; }
        if (pa == 0x1F801070U) { i_stat &= (uint32_t)(val & 0x7FFU); return; }
        if (pa == 0x1F801074U) { i_mask = (uint32_t)(val & 0x7FFU); return; }
        if (pa >= 0x1F801800U && pa < 0x1F801804U) {
            ps1_cdrom_write8(pa, (uint8_t)(val & 0xFFU));
            return;
        }
        if (pa == 0x1F801DAAU) {
            spu_cnt = val;
            spu_stat = (spu_stat & ~0x043FU) | (uint32_t)(val & 0x3FU);
            return;
        }
        if (pa >= 0x1F801100U && pa < 0x1F801130U) {
            ps1_bus_write32(pa & ~3U, val);
            return;
        }
        write_le16(&ps1_io[(pa - 0x1F801000U) & ~1U], val);
    }
}

void ps1_bus_write8(uint32_t addr, uint8_t val) {
    uint32_t pa = mask_addr(addr);

    if (pa < 0x00800000U) {
        ps1_ram[pa & (PS1_RAM_SIZE - 1U)] = val;
        return;
    }
    if (pa >= 0x1F800000U && pa < 0x1F800400U) {
        ps1_scratch[pa & (PS1_SCRATCH_SIZE - 1U)] = val;
        return;
    }
    if (pa >= 0x1F801000U && pa < 0x1F804000U) {
        if (pa >= 0x1F801040U && pa < 0x1F801050U) { ps1_pad_write8(pa, val); return; }
        if (pa >= 0x1F801800U && pa < 0x1F801804U) { ps1_cdrom_write8(pa, val); return; }
        if (pa == 0x1F802041U) {
            post_code = val;
            return;
        }
        ps1_io[pa - 0x1F801000U] = val;
    }
}

uint32_t ps1_bus_get_istat(void)     { return i_stat; }
uint32_t ps1_bus_get_imask(void)     { return i_mask; }
uint8_t  ps1_bus_get_post(void)      { return post_code; }
uint32_t ps1_bus_get_dma_count(void) { return dma_count; }

void ps1_bus_tty_putc(char c) {
    if (c == '\r') return;
    if (c == '\n') {
        if (tty_len < TTY_BUF_SIZE - 1) tty_buf[tty_len++] = ' ';
        else {
            memmove(tty_buf, tty_buf + 1, TTY_BUF_SIZE - 2);
            tty_buf[TTY_BUF_SIZE - 2] = ' ';
        }
        tty_buf[tty_len] = '\0';
        return;
    }
    if (c < 0x20 || c > 0x7E) return;

    if (tty_len < TTY_BUF_SIZE - 1) {
        tty_buf[tty_len++] = c;
    } else {
        memmove(tty_buf, tty_buf + 1, TTY_BUF_SIZE - 2);
        tty_buf[TTY_BUF_SIZE - 2] = c;
    }
    tty_buf[tty_len] = '\0';
}

const char *ps1_bus_get_tty(void) {
    return tty_buf;
}
