#ifndef PS1_CPU_H
#define PS1_CPU_H

#include <stdint.h>

typedef struct {
    uint32_t regs[32];
    uint32_t pc;
    uint32_t next_pc;
    uint32_t current_pc;
    uint32_t hi;
    uint32_t lo;
    uint32_t cop0[32];

    uint32_t load_delay_reg;
    uint32_t load_delay_val;
    int branch_pending;

    int fastboot_armed;
    uint32_t fastboot_lba;
    int fastboot_status; /* 0=inativo, 1=aguardando 0x80030000, 2=OK, <0=erro */

    uint64_t insn_count;
    uint32_t exception_count;
    uint32_t unknown_count;
    uint32_t last_unknown_op;
} Ps1Cpu;

void ps1_cpu_init(Ps1Cpu *cpu);
void ps1_cpu_arm_fastboot(Ps1Cpu *cpu, uint32_t exe_lba);
void ps1_cpu_step(Ps1Cpu *cpu);
void ps1_cpu_step_batch(Ps1Cpu *cpu, uint32_t count);

#endif
