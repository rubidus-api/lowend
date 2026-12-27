/* live_check.h - liveness checked against its definition, path by path (tests only).
 *
 * A value is live at a position when some path from there meets a use of it before a def
 * (a def at that very position counts as live). live_check walks the paths forward for each
 * value and position it checks, with its own reading of operands and successors, and
 * compares m_live's answers: m_live_at, the block sets, the call crossings, the use counts,
 * and the order (every block once, the entry first, each reachable block after one of its
 * predecessors, slots rising through each block).
 */
#ifndef LIVE_CHECK_H
#define LIVE_CHECK_H

#include "m_live.h"

#include <stdio.h>

/* The number of disagreements (the first few are described on err). Checks every position
 * of every vreg when that is at most `budget` pairs, else positions near each vreg's events
 * and the blocks' edges. */
unsigned live_check(const m_mod *m, const m_func *f, const m_live *l, uint64_t budget, FILE *err);

#endif /* LIVE_CHECK_H */
