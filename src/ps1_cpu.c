#include "ps1_cpu.h"
#include "ps1_bus.h"
#include "ps1_cdrom.h"
#include <string.h>

static void cpu_exception(Ps1Cpu *cpu, uint32_t excode, int in_delay_slot) {
    if (cpu->load_delay_reg != 0U) {
        cpu->regs[cpu->load_delay_reg] = cpu->load_delay_val;
        cpu->load_delay_reg = 0U;
        cpu->load_delay_val = 0U;
        cpu->regs[0] = 0U;
    }

    uint32_t mode = cpu->cop0[12] & 0x3FU;
    cpu->cop0[12] = (cpu->cop0[12] & ~0x3FU) | ((mode << 2) & 0x3FU);
    cpu->cop0[13] = (cpu->cop0[13] & ~0x8000007CU) | ((excode & 0x1FU) << 2);

    if (in_delay_slot) {
        cpu->cop0[14] = cpu->current_pc - 4U;
        cpu->cop0[13] |= 0x80000000U;
    } else {
        cpu->cop0[14] = cpu->current_pc;
    }

    uint32_t vector = (cpu->cop0[12] & (1U << 22)) ? 0xBFC00180U : 0x80000080U;
    cpu->pc = vector;
    cpu->next_pc = vector + 4U;
    cpu->branch_pending = 0;
    cpu->exception_count++;
}

void ps1_cpu_init(Ps1Cpu *cpu) {
    memset(cpu, 0, sizeof(Ps1Cpu));
    cpu->pc = 0xBFC00000U;
    cpu->next_pc = 0xBFC00004U;
    cpu->current_pc = 0xBFC00000U;
    cpu->cop0[12] = 0x00400000U; /* BEV = 1 */
    cpu->cop0[15] = 0x00000002U; /* PRId R3000A */
}

void ps1_cpu_arm_fastboot(Ps1Cpu *cpu, uint32_t exe_lba) {
    cpu->fastboot_armed = 1;
    cpu->fastboot_lba = exe_lba;
    cpu->fastboot_status = 1;
}

static inline void ps1_cpu_exec_one(Ps1Cpu *cpu, uint8_t *ram, const uint8_t *bios) {
    uint32_t peek_pc = cpu->pc;
    uint32_t peek_pa = (peek_pc < 0xC0000000U) ? (peek_pc & 0x1FFFFFFFU) : peek_pc;

    if (cpu->fastboot_armed && peek_pa == 0x00030000U) {
        cpu->fastboot_armed = 0;
        uint32_t exe_pc = 0U, exe_gp = 0U, exe_sp = 0U;
        int err = ps1_cdrom_load_psx_exe(cpu->fastboot_lba, ram, PS1_RAM_SIZE,
                                         &exe_pc, &exe_gp, &exe_sp);
        if (err == 0 && exe_pc != 0U) {
            cpu->fastboot_status = 2;
            cpu->pc = exe_pc;
            cpu->next_pc = exe_pc + 4U;
            cpu->current_pc = exe_pc;
            cpu->regs[28] = exe_gp;
            if (exe_sp != 0U) {
                cpu->regs[29] = exe_sp;
                cpu->regs[30] = exe_sp;
            }
            cpu->cop0[12] &= ~0x00010000U; /* garantir IsC = 0 */
            cpu->load_delay_reg = 0U;
            cpu->load_delay_val = 0U;
            cpu->branch_pending = 0;
            return;
        }
        cpu->fastboot_status = (err != 0) ? err : -99;
    }

    cpu->current_pc = peek_pc;
    int was_delay_slot = cpu->branch_pending;
    cpu->branch_pending = 0;

    if (!was_delay_slot) {
        uint32_t irq_bit = ((ps1_bus_get_istat() & ps1_bus_get_imask()) != 0U) ? 0x400U : 0U;
        cpu->cop0[13] = (cpu->cop0[13] & ~0x400U) | irq_bit;
        if ((cpu->cop0[12] & 1U) && ((cpu->cop0[12] & cpu->cop0[13]) & 0xFF00U)) {
            cpu_exception(cpu, 0U, 0);
            return;
        }
    }

    uint32_t fetch_pc = cpu->pc;
    uint32_t pa = peek_pa;
    cpu->pc = cpu->next_pc;
    cpu->next_pc = cpu->pc + 4U;

    if (fetch_pc & 3U) {
        cpu->cop0[8] = fetch_pc;
        cpu_exception(cpu, 4U, was_delay_slot);
        return;
    }

    if ((pa == 0xA0U && (cpu->regs[9] & 0xFFU) == 0x3CU) ||
        (pa == 0xB0U && (cpu->regs[9] & 0xFFU) == 0x3DU)) {
        ps1_bus_tty_putc((char)(cpu->regs[4] & 0xFFU));
    }

    uint32_t instr;
    if (pa < 0x00800000U) {
        memcpy(&instr, ram + (pa & (PS1_RAM_SIZE - 4U)), sizeof(instr));
    } else if (pa >= 0x1FC00000U && pa < 0x1FC80000U) {
        if (bios) {
            memcpy(&instr, bios + ((pa - 0x1FC00000U) & (PS1_BIOS_ROM_SIZE - 4U)), sizeof(instr));
        } else {
            instr = 0U;
        }
    } else {
        instr = ps1_bus_read32(fetch_pc);
    }

    cpu->insn_count++;

    uint32_t old_ld_reg = cpu->load_delay_reg;
    uint32_t old_ld_val = cpu->load_delay_val;
    cpu->load_delay_reg = 0U;
    cpu->load_delay_val = 0U;
    uint32_t written_reg = 0U;

    if (instr == 0U) {
        goto finish;
    }

    uint32_t op    = (instr >> 26) & 0x3FU;
    uint32_t rs    = (instr >> 21) & 0x1FU;
    uint32_t rt    = (instr >> 16) & 0x1FU;
    uint32_t rd    = (instr >> 11) & 0x1FU;
    uint32_t shamt = (instr >> 6) & 0x1FU;
    uint32_t funct = instr & 0x3FU;
    uint32_t imm   = instr & 0xFFFFU;
    uint32_t simm  = (uint32_t)((int32_t)(int16_t)imm);
    uint32_t jidx  = instr & 0x03FFFFFFU;

    int isc = (cpu->cop0[12] & 0x10000U) != 0U;

    switch (op) {
        case 0x00U: {
            switch (funct) {
                case 0x00U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rt] << shamt; written_reg = rd; }
                    break;
                case 0x02U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rt] >> shamt; written_reg = rd; }
                    break;
                case 0x03U:
                    if (rd != 0U) { cpu->regs[rd] = (uint32_t)((int32_t)cpu->regs[rt] >> shamt); written_reg = rd; }
                    break;
                case 0x04U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rt] << (cpu->regs[rs] & 31U); written_reg = rd; }
                    break;
                case 0x06U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rt] >> (cpu->regs[rs] & 31U); written_reg = rd; }
                    break;
                case 0x07U:
                    if (rd != 0U) { cpu->regs[rd] = (uint32_t)((int32_t)cpu->regs[rt] >> (cpu->regs[rs] & 31U)); written_reg = rd; }
                    break;
                case 0x08U:
                    cpu->next_pc = cpu->regs[rs];
                    cpu->branch_pending = 1;
                    break;
                case 0x09U: {
                    uint32_t target = cpu->regs[rs];
                    if (rd != 0U) { cpu->regs[rd] = cpu->next_pc; written_reg = rd; }
                    cpu->next_pc = target;
                    cpu->branch_pending = 1;
                    break;
                }
                case 0x0CU:
                    cpu_exception(cpu, 8U, was_delay_slot);
                    return;
                case 0x0DU:
                    cpu_exception(cpu, 9U, was_delay_slot);
                    return;
                case 0x10U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->hi; written_reg = rd; }
                    break;
                case 0x11U:
                    cpu->hi = cpu->regs[rs];
                    break;
                case 0x12U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->lo; written_reg = rd; }
                    break;
                case 0x13U:
                    cpu->lo = cpu->regs[rs];
                    break;
                case 0x18U: {
                    int64_t prod = (int64_t)(int32_t)cpu->regs[rs] * (int64_t)(int32_t)cpu->regs[rt];
                    cpu->lo = (uint32_t)prod;
                    cpu->hi = (uint32_t)((uint64_t)prod >> 32);
                    break;
                }
                case 0x19U: {
                    uint64_t prod = (uint64_t)cpu->regs[rs] * (uint64_t)cpu->regs[rt];
                    cpu->lo = (uint32_t)prod;
                    cpu->hi = (uint32_t)(prod >> 32);
                    break;
                }
                case 0x1AU: {
                    int32_t n = (int32_t)cpu->regs[rs];
                    int32_t d = (int32_t)cpu->regs[rt];
                    if (d == 0) {
                        cpu->hi = (uint32_t)n;
                        cpu->lo = (n >= 0) ? 0xFFFFFFFFU : 0x00000001U;
                    } else if ((uint32_t)n == 0x80000000U && d == -1) {
                        cpu->hi = 0U;
                        cpu->lo = 0x80000000U;
                    } else {
                        cpu->lo = (uint32_t)(n / d);
                        cpu->hi = (uint32_t)(n % d);
                    }
                    break;
                }
                case 0x1BU: {
                    uint32_t n = cpu->regs[rs];
                    uint32_t d = cpu->regs[rt];
                    if (d == 0U) {
                        cpu->hi = n;
                        cpu->lo = 0xFFFFFFFFU;
                    } else {
                        cpu->lo = n / d;
                        cpu->hi = n % d;
                    }
                    break;
                }
                case 0x20U:
                case 0x21U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rs] + cpu->regs[rt]; written_reg = rd; }
                    break;
                case 0x22U:
                case 0x23U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rs] - cpu->regs[rt]; written_reg = rd; }
                    break;
                case 0x24U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rs] & cpu->regs[rt]; written_reg = rd; }
                    break;
                case 0x25U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rs] | cpu->regs[rt]; written_reg = rd; }
                    break;
                case 0x26U:
                    if (rd != 0U) { cpu->regs[rd] = cpu->regs[rs] ^ cpu->regs[rt]; written_reg = rd; }
                    break;
                case 0x27U:
                    if (rd != 0U) { cpu->regs[rd] = ~(cpu->regs[rs] | cpu->regs[rt]); written_reg = rd; }
                    break;
                case 0x2AU:
                    if (rd != 0U) { cpu->regs[rd] = ((int32_t)cpu->regs[rs] < (int32_t)cpu->regs[rt]) ? 1U : 0U; written_reg = rd; }
                    break;
                case 0x2BU:
                    if (rd != 0U) { cpu->regs[rd] = (cpu->regs[rs] < cpu->regs[rt]) ? 1U : 0U; written_reg = rd; }
                    break;
                default:
                    cpu->unknown_count++;
                    cpu->last_unknown_op = instr;
                    break;
            }
            break;
        }
        case 0x01U: {
            int32_t val = (int32_t)cpu->regs[rs];
            int take = (rt & 1U) ? (val >= 0) : (val < 0);
            int link = ((rt & 0x1EU) == 0x10U);
            if (link) {
                cpu->regs[31] = cpu->next_pc;
                written_reg = 31U;
            }
            if (take) {
                cpu->next_pc = cpu->pc + (simm << 2);
                cpu->branch_pending = 1;
            }
            break;
        }
        case 0x02U:
            cpu->next_pc = (cpu->pc & 0xF0000000U) | (jidx << 2);
            cpu->branch_pending = 1;
            break;
        case 0x03U:
            cpu->regs[31] = cpu->next_pc;
            written_reg = 31U;
            cpu->next_pc = (cpu->pc & 0xF0000000U) | (jidx << 2);
            cpu->branch_pending = 1;
            break;
        case 0x04U:
            if (cpu->regs[rs] == cpu->regs[rt]) {
                cpu->next_pc = cpu->pc + (simm << 2);
                cpu->branch_pending = 1;
            }
            break;
        case 0x05U:
            if (cpu->regs[rs] != cpu->regs[rt]) {
                cpu->next_pc = cpu->pc + (simm << 2);
                cpu->branch_pending = 1;
            }
            break;
        case 0x06U:
            if ((int32_t)cpu->regs[rs] <= 0) {
                cpu->next_pc = cpu->pc + (simm << 2);
                cpu->branch_pending = 1;
            }
            break;
        case 0x07U:
            if ((int32_t)cpu->regs[rs] > 0) {
                cpu->next_pc = cpu->pc + (simm << 2);
                cpu->branch_pending = 1;
            }
            break;
        case 0x08U:
        case 0x09U:
            if (rt != 0U) { cpu->regs[rt] = cpu->regs[rs] + simm; written_reg = rt; }
            break;
        case 0x0AU:
            if (rt != 0U) { cpu->regs[rt] = ((int32_t)cpu->regs[rs] < (int32_t)simm) ? 1U : 0U; written_reg = rt; }
            break;
        case 0x0BU:
            if (rt != 0U) { cpu->regs[rt] = (cpu->regs[rs] < simm) ? 1U : 0U; written_reg = rt; }
            break;
        case 0x0CU:
            if (rt != 0U) { cpu->regs[rt] = cpu->regs[rs] & imm; written_reg = rt; }
            break;
        case 0x0DU:
            if (rt != 0U) { cpu->regs[rt] = cpu->regs[rs] | imm; written_reg = rt; }
            break;
        case 0x0EU:
            if (rt != 0U) { cpu->regs[rt] = cpu->regs[rs] ^ imm; written_reg = rt; }
            break;
        case 0x0FU:
            if (rt != 0U) { cpu->regs[rt] = imm << 16; written_reg = rt; }
            break;
        case 0x10U: {
            if (rs == 0x00U) {
                if (rt != 0U) {
                    cpu->load_delay_reg = rt;
                    cpu->load_delay_val = cpu->cop0[rd];
                    written_reg = rt;
                }
            } else if (rs == 0x04U) {
                uint32_t v = cpu->regs[rt];
                if (rd == 13U) {
                    cpu->cop0[13] = (cpu->cop0[13] & ~0x300U) | (v & 0x300U);
                } else if (rd != 15U && rd != 8U) {
                    cpu->cop0[rd] = v;
                }
            } else if (rs == 0x10U && funct == 0x10U) {
                uint32_t sr = cpu->cop0[12];
                cpu->cop0[12] = (sr & ~0x0FU) | ((sr >> 2) & 0x0FU);
            }
            break;
        }
        case 0x12U:
            /* COP2 / GTE entra na proxima etapa */
            break;
        case 0x20U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = (uint32_t)(int32_t)(int8_t)ps1_bus_read8(a);
                written_reg = rt;
            }
            break;
        case 0x21U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = (uint32_t)(int32_t)(int16_t)ps1_bus_read16(a);
                written_reg = rt;
            }
            break;
        case 0x22U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                uint32_t word = ps1_bus_read32(a & ~3U);
                uint32_t base = (rt == old_ld_reg) ? old_ld_val : cpu->regs[rt];
                uint32_t val;
                switch (a & 3U) {
                    case 0: val = (base & 0x00FFFFFFU) | (word << 24); break;
                    case 1: val = (base & 0x0000FFFFU) | (word << 16); break;
                    case 2: val = (base & 0x000000FFU) | (word << 8); break;
                    default: val = word; break;
                }
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = val;
                written_reg = rt;
            }
            break;
        case 0x23U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = ps1_bus_read32(a);
                written_reg = rt;
            }
            break;
        case 0x24U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = (uint32_t)ps1_bus_read8(a);
                written_reg = rt;
            }
            break;
        case 0x25U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = (uint32_t)ps1_bus_read16(a);
                written_reg = rt;
            }
            break;
        case 0x26U:
            if (!isc && rt != 0U) {
                uint32_t a = cpu->regs[rs] + simm;
                uint32_t word = ps1_bus_read32(a & ~3U);
                uint32_t base = (rt == old_ld_reg) ? old_ld_val : cpu->regs[rt];
                uint32_t val;
                switch (a & 3U) {
                    case 0: val = word; break;
                    case 1: val = (base & 0xFF000000U) | (word >> 8); break;
                    case 2: val = (base & 0xFFFF0000U) | (word >> 16); break;
                    default: val = (base & 0xFFFFFF00U) | (word >> 24); break;
                }
                cpu->load_delay_reg = rt;
                cpu->load_delay_val = val;
                written_reg = rt;
            }
            break;
        case 0x28U:
            if (!isc) ps1_bus_write8(cpu->regs[rs] + simm, (uint8_t)cpu->regs[rt]);
            break;
        case 0x29U:
            if (!isc) ps1_bus_write16(cpu->regs[rs] + simm, (uint16_t)cpu->regs[rt]);
            break;
        case 0x2AU:
            if (!isc) {
                uint32_t a = cpu->regs[rs] + simm;
                uint32_t word = ps1_bus_read32(a & ~3U);
                uint32_t rv = cpu->regs[rt];
                uint32_t out;
                switch (a & 3U) {
                    case 0: out = (word & 0xFFFFFF00U) | (rv >> 24); break;
                    case 1: out = (word & 0xFFFF0000U) | (rv >> 16); break;
                    case 2: out = (word & 0xFF000000U) | (rv >> 8); break;
                    default: out = rv; break;
                }
                ps1_bus_write32(a & ~3U, out);
            }
            break;
        case 0x2BU:
            if (!isc) ps1_bus_write32(cpu->regs[rs] + simm, cpu->regs[rt]);
            break;
        case 0x2EU:
            if (!isc) {
                uint32_t a = cpu->regs[rs] + simm;
                uint32_t word = ps1_bus_read32(a & ~3U);
                uint32_t rv = cpu->regs[rt];
                uint32_t out;
                switch (a & 3U) {
                    case 0: out = rv; break;
                    case 1: out = (word & 0x000000FFU) | (rv << 8); break;
                    case 2: out = (word & 0x0000FFFFU) | (rv << 16); break;
                    default: out = (word & 0x00FFFFFFU) | (rv << 24); break;
                }
                ps1_bus_write32(a & ~3U, out);
            }
            break;
        case 0x32U:
        case 0x3AU:
            /* LWC2 / SWC2 (GTE) no-op temporario */
            break;
        default:
            cpu->unknown_count++;
            cpu->last_unknown_op = instr;
            break;
    }

finish:
    if (old_ld_reg != 0U && old_ld_reg != written_reg) {
        cpu->regs[old_ld_reg] = old_ld_val;
    }
    cpu->regs[0] = 0U;
}

void ps1_cpu_step(Ps1Cpu *cpu) {
    ps1_cpu_exec_one(cpu, ps1_bus_get_ram(), ps1_bus_get_bios());
}

void ps1_cpu_step_batch(Ps1Cpu *cpu, uint32_t count) {
    uint8_t *ram = ps1_bus_get_ram();
    const uint8_t *bios = ps1_bus_get_bios();
    for (uint32_t i = 0; i < count; i++) {
        ps1_cpu_exec_one(cpu, ram, bios);
        if ((i & 0x3FU) == 0x3FU) {
            ps1_bus_tick(64U);
        }
    }
}
