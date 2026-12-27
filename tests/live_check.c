/* live_check.c - liveness against its definition (see live_check.h).
 *
 * For one vreg at a time: its events (uses and defs, by block and position, read from the
 * operands here, not by m_live), then which block entries it is live at — a block whose
 * first event is a use, or one with no event at all from which a path reaches such a block
 * (found by searching back from those blocks through eventless ones) — and then, at any
 * position, the first event after it in its block decides, or failing one, the entries of
 * the block's successors.
 */
#include "live_check.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t v, b, pos;
    bool def;
} ev;

typedef struct {
    const m_mod *m;
    const m_func *f;
    const m_live *l;
    uint32_t nb;
    uint32_t *nsucc, (*succ)[2];
    uint32_t *npred, *pfirst, *preds;
    ev *evs; /* all events, grouped by vreg */
    uint32_t nev, *efirst, *ecount;
    /* for the vreg being checked */
    const ev *ve;
    uint32_t nve;
    int8_t *top;     /* by block: the first event from its entry: 1 use, 0 def, -1 none */
    bool *entry;     /* by block: live at its entry */
    uint32_t *queue;
    uint32_t *block_at; /* by slot: the block */
} ck;

static unsigned row_flags(const ck *c, const m_inst *in) {
    const m_instdesc *d = m_desc(c->m->target, in->op);
    return d ? d->flags : 0;
}

/* Calls back for each event of the function: its own reading of what each operand means. */
static void each_event(ck *c, void (*fn)(ck *, const ev *)) {
    for (uint32_t b = 0; b < c->nb; b++) {
        const m_block *bk = m_func_block(c->f, b);
        for (uint32_t j = 0; j < bk->nparams; j++)
            fn(c, &(ev){m_func_pool(c->f, bk->params + j), b, c->l->block_from[b] + 3, true});
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(c->f, i)->next) {
            const m_inst *in = m_func_inst(c->f, i);
            uint32_t base = 4 * c->l->inst_slot[i];
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(c->f, in->ops + k);
                if ((o->kind == M_OK_REG && !o->phys) || o->kind == M_OK_FLAGS) {
                    if (o->role == M_DEF) fn(c, &(ev){o->reg, b, base + (o->when == M_EARLY ? 1 : 3), true});
                    else fn(c, &(ev){o->reg, b, base + (o->when == M_EARLY ? 0 : 2), false});
                } else if (o->kind == M_OK_MEM) {
                    const m_mem *mm = m_func_mem(c->f, o->reg);
                    if (mm->base != M_NONE && !mm->base_phys) fn(c, &(ev){mm->base, b, base, false});
                    if (mm->index != M_NONE && !mm->index_phys) fn(c, &(ev){mm->index, b, base, false});
                } else if (o->kind == M_OK_BLOCK) {
                    for (uint32_t j = 0; j < o->nargs; j++) fn(c, &(ev){m_func_pool(c->f, o->args + j), b, base, false});
                }
            }
        }
    }
}

static void count_ev(ck *c, const ev *e) {
    if (e->v < c->l->nvregs) c->ecount[e->v]++;
}

static void place_ev(ck *c, const ev *e) {
    if (e->v < c->l->nvregs) c->evs[c->efirst[e->v] + c->ecount[e->v]++] = *e;
}

/* The first event of the vreg being checked at or after p in block b: 1 live (a use, or
 * anything at p itself: a def at p starts the value there), 0 dead (a def after p), -1 none.
 * A use and a def never share a position (uses at 4s and 4s + 2, defs at 4s + 1 and 4s + 3). */
static int first_event(const ck *c, uint32_t b, uint32_t p) {
    uint32_t best = UINT32_MAX;
    bool def = false;
    for (uint32_t e = 0; e < c->nve; e++)
        if (c->ve[e].b == b && c->ve[e].pos >= p && c->ve[e].pos < best) {
            best = c->ve[e].pos;
            def = c->ve[e].def;
        }
    if (best == UINT32_MAX) return -1;
    return best == p || !def ? 1 : 0;
}

/* Loads vreg v: its events and the block entries it is live at. */
static void load(ck *c, uint32_t v) {
    c->ve = c->evs + c->efirst[v];
    c->nve = c->ecount[v];
    uint32_t qn = 0;
    for (uint32_t b = 0; b < c->nb; b++) {
        c->top[b] = (int8_t)first_event(c, b, c->l->block_from[b]);
        c->entry[b] = c->top[b] == 1;
        if (c->entry[b]) c->queue[qn++] = b;
    }
    while (qn) { /* back through blocks with no event of v */
        uint32_t t = c->queue[--qn];
        for (uint32_t k = 0; k < c->npred[t]; k++) {
            uint32_t q = c->preds[c->pfirst[t] + k];
            if (c->top[q] == -1 && !c->entry[q]) {
                c->entry[q] = true;
                c->queue[qn++] = q;
            }
        }
    }
}

static bool live_by_paths(const ck *c, uint32_t p) {
    if (p >= c->l->npos) return false;
    uint32_t b = c->block_at[p / 4];
    if (b == M_NONE) return false;
    int e = first_event(c, b, p);
    if (e >= 0) return e == 1;
    for (uint32_t s = 0; s < c->nsucc[b]; s++)
        if (c->entry[c->succ[b][s]]) return true;
    return false;
}

unsigned live_check(const m_mod *m, const m_func *f, const m_live *l, uint64_t budget, FILE *err) {
    ck c = {.m = m, .f = f, .l = l, .nb = f->blocks.len};
    unsigned bad = 0;
#define BAD(...)                                                                            \
    do {                                                                                    \
        if (bad++ < 5 && err) fprintf(err, "live_check: " __VA_ARGS__);                    \
    } while (0)
    uint32_t nslots = l->npos / 4 + 1;
    c.nsucc = calloc(c.nb + 1, sizeof *c.nsucc);
    c.succ = calloc(c.nb + 1, sizeof *c.succ);
    c.npred = calloc(c.nb + 1, sizeof *c.npred);
    c.pfirst = calloc(c.nb + 1, sizeof *c.pfirst);
    c.preds = calloc(2 * c.nb + 1, sizeof *c.preds);
    c.efirst = calloc(l->nvregs + 1, sizeof *c.efirst);
    c.ecount = calloc(l->nvregs + 1, sizeof *c.ecount);
    c.top = calloc(c.nb + 1, sizeof *c.top);
    c.entry = calloc(c.nb + 1, sizeof *c.entry);
    c.queue = calloc(c.nb + 1, sizeof *c.queue);
    c.block_at = malloc(nslots * sizeof *c.block_at);
    if (!c.nsucc || !c.succ || !c.npred || !c.pfirst || !c.preds || !c.efirst || !c.ecount || !c.top || !c.entry ||
        !c.queue || !c.block_at)
        abort();
    for (uint32_t s = 0; s < nslots; s++) c.block_at[s] = M_NONE;
    for (uint32_t b = 0; b < c.nb; b++) {
        for (uint32_t s = l->block_from[b] / 4; s < l->block_to[b] / 4 && s < nslots; s++) c.block_at[s] = b;
        const m_block *bk = m_func_block(f, b);
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (!(row_flags(&c, in) & (M_IF_COND | M_IF_JUMP))) continue;
            for (uint32_t k = 0; k < in->nops; k++) {
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                if (o->kind == M_OK_BLOCK && c.nsucc[b] < 2) c.succ[b][c.nsucc[b]++] = o->reg;
            }
        }
    }
    for (uint32_t b = 0; b < c.nb; b++)
        for (uint32_t s = 0; s < c.nsucc[b]; s++) c.npred[c.succ[b][s]]++;
    for (uint32_t b = 0, t = 0; b < c.nb; b++) {
        c.pfirst[b] = t;
        t += c.npred[b];
        c.npred[b] = 0;
    }
    for (uint32_t b = 0; b < c.nb; b++)
        for (uint32_t s = 0; s < c.nsucc[b]; s++) {
            uint32_t t = c.succ[b][s];
            c.preds[c.pfirst[t] + c.npred[t]++] = b;
        }
    /* the order: every block once, the entry first, a reachable block after a reachable
     * predecessor, the blocks the entry cannot reach after all the others */
    bool *placed = calloc(c.nb + 1, sizeof *placed), *reach = calloc(c.nb + 1, sizeof *reach);
    if (!placed || !reach) abort();
    if (c.nb) {
        uint32_t qn = 0;
        reach[f->entry] = true;
        c.queue[qn++] = f->entry;
        while (qn) {
            uint32_t t = c.queue[--qn];
            for (uint32_t s = 0; s < c.nsucc[t]; s++)
                if (!reach[c.succ[t][s]]) {
                    reach[c.succ[t][s]] = true;
                    c.queue[qn++] = c.succ[t][s];
                }
        }
    }
    bool seen_unreached = false;
    if (l->norder != c.nb || (c.nb && l->order[0] != f->entry)) BAD("the order does not start at the entry or misses blocks\n");
    for (uint32_t k = 0; k < l->norder && k < c.nb; k++) {
        uint32_t b = l->order[k];
        if (b >= c.nb || placed[b]) {
            BAD("block %u is twice in the order\n", b);
            continue;
        }
        bool after_pred = false;
        for (uint32_t j = 0; j < c.npred[b]; j++) {
            uint32_t q = c.preds[c.pfirst[b] + j];
            after_pred |= placed[q] && reach[q];
        }
        if (reach[b] && !after_pred && b != f->entry) BAD("block %u comes before all its predecessors\n", b);
        if (reach[b] && seen_unreached) BAD("block %u comes after a block the entry cannot reach\n", b);
        seen_unreached |= !reach[b];
        placed[b] = true;
        const m_block *bk = m_func_block(f, b);
        uint32_t last = l->block_from[b] / 4;
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            if (l->inst_slot[i] != last + 1) BAD("block %u: slots do not rise by one\n", b);
            last = l->inst_slot[i];
        }
        if (l->block_to[b] != 4 * (last + 1)) BAD("block %u: its end is not after its last slot\n", b);
    }
    /* reverse postorder: an edge going back in the order closes a cycle (its target reaches
     * its source); a preorder or any other order after a predecessor fails this */
    uint32_t *rank = calloc(c.nb + 1, sizeof *rank);
    bool *seen = calloc(c.nb + 1, sizeof *seen);
    if (!rank || !seen) abort();
    for (uint32_t k = 0; k < l->norder && k < c.nb; k++)
        if (l->order[k] < c.nb) rank[l->order[k]] = k;
    for (uint32_t u = 0; u < c.nb; u++)
        for (uint32_t s = 0; s < c.nsucc[u] && reach[u]; s++) {
            uint32_t w = c.succ[u][s];
            if (rank[w] > rank[u]) continue;
            memset(seen, 0, c.nb * sizeof *seen); /* does w reach u? */
            uint32_t qn = 0;
            bool found = w == u;
            seen[w] = true;
            c.queue[qn++] = w;
            while (qn && !found) {
                uint32_t t = c.queue[--qn];
                for (uint32_t z = 0; z < c.nsucc[t]; z++) {
                    uint32_t y = c.succ[t][z];
                    if (y == u) found = true;
                    if (!seen[y]) {
                        seen[y] = true;
                        c.queue[qn++] = y;
                    }
                }
            }
            if (!found) BAD("edge b%u -> b%u goes back in the order but closes no cycle\n", u, w);
        }
    free(rank);
    free(seen);
    free(placed);
    free(reach);
    /* the events of every vreg, grouped */
    each_event(&c, count_ev);
    uint32_t total = 0;
    for (uint32_t v = 0; v < l->nvregs; v++) {
        c.efirst[v] = total;
        total += c.ecount[v];
        c.ecount[v] = 0;
    }
    c.evs = malloc((total + 1) * sizeof *c.evs);
    if (!c.evs) abort();
    each_event(&c, place_ev);
    uint32_t *calls = malloc((f->insts.len + 1) * sizeof *calls), ncalls = 0, *upos = malloc((total + 1) * sizeof *upos);
    if (!calls || !upos) abort();
    for (uint32_t i = 0; i < f->insts.len; i++)
        if (row_flags(&c, m_func_inst(f, i)) & M_IF_CALL) calls[ncalls++] = l->inst_slot[i];
    /* every vreg: at every position (or near its events and the blocks' edges), the block
     * sets, the call crossings and the use count */
    uint64_t pairs = (uint64_t)l->nvregs * l->npos;
    for (uint32_t v = 0; v < l->nvregs; v++) {
        load(&c, v);
        /* its uses: the same positions, ascending */
        uint32_t uses = 0;
        for (uint32_t e = 0; e < c.nve; e++)
            if (!c.ve[e].def) upos[uses++] = c.ve[e].pos;
        for (uint32_t i = 1; i < uses; i++)
            for (uint32_t j = i; j > 0 && upos[j - 1] > upos[j]; j--) {
                uint32_t t = upos[j];
                upos[j] = upos[j - 1];
                upos[j - 1] = t;
            }
        if (uses != l->ucount[v]) BAD("v%u has %u uses, m_live counts %u\n", v, uses, l->ucount[v]);
        else
            for (uint32_t i = 0; i < uses; i++)
                if (l->uses[l->ufirst[v] + i] != upos[i]) {
                    BAD("v%u: use %u at %u, m_live says %u\n", v, i, upos[i], l->uses[l->ufirst[v] + i]);
                    break;
                }
        /* its ranges: each nonempty, in order, with a gap between two */
        for (uint32_t i = 0; i < l->rcount[v]; i++) {
            const m_range *r = &l->ranges[l->rfirst[v] + i];
            if (r->start >= r->end || r->end > l->npos) BAD("v%u: range %u is [%u, %u)\n", v, i, r->start, r->end);
            if (i && r[-1].end >= r->start) BAD("v%u: ranges %u and %u touch or overlap\n", v, i - 1, i);
        }
        for (uint32_t b = 0; b < c.nb; b++) {
            bool in = c.entry[b], out = false;
            for (uint32_t s = 0; s < c.nsucc[b]; s++) out |= c.entry[c.succ[b][s]];
            if (in != m_live_in(l, b, v)) BAD("v%u live in at b%u: by paths %d, m_live %d\n", v, b, in, !in);
            if (out != m_live_out(l, b, v)) BAD("v%u live out at b%u: by paths %d, m_live %d\n", v, b, out, !out);
        }
        if (pairs <= budget) {
            for (uint32_t p = 0; p < l->npos; p++) {
                bool want = live_by_paths(&c, p);
                if (want != m_live_at(l, v, p)) BAD("v%u at %u: by paths %d, m_live %d\n", v, p, want, !want);
            }
        } else {
            for (uint32_t b = 0; b < c.nb; b++) {
                uint32_t edge[4] = {l->block_from[b], l->block_from[b] + 3, l->block_to[b] - 1, l->block_to[b] - 2};
                for (unsigned k = 0; k < 4; k++)
                    if (live_by_paths(&c, edge[k]) != m_live_at(l, v, edge[k])) BAD("v%u at %u (a block edge) differs\n", v, edge[k]);
            }
            for (uint32_t e = 0; e < c.nve; e++)
                for (int d = -1; d <= 1; d++) {
                    uint32_t p = c.ve[e].pos + (uint32_t)d;
                    if (live_by_paths(&c, p) != m_live_at(l, v, p)) BAD("v%u at %u (near an event) differs\n", v, p);
                }
        }
        bool crosses = false;
        for (uint32_t k = 0; k < ncalls && !crosses; k++)
            crosses = live_by_paths(&c, 4 * calls[k] + 1) && live_by_paths(&c, 4 * calls[k] + 3);
        if (crosses != l->crosses_call[v]) BAD("v%u crosses a call: by paths %d, m_live %d\n", v, crosses, !crosses);
    }
    free(calls);
    free(upos);
    free(c.evs);
    free(c.efirst);
    free(c.ecount);
    free(c.nsucc);
    free(c.succ);
    free(c.npred);
    free(c.pfirst);
    free(c.preds);
    free(c.top);
    free(c.entry);
    free(c.queue);
    free(c.block_at);
    return bad;
#undef BAD
}
