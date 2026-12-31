/* g_gen.h - random G-IR modules for tests. Built into the tests only, not the library.
 *
 * g_gen_mod builds, from one seed, a module that passes g_verify and whose every function,
 * run with any arguments, ends: it returns or traps, and never breaks the memory
 * precondition, never meets a false `.nt` proof and never calls outside the module.
 *
 *   - Loops count up to a constant, and a function calls only functions made before it,
 *     so every run ends; the generator bounds the nodes a call may run (G_GEN_MAX_COST).
 *   - Memory is read and written only at constant places inside a slot or the module's
 *     data, aligned as the access says; memcpy ranges never overlap.
 *   - A `.nt` form appears only where its proof holds: div / rem by a value made odd and
 *     positive, fcvt of a value made a number between -100 and 100.
 *   - Traps come from div / rem, fcvt, trapif on a rare condition and arms that end in
 *     trap behind one.
 *
 * Functions take only integers and floats (and the state token), so a host can call any
 * of them with random words. A NaN's sign and payload are open in G-IR, so every float stored
 * and every float bitcast to an integer is first made +qNaN if it is a NaN: no NaN's bits
 * reach memory or an integer, and implementations that pick other NaNs still agree there. The same seed and options give the same module, so the same
 * text, on every machine.
 */
#ifndef G_GEN_H
#define G_GEN_H

#include "g_ir.h"

/* The most nodes the generator lets one call of a generated function run. */
#define G_GEN_MAX_COST 20000u

typedef struct {
    unsigned ptr_bits;  /* 32 or 64; 0: the seed chooses, mostly 64 */
    unsigned max_funcs; /* 1 or more; 0: 4 */
    unsigned max_stmts; /* statements per region, 1 or more; 0: 10 */
    unsigned max_depth; /* regions inside a function, 0: 3 */
    unsigned ints_only; /* 1: integers up to 64 bits only, no floats, no atomics; 0: everything */
    unsigned floats;    /* 1 (without ints_only): integers up to 64 bits, floats and atomics; no i128 */
    unsigned lanes;     /* 1 (without ints_only): 128-bit lanes too, as values, parameters, results and in memory */
    unsigned swaps;     /* 1: now and then a swapctx to its own place, with all that lives across it */
    unsigned max_params; /* parameters of a function, up to 10; 0: 4 */
    unsigned max_results; /* results of a function (not counting the state token), up to 10; 0: 3 */
} g_gen_opts;

/* What the generator put in a module, for a test to see that it covers the operations. */
typedef struct {
    uint32_t ops[G_OP_COUNT]; /* nodes per operation */
    uint32_t nt;              /* `.nt` nodes */
} g_gen_stats;

/* Initialises m (free it with g_mod_free whatever the result) and builds a module from
 * seed. opts and stats may be null. G_ERR_INVALID_ARG for options out of range. */
[[nodiscard]] g_err g_gen_mod(g_mod *m, uint64_t seed, const g_gen_opts *opts, g_gen_stats *stats);

#endif /* G_GEN_H */
