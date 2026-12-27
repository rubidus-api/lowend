/* m_sim.h - the M-IR simulator for the x86-64 target (tests only).
 *
 * Runs M-IR instructions with x86-64 meaning, written once per row of src/t_x64_ops.inc:
 * 64-bit registers, the flags CF PF AF ZF SF OF, and memory through the host's callbacks.
 * Works before allocation (virtual registers, as many as the function has) and after it
 * (physical registers), so a lowering and an allocation can each be compared with the
 * interpreter.
 *
 * Every value carries the mask of its bits that are defined. A def narrower than 4 bytes
 * keeps the upper bits of the register it lands in: of the use it reuses, or of the physical
 * register; a fresh virtual register has none, so they are undefined. Reading a bit that is
 * not defined stops the run (M_SIM_UNDEF): a narrow result used at full width without being
 * widened is caught here rather than as a wrong answer later. Flags follow the table: a
 * writer defines its fdefs bits and leaves the rest undefined; a clobber leaves all undefined.
 * A row of 16 bytes works on a whole xmm register: a lane of its result is defined where the
 * lanes it is made of are, and undefined ones travel. A scalar row leaves the upper half of
 * the register it writes undefined, whatever the machine does with it. A 16-byte load or store
 * is two of 8 bytes, the low half first.
 */
#ifndef M_SIM_H
#define M_SIM_H

#include "t_x64.h"

typedef struct {
    uint64_t v; /* the value */
    uint64_t d; /* its defined bits; for a flags value, the defined T_* bits */
    uint64_t vh, dh; /* an xmm register's bits 64 - 127, the same way */
} m_simval;

typedef enum {
    M_SIM_NEXT,        /* go on with the next instruction */
    M_SIM_BRANCH,      /* jump or taken branch: go to `block` */
    M_SIM_RET,         /* return */
    M_SIM_CALL,        /* a call: the caller handles it (symbol or address in `target`) */
    M_SIM_DIVIDE,      /* #DE: division by zero or a quotient that does not fit */
    M_SIM_INVALID_OP,  /* #UD (ud2) */
    M_SIM_UNDEF,       /* read bits that are not defined */
    M_SIM_MEMORY,      /* the memory callback refused an access */
    M_SIM_UNSUPPORTED, /* an op, form or operand the simulator does not run */
    M_SIM_LIMIT,       /* m_sim_run: the step limit */
    M_SIM_TRAP,        /* a call handler ended the run with a trap (its code in `addr`) */
    M_SIM_TAIL,        /* a tail jump to `target`: the caller runs it in place of this function */
} m_simstop;

typedef struct m_simstate m_simstate;
struct m_simstate {
    const m_mod *m;
    const m_func *f;
    m_simval p[T_NPREGS]; /* physical registers */
    m_simval *v;          /* virtual registers, f->vregs.len of them */
    uint64_t flags, fdef; /* the machine's flags (T_* bits) and which are defined */
    /* memory: load or store n bytes (1, 2, 4, 8) little-endian; false refuses the access */
    void *ctx;
    bool (*load)(void *ctx, uint64_t addr, unsigned n, uint64_t *out);
    bool (*store)(void *ctx, uint64_t addr, unsigned n, uint64_t val);
    /* optional: memory that keeps which of its bits are defined (def: a mask like m_simval.d).
     * When given, every load and store goes through these instead, a load of undefined bits
     * stops, and an 8-byte mov or xchg copies undefined bits as undefined (the machine copies
     * whatever is there: a spill of a value whose upper bits were never written) rather than
     * stopping; any other read of them still stops. Register to register, an 8-byte mov or
     * xchg does so with or without these. */
    bool (*load_d)(void *ctx, uint64_t addr, unsigned n, uint64_t *out, uint64_t *def);
    bool (*store_d)(void *ctx, uint64_t addr, unsigned n, uint64_t val, uint64_t def);
    uint64_t (*symaddr)(void *ctx, uint32_t sym);  /* address of a symbol, for memory operands */
    uint64_t (*slotaddr)(void *ctx, uint32_t slot);
    /* filled by a stop */
    uint32_t block;     /* M_SIM_BRANCH */
    uint32_t target;    /* M_SIM_CALL: the symbol, or M_NONE with `addr` */
    uint64_t addr;
    const char *why;    /* a short reason for M_SIM_UNDEF, M_SIM_MEMORY, M_SIM_UNSUPPORTED */
    /* m_sim_run: a call to `sym` (or to `addr` when sym is M_NONE). `regs` are the registers
     * as the call found them (its arguments among them); in s->p the registers the row
     * clobbers are already undefined. The handler writes its results into s->p and returns
     * M_SIM_NEXT, or another stop to end the run (M_SIM_TRAP for a trap). */
    m_simstop (*call)(void *ctx, m_simstate *s, const m_simval *regs, uint32_t sym, uint64_t addr);
    uint64_t steps;     /* instructions run by m_sim_run */
    uint32_t at_block, at_inst; /* where the run stopped */
};

/* Runs one instruction. */
m_simstop m_sim_inst(m_simstate *s, const m_inst *in);

/* Runs the function from its entry block until it returns or stops, at most `limit`
 * instructions. The arguments are read from the physical registers `args` names; a return
 * leaves its results in the physical registers its uses name. Before allocation, a jump's
 * passed values are copied to the target's parameters all at once (read all, then write);
 * a call's further operands move values to and from their fixed registers. s->v must hold
 * f->vregs.len values; the caller sets s->p and the callbacks. */
m_simstop m_sim_run(m_simstate *s, uint64_t limit);

/* Flags in the hardware's RFLAGS layout and back (bits CF 0, PF 2, AF 4, ZF 6, SF 7, OF 11). */
uint64_t m_sim_rflags(uint64_t tflags);
uint64_t m_sim_tflags(uint64_t rflags);

/* Whether condition code cc holds for the flags (T_* bits). */
bool m_sim_cc(unsigned cc, uint64_t flags);

#endif /* M_SIM_H */
