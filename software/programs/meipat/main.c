// SPDX-License-Identifier: MIT
// One external interrupt at a chosen cycle: the program writes a time to
// SimCtrl MEIP_AT and goes on computing, MEIP rises at that time without a
// store by the CPU, and the handler clears it. The checksum is the one of
// irqtrap, so its value is known from a program without this interrupt.
//
// The output does not depend on timing. The latency is read from a retire log.
//
// Class privileged: interrupts, MyCPU with Zicsr and SimCtrl only.

#include <mmio.h>
#include <stdint.h>
#include <stdio.h>

// Every program is built for every ARCH (also without Zicsr, where this one is
// never run): its CSR instructions are assembled with Zicsr enabled locally.
#define ZICSR_ON ".option push\n.option arch, +zicsr\n"
#define ZICSR_OFF "\n.option pop"

#define ARRIVAL_DELAY 200u  // cycles from reading CYCLE_LO to the arrival
#define CHECKSUM_STEPS 3000
#define WAIT_LIMIT 10000  // polls for the interrupt before giving up
#define MCAUSE_MEI 0x8000000bu
#define MIE_MEIE (1u << 11)
#define MSTATUS_MIE (1u << 3)

// Exit codes other than 0.
#define EXIT_FAILED 1     // a check of main, which prints the reason
#define EXIT_BAD_CAUSE 2  // the handler: not an external interrupt
#define EXIT_TOO_MANY 3   // the handler: entered again

static volatile unsigned interrupts;
static volatile uint32_t entry_cycle;  // CYCLE_LO as the handler read it

static uint32_t cycle_lo(void)
{
    return mmio_read32(SIMCTRL_BASE + SIMCTRL_CYCLE_LO);
}

__attribute__((used)) void external_trap(void)
{
    uint32_t cause;

    entry_cycle = cycle_lo();
    __asm__ volatile(ZICSR_ON "csrr %0, mcause" ZICSR_OFF : "=r"(cause));
    if (cause != MCAUSE_MEI) {  // nothing else is enabled: give up
        mmio_write32(SIMCTRL_BASE + SIMCTRL_EXIT, EXIT_BAD_CAUSE);
        for (;;)
            ;
    }

    // MEIP is a level: left at 1, it would interrupt again after the mret.
    mmio_write32(SIMCTRL_BASE + SIMCTRL_MEIP, 0);
    interrupts++;
    if (interrupts > 1) {  // do not let a stuck level run forever
        mmio_write32(SIMCTRL_BASE + SIMCTRL_EXIT, EXIT_TOO_MANY);
        for (;;)
            ;
    }
}

// Saves the registers that a C function may change, calls external_trap, and
// returns to the interrupted instruction (mepc) with mret.
__attribute__((naked, aligned(4))) static void trap_vector(void)
{
    __asm__(
        "    addi    sp, sp, -64\n"
        "    sw      ra, 0(sp)\n    sw t0, 4(sp)\n    sw t1, 8(sp)\n"
        "    sw      t2, 12(sp)\n   sw a0, 16(sp)\n   sw a1, 20(sp)\n"
        "    sw      a2, 24(sp)\n   sw a3, 28(sp)\n   sw a4, 32(sp)\n"
        "    sw      a5, 36(sp)\n   sw a6, 40(sp)\n   sw a7, 44(sp)\n"
        "    sw      t3, 48(sp)\n   sw t4, 52(sp)\n   sw t5, 56(sp)\n"
        "    sw      t6, 60(sp)\n"
        "    call    external_trap\n"
        "    lw      ra, 0(sp)\n    lw t0, 4(sp)\n    lw t1, 8(sp)\n"
        "    lw      t2, 12(sp)\n   lw a0, 16(sp)\n   lw a1, 20(sp)\n"
        "    lw      a2, 24(sp)\n   lw a3, 28(sp)\n   lw a4, 32(sp)\n"
        "    lw      a5, 36(sp)\n   lw a6, 40(sp)\n   lw a7, 44(sp)\n"
        "    lw      t3, 48(sp)\n   lw t4, 52(sp)\n   lw t5, 56(sp)\n"
        "    lw      t6, 60(sp)\n"
        "    addi    sp, sp, 64\n"
        "    mret\n");
}

// The checksum of irqtrap: any register that the interrupt corrupted would
// change it.
static uint32_t checksum(int n)
{
    uint32_t x = 12345, sum = 0;

    for (int i = 0; i < n; i++) {
        x = x * 1103515245u + 12345u;
        sum = (sum << 5 | sum >> 27) ^ (x >> 9);
    }
    return sum;
}

int main(void)
{
    __asm__ volatile(ZICSR_ON "csrw mtvec, %0" ZICSR_OFF : : "r"(trap_vector));
    __asm__ volatile(ZICSR_ON "csrw mie, %0" ZICSR_OFF : : "r"(MIE_MEIE));
    __asm__ volatile(ZICSR_ON "csrs mstatus, %0" ZICSR_OFF
                     :
                     : "r"(MSTATUS_MIE));

    uint32_t start = cycle_lo();
    uint32_t arrival = start + ARRIVAL_DELAY;
    mmio_write32(SIMCTRL_BASE + SIMCTRL_MEIP_AT, arrival);
    uint32_t armed = cycle_lo();  // after the write, so the write was earlier

    uint32_t sum = checksum(CHECKSUM_STEPS);

    // Differences of cycles, so that a wrap of CYCLE_LO does not matter.
    if (armed - start >= ARRIVAL_DELAY) {
        printf("error: MEIP_AT was written too late\n");
        return EXIT_FAILED;
    }
    for (int i = 0; i < WAIT_LIMIT && interrupts == 0; i++)
        ;
    if (interrupts == 0) {
        printf("error: no interrupt\n");
        return EXIT_FAILED;
    }
    if (entry_cycle - start <= ARRIVAL_DELAY) {
        printf("error: the interrupt came too early\n");
        return EXIT_FAILED;
    }

    printf("checksum: %08x\n", (unsigned) sum);
    printf("interrupts: %u\n", interrupts);
    return 0;
}
