/* alloc_test.c - the register allocator's parts, starting with liveness.
 *
 * Liveness (m_live): small random x86-64 M-IR functions — up to eight blocks with parameters,
 * jumps passing values, conditional branches, loops, blocks the entry cannot reach, calls,
 * memory operands, early defs, late uses, flags and vregs defined twice — each checked at every
 * position against the paths (live_check), and a hand-made one whose intervals are known.
 *
 * The allocation checker (m_check): hand-made allocations of four small functions (a call, a
 * loop whose parameters swap, a join, an early def beside a late use) and one with everything
 * spilled, each accepted and its allocated function passing the verifier; then twenty-five
 * allocations, each one step away from a good one, each refused for the rule it breaks.
 */
#include "l_late.h"
#include "l_x64_frame.h"
#include "live_check.h"
#include "m_alloc.h"
#include "m_check.h"
#include "m_live.h"
#include "m_moves.h"
#include "m_sim.h"
#include "t_x64.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static long checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);          \
        }                                                                                   \
    } while (0)

static g_err to_stderr(g_sink *s, const char *p, size_t n) {
    (void)s;
    fwrite(p, 1, n, stderr);
    return G_OK;
}

static uint64_t rng;
static uint32_t below(uint32_t n) {
    uint64_t z = (rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    z ^= z >> 31;
    return n ? (uint32_t)(z % n) : 0;
}

typedef struct {
    m_mod *m;
    m_func *f;
    uint32_t vregs[256], nv;
} rf;

static uint32_t fresh(rf *r) {
    if (r->nv && below(8) == 0) return r->vregs[below(r->nv)]; /* defined again: m_live does not need SSA */
    uint32_t v = 0;
    CHECK(m_vreg_new(r->m, r->f, M_RC_INT, 8, &v) == G_OK);
    if (r->nv < 256) r->vregs[r->nv++] = v;
    return v;
}

/* Any value made so far (defined anywhere, or not yet: liveness does not care), or a new one. */
static uint32_t any(rf *r) { return r->nv ? r->vregs[below(r->nv)] : fresh(r); }

static void emit(rf *r, uint32_t b, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n) {
    CHECK(m_emit(r->m, r->f, b, op, w, cc, ops, n, M_NONE, nullptr) == G_OK);
}

static m_opnd mem(rf *r, uint32_t base) {
    m_mem mm = {.base = base, .index = below(3) == 0 ? any(r) : M_NONE, .scale = 1, .sym = M_NONE, .slot = M_NONE};
    uint32_t k = 0;
    CHECK(m_mem_new(r->m, r->f, &mm, &k) == G_OK);
    return m_memop(k);
}

static void random_func(m_mod *m, uint32_t sym, m_func **out) {
    rf r = {m, nullptr, {0}, 0};
    CHECK(m_func_new(m, sym, &r.f) == G_OK);
    uint32_t nb = 1 + below(8), blocks[8], nparams[8];
    blocks[0] = r.f->entry;
    for (uint32_t b = 1; b < nb; b++) CHECK(m_block_new(m, r.f, &blocks[b]) == G_OK);
    for (uint32_t b = 0; b < nb; b++) {
        nparams[b] = b == 0 ? 0 : below(3);
        for (uint32_t k = 0; k < nparams[b]; k++) CHECK(m_block_param(m, r.f, blocks[b], fresh(&r)) == G_OK);
    }
    for (uint32_t b = 0; b < nb; b++) {
        uint32_t bb = blocks[b];
        for (uint32_t n = below(6); n-- > 0;) {
            uint32_t a = any(&r), c = any(&r);
            switch (below(8)) {
            case 0: emit(&r, bb, T_X64_ADD, 8, 0, (const m_opnd[]){m_reuse(m_def(fresh(&r), M_C_REG), 1), m_use(a, M_C_REG), m_use(c, M_C_REG)}, 3); break;
            case 1: emit(&r, bb, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(fresh(&r), M_C_REG), m_use(a, M_C_REG)}, 2); break;
            case 2: emit(&r, bb, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(fresh(&r), M_C_REG), mem(&r, a)}, 2); break;
            case 3: emit(&r, bb, T_X64_MOV, 8, 0, (const m_opnd[]){mem(&r, a), m_use(c, M_C_REG)}, 2); break;
            case 4: { /* a call; sometimes one argument read late, so live at the early def only */
                m_opnd u = m_fixed(m_use(c, M_C_REG), T_RSI);
                if (below(2)) u.when = M_LATE;
                emit(&r, bb, T_X64_CALL, 0, 0,
                     (const m_opnd[]){m_symop(sym), m_fixed(m_use(a, M_C_REG), T_RDI), u, m_fixed(m_def(fresh(&r), M_C_REG), T_RAX)}, 4);
                break;
            }
            case 5: { /* an early def beside a late use */
                m_opnd d = m_def(fresh(&r), M_C_REG), u = m_use(below(2) ? a : c, M_C_REG); /* maybe one vreg read early and late */
                d.when = M_EARLY;
                u.when = M_LATE;
                if (below(2)) emit(&r, bb, T_X64_ADD, 8, 0, (const m_opnd[]){d, m_use(a, M_C_REG), u}, 3);
                else emit(&r, bb, T_X64_ADD, 8, 0, (const m_opnd[]){d, u, m_use(a, M_C_REG)}, 3); /* the late use first */
                break;
            }
            case 6: { /* flags between two instructions */
                uint32_t fl = 0, s = 0;
                CHECK(m_vreg_new(m, r.f, M_RC_FLAGS, 0, &fl) == G_OK);
                CHECK(m_vreg_new(m, r.f, M_RC_INT, 1, &s) == G_OK);
                emit(&r, bb, T_X64_CMP, 8, 0, (const m_opnd[]){m_use(a, M_C_REG), m_use(c, M_C_REG), m_flags_def(fl)}, 3);
                emit(&r, bb, T_X64_SETCC, 1, T_CC_E, (const m_opnd[]){m_def(s, M_C_REG), m_flags_use(fl)}, 2);
                break;
            }
            default: /* a def nobody uses */
                emit(&r, bb, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(fresh(&r), M_C_REG), m_imm(1)}, 2);
                break;
            }
        }
        uint32_t how = below(4), t = blocks[below(nb)];
        uint32_t tb = 0;
        for (uint32_t k = 0; k < nb; k++)
            if (blocks[k] == t) tb = k;
        if (how == 0 || nb == 1) {
            emit(&r, bb, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(any(&r), M_C_REG), T_RAX)}, 1);
        } else {
            if (how == 1) { /* a branch first, to a block taking no values */
                uint32_t z = blocks[below(nb)], fl = 0, a = any(&r);
                bool none = true;
                for (uint32_t k = 0; k < nb; k++)
                    if (blocks[k] == z) none = nparams[k] == 0;
                if (none) {
                    CHECK(m_vreg_new(m, r.f, M_RC_FLAGS, 0, &fl) == G_OK);
                    emit(&r, bb, T_X64_TEST, 8, 0, (const m_opnd[]){m_use(a, M_C_REG), m_use(a, M_C_REG), m_flags_def(fl)}, 3);
                    emit(&r, bb, T_X64_JCC, 0, T_CC_NE, (const m_opnd[]){m_blockop(z, M_NONE, 0), m_flags_use(fl)}, 2);
                }
            }
            uint32_t args[2] = {any(&r), any(&r)}, first = M_NONE;
            if (nparams[tb]) CHECK(m_values(m, r.f, args, nparams[tb], &first) == G_OK);
            emit(&r, bb, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(t, first, nparams[tb])}, 1);
        }
    }
    *out = r.f;
}

/* A loop whose header takes (i, acc), with a back-edge block (a two-way block may not pass
 * values): the order is entry, head, exit, body, so n, read every round, has a hole at exit. */
static void test_known(void) {
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    uint32_t s = 0, head = 0, exit = 0, body = 0, n = 0, i0 = 0, a0 = 0, i = 0, acc = 0, i2 = 0, a2 = 0, fl = 0;
    m_func *f = nullptr;
    CHECK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK);
    CHECK(m_block_new(&m, f, &head) == G_OK && m_block_new(&m, f, &body) == G_OK && m_block_new(&m, f, &exit) == G_OK);
    uint32_t *vs[] = {&n, &i0, &a0, &i, &acc, &i2, &a2};
    for (unsigned k = 0; k < 7; k++) CHECK(m_vreg_new(&m, f, M_RC_INT, 8, vs[k]) == G_OK);
    CHECK(m_vreg_new(&m, f, M_RC_FLAGS, 0, &fl) == G_OK);
    CHECK(m_block_param(&m, f, head, i) == G_OK && m_block_param(&m, f, head, acc) == G_OK);
    /* entry: args n; i0 = 0; a0 = 0; jmp head(i0, a0) */
    CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(n, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(i0, M_C_REG), m_imm(0)}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(a0, M_C_REG), m_imm(0)}, 2, M_NONE, nullptr) == G_OK);
    uint32_t first = 0, first2 = 0;
    CHECK(m_values(&m, f, (const uint32_t[]){i0, a0}, 2, &first) == G_OK);
    CHECK(m_emit(&m, f, f->entry, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(head, first, 2)}, 1, M_NONE, nullptr) == G_OK);
    /* head(i, acc): a2 = acc + i; i2 = i + 1; cmp i2, n; jne body; jmp exit.  body: jmp head(i2, a2) */
    CHECK(m_emit(&m, f, head, T_X64_ADD, 8, 0, (const m_opnd[]){m_reuse(m_def(a2, M_C_REG), 1), m_use(acc, M_C_REG), m_use(i, M_C_REG)}, 3,
                 M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, head, T_X64_ADD, 8, 0, (const m_opnd[]){m_reuse(m_def(i2, M_C_REG), 1), m_use(i, M_C_REG), m_imm(1)}, 3, M_NONE,
                 nullptr) == G_OK);
    CHECK(m_emit(&m, f, head, T_X64_CMP, 8, 0, (const m_opnd[]){m_use(i2, M_C_REG), m_use(n, M_C_REG), m_flags_def(fl)}, 3, M_NONE,
                 nullptr) == G_OK);
    CHECK(m_emit(&m, f, head, T_X64_JCC, 0, T_CC_NE, (const m_opnd[]){m_blockop(body, M_NONE, 0), m_flags_use(fl)}, 2, M_NONE, nullptr) ==
          G_OK);
    CHECK(m_emit(&m, f, head, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(exit, M_NONE, 0)}, 1, M_NONE, nullptr) == G_OK);
    CHECK(m_values(&m, f, (const uint32_t[]){i2, a2}, 2, &first2) == G_OK);
    CHECK(m_emit(&m, f, body, T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(head, first2, 2)}, 1, M_NONE, nullptr) == G_OK);
    /* exit: ret a2 — a2 is defined in head, which dominates exit */
    CHECK(m_emit(&m, f, exit, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(a2, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
    g_sink diag = {.write = to_stderr, .err = G_OK};
    CHECK(m_verify_func(&m, f, false, &diag, nullptr) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    m_live l;
    CHECK(m_live_build(&m, f, &a, &l) == G_OK);
    CHECK(l.norder == 4 && l.order[0] == f->entry && l.order[1] == head && l.order[2] == exit && l.order[3] == body);
    /* n: from its def to head's end, then all of body; not in exit (a hole) */
    CHECK(l.rcount[n] == 2 && l.ranges[l.rfirst[n]].end == l.block_to[head]);
    CHECK(l.ranges[l.rfirst[n] + 1].start == l.block_from[body] && l.ranges[l.rfirst[n] + 1].end == l.block_to[body]);
    CHECK(m_live_in(&l, head, n) && m_live_out(&l, head, n) && !m_live_in(&l, exit, n) && m_live_in(&l, body, n));
    /* i and acc are parameters: not live into head, live from its entry slot's late def */
    CHECK(!m_live_in(&l, head, i) && m_live_at(&l, i, l.block_from[head] + 3) && !m_live_at(&l, i, l.block_from[head] + 2));
    /* a2 goes back round and out to exit: live out of head into both */
    CHECK(m_live_out(&l, head, a2) && m_live_in(&l, exit, a2) && m_live_in(&l, body, a2));
    /* the entry's own values are not live anywhere in the loop */
    CHECK(!m_live_in(&l, head, i0) && !m_live_in(&l, head, a0) && l.rcount[i0] == 1);
    /* i0 ends at the jump that passes it (an early use: its range ends right after) */
    uint32_t jslot = l.inst_slot[m_func_block(f, f->entry)->last];
    CHECK(m_live_at(&l, i0, m_pos(jslot, 0)) && !m_live_at(&l, i0, m_pos(jslot, 1)));
    CHECK(live_check(&m, f, &l, UINT64_MAX, stderr) == 0);
    g_arena_free(&a);
    m_mod_free(&m);
}

/* ---- the allocation checker ------------------------------------------------------------- */

#define LR(p) ((m_loc){M_LOC_REG, (p)})
#define LS(n) ((m_loc){M_LOC_SLOT, (n)}) /* spill slot n of the case */
#define LP(n) ((m_loc){7, (n)})          /* slot n of the function itself (no location) */

typedef struct {
    uint32_t inst, k;
    m_loc l;
} over; /* operand k of instruction inst (of f) is at l; k = OV_BASE + j or OV_INDEX + j: the base
          * or index register of memory operand j */
#define OV_BASE 100
#define OV_INDEX 200

typedef struct {
    uint32_t inst; /* inserted before this instruction of f */
    unsigned op;   /* T_X64_MOV a <- b, T_X64_XCHG a b, T_X64_ADD a += 0 (writes flags), T_X64_LEA a <- &b */
    m_loc a, b;
    unsigned width; /* 8 unless set */
} insn;

typedef struct {
    m_mod m;
    m_func *f, *f2;
    uint32_t sym_g;
    m_loc vloc[32]; /* by vreg: its location unless an over says otherwise */
    over ov[16];
    uint32_t nov;
    insn ins[32];
    uint32_t nins;
    uint32_t nspill;
    uint64_t spill_size;
    uint32_t skip;        /* an instruction of f left out of f2, or M_NONE */
    uint32_t origin[128]; /* by instruction of f2 */
    uint32_t at2[64];     /* by instruction of f: its place in f2 */
    m_loc ploc[64];
} acase;

static void case_init(acase *c) {
    memset(c, 0, sizeof *c);
    CHECK(m_mod_init(&c->m, t_x64_target()) == G_OK);
    uint32_t s = 0;
    CHECK(m_mod_sym(&c->m, "f", 1, M_SK_FUNC, &s) == G_OK && m_func_new(&c->m, s, &c->f) == G_OK);
    CHECK(m_mod_sym(&c->m, "g", 1, M_SK_FUNC, &c->sym_g) == G_OK);
    c->spill_size = 8;
    c->skip = M_NONE;
}

static void ov(acase *c, uint32_t inst, uint32_t k, m_loc l) { c->ov[c->nov++] = (over){inst, k, l}; }
static void ins(acase *c, uint32_t inst, unsigned op, m_loc a, m_loc b) { c->ins[c->nins++] = (insn){inst, op, a, b, 8}; }

static uint32_t vr(acase *c) {
    uint32_t v = 0;
    CHECK(m_vreg_new(&c->m, c->f, M_RC_INT, 8, &v) == G_OK);
    return v;
}

static uint32_t put(acase *c, uint32_t b, unsigned op, unsigned cc, const m_opnd *ops, uint32_t n) {
    uint32_t at = 0;
    CHECK(m_emit(&c->m, c->f, b, op, op == M_OP_ARGS ? 0 : (op == T_X64_JMP || op == T_X64_JCC || op == T_X64_CALL || op == T_X64_RET) ? 0 : 8, cc,
                 ops, n, M_NONE, &at) == G_OK);
    return at;
}

static m_opnd at_loc(acase *c, m_opnd o, m_loc l) {
    if (l.kind == M_LOC_REG) { /* allocated: a register operand is fixed to its register */
        o.phys = 1;
        o.reg = l.index;
        o.cons = M_C_FIXED;
        o.fixed = (uint8_t)l.index;
        return o;
    }
    m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = l.kind == 7 ? l.index : c->f->slots.len + l.index};
    uint32_t k = 0;
    CHECK(m_mem_new(&c->m, c->f2, &mm, &k) == G_OK);
    return m_memop(k);
}

static m_loc loc_for(const acase *c, uint32_t inst, uint32_t k, uint32_t v) {
    for (uint32_t j = 0; j < c->nov; j++)
        if (c->ov[j].inst == inst && c->ov[j].k == k) return c->ov[j].l;
    return c->vloc[v];
}

static void put2(acase *c, uint32_t b, unsigned op, unsigned w, unsigned cc, const m_opnd *ops, uint32_t n, uint32_t orig) {
    uint32_t at = 0;
    CHECK(m_emit(&c->m, c->f2, b, op, w, cc, ops, n, M_NONE, &at) == G_OK);
    if (at < 128) c->origin[at] = orig;
    if (orig != M_NONE && orig < 64) c->at2[orig] = at;
}

static void put_inserted(acase *c, uint32_t b, const insn *x) {
    m_opnd da = at_loc(c, m_def(0, M_C_REG), x->a), ub = at_loc(c, m_use(0, M_C_REG), x->b);
    switch (x->op) {
    case T_X64_MOV: put2(c, b, T_X64_MOV, x->width, 0, (const m_opnd[]){da, ub}, 2, M_NONE); break;
    case T_X64_LEA: put2(c, b, T_X64_LEA, 8, 0, (const m_opnd[]){da, ub}, 2, M_NONE); break;
    case T_X64_XCHG: {
        m_opnd db = at_loc(c, m_def(0, M_C_REG), x->b), ua = at_loc(c, m_use(0, M_C_REG), x->a);
        put2(c, b, T_X64_XCHG, 8, 0, (const m_opnd[]){da, db, ua, ub}, 4, M_NONE);
        break;
    }
    default: { /* add a, 0 */
        m_opnd ua = at_loc(c, m_use(0, M_C_REG), x->a);
        put2(c, b, T_X64_ADD, 8, 0, (const m_opnd[]){da, ua, m_imm(0)}, 3, M_NONE);
        break;
    }
    }
}

/* Builds f2, origin and the parameters' locations from the case's tables. */
static void apply(acase *c) {
    const m_func *f = c->f;
    uint32_t s2 = 0;
    CHECK(m_mod_sym(&c->m, "f2", 2, M_SK_FUNC, &s2) == G_OK && m_func_new(&c->m, s2, &c->f2) == G_OK);
    m_func *f2 = c->f2;
    for (uint32_t b = 1; b < f->blocks.len; b++) {
        uint32_t nb = 0;
        CHECK(m_block_new(&c->m, f2, &nb) == G_OK && nb == b);
    }
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        uint32_t x = 0;
        CHECK(m_vreg_new(&c->m, f2, (m_rclass)m_func_vreg(f, v)->cls, m_func_vreg(f, v)->width, &x) == G_OK);
    }
    for (uint32_t s = 0; s < f->slots.len; s++) {
        uint32_t x = 0;
        CHECK(m_slot_new(&c->m, f2, m_func_slot(f, s)->size, m_func_slot(f, s)->align, &x) == G_OK);
    }
    for (uint32_t s = 0; s < c->nspill; s++) {
        uint32_t x = 0;
        CHECK(m_slot_new(&c->m, f2, c->spill_size, 8, &x) == G_OK);
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
        const m_block *bk = m_func_block(f, b);
        for (uint32_t j = 0; j < bk->nparams; j++) {
            m_loc l = c->vloc[m_func_pool(f, bk->params + j)];
            if (l.kind == M_LOC_SLOT) l.index += f->slots.len;
            c->ploc[bk->params + j] = l;
        }
        for (uint32_t i = bk->first; i != M_NONE; i = m_func_inst(f, i)->next) {
            for (uint32_t x = 0; x < c->nins; x++)
                if (c->ins[x].inst == i) put_inserted(c, b, &c->ins[x]);
            if (i == c->skip) continue;
            const m_inst *in = m_func_inst(f, i);
            m_opnd ops[8];
            for (uint32_t k = 0; k < in->nops && k < 8; k++) {
                m_opnd o = *m_func_opnd(f, in->ops + k);
                if (o.kind == M_OK_REG && !o.phys) o = at_loc(c, o, loc_for(c, i, k, o.reg));
                else if (o.kind == M_OK_BLOCK) o.args = M_NONE, o.nargs = 0;
                else if (o.kind == M_OK_MEM) {
                    m_mem mm = *m_func_mem(f, o.reg);
                    if (mm.base != M_NONE) mm.base = loc_for(c, i, OV_BASE + k, mm.base).index, mm.base_phys = 1;
                    if (mm.index != M_NONE) mm.index = loc_for(c, i, OV_INDEX + k, mm.index).index, mm.index_phys = 1;
                    uint32_t k2 = 0;
                    CHECK(m_mem_new(&c->m, f2, &mm, &k2) == G_OK);
                    o.reg = k2;
                }
                ops[k] = o;
            }
            put2(c, b, in->op, in->width, in->cc, ops, in->nops, i);
        }
    }
}

static g_err sink_to(g_sink *s, const char *p, size_t n);
static g_sink quiet = {.write = sink_to, .err = G_OK};
static bool loud;
static g_err sink_to(g_sink *s, const char *p, size_t n) {
    (void)s;
    if (loud) fwrite(p, 1, n, stderr);
    return G_OK;
}

/* A call: a lives across it in spill slot 0 and is read from there. */
static void case_call(acase *c, int brk) {
    uint32_t a = vr(c), b = vr(c), cc = vr(c), r = vr(c), d = vr(c), e = c->f->entry, ps = 0;
    CHECK(m_slot_new(&c->m, c->f, 16, 8, &ps) == G_OK);
    uint32_t i0 = put(c, e, M_OP_ARGS, 0, (const m_opnd[]){m_fixed(m_def(a, M_C_ANY), T_RDI), m_fixed(m_def(b, M_C_ANY), T_RSI)}, 2);
    uint32_t i1 = put(c, e, T_X64_ADD, 0, (const m_opnd[]){m_reuse(m_def(cc, M_C_REG), 1), m_use(a, M_C_REG), m_use(b, M_C_REG)}, 3);
    uint32_t i2 = put(c, e, T_X64_CALL, 0,
                      (const m_opnd[]){m_symop(c->sym_g), m_fixed(m_use(cc, M_C_REG), T_RDI), m_fixed(m_def(r, M_C_REG), T_RAX)}, 3);
    uint32_t i3 = put(c, e, T_X64_ADD, 0, (const m_opnd[]){m_reuse(m_def(d, M_C_REG), 1), m_use(r, M_C_REG), m_use(a, M_C_ANY)}, 3);
    (void)put(c, e, T_X64_RET, 0, (const m_opnd[]){m_fixed(m_use(d, M_C_REG), T_RAX)}, 1);
    c->vloc[a] = LS(0), c->vloc[b] = LR(T_RSI), c->vloc[cc] = LR(T_RDI), c->vloc[r] = LR(T_RAX), c->vloc[d] = LR(T_RAX);
    c->nspill = 1;
    ov(c, i0, 0, LR(T_RDI));
    ov(c, i1, 1, LR(T_RDI));
    if (brk != 1 && brk != 101) ins(c, i1, T_X64_MOV, LS(0), LR(T_RDI));
    switch (brk) {
    case 1: /* a kept in rcx, which the call breaks */
    case 101: /* a kept in rbx, which the call keeps: fine */
        ins(c, i1, T_X64_MOV, LR(brk == 1 ? T_RCX : T_RBX), LR(T_RDI));
        ov(c, i3, 2, LR(brk == 1 ? T_RCX : T_RBX));
        break;
    case 2: ov(c, i2, 1, LR(T_RSI)); break;     /* the argument not in its fixed register */
    case 3: ov(c, i1, 0, LR(T_RAX)); break;     /* the sum not in the register of a, which it reuses */
    case 4:                                       /* b moved into r11, which is reserved */
        ins(c, i1, T_X64_MOV, LR(T_R11), LR(T_RSI));
        ov(c, i1, 2, LR(T_R11));
        break;
    case 6: c->spill_size = 4; break;             /* a spill slot too small to hold a register */
    case 7:                                       /* b, constrained to a register, read from a spill slot */
        c->nspill = 2;
        ins(c, i1, T_X64_MOV, LS(1), LR(T_RSI));
        ov(c, i1, 2, LS(1));
        break;
    case 8: ins(c, i1, T_X64_LEA, LR(T_R10), LS(0)); break;  /* the address of a spill slot taken */
    case 9: ins(c, i1, T_X64_MOV, LP(ps), LR(T_RDI)); break; /* an inserted store into the function's own slot */
    default: break;
    }
    apply(c);
    if (brk == 5) c->origin[c->at2[i2]] = M_NONE; /* the call claimed as inserted */
}

/* A loop whose parameters swap each round: the back edge needs an xchg. */
static void case_swap(acase *c, int brk) {
    uint32_t x = vr(c), y = vr(c), p = vr(c), q = vr(c), fl = 0, e = c->f->entry, head = 0, body = 0, out = 0, v1 = 0, v2 = 0;
    CHECK(m_vreg_new(&c->m, c->f, M_RC_FLAGS, 0, &fl) == G_OK);
    CHECK(m_block_new(&c->m, c->f, &head) == G_OK && m_block_new(&c->m, c->f, &body) == G_OK && m_block_new(&c->m, c->f, &out) == G_OK);
    CHECK(m_block_param(&c->m, c->f, head, p) == G_OK && m_block_param(&c->m, c->f, head, q) == G_OK);
    CHECK(m_values(&c->m, c->f, (const uint32_t[]){x, y}, 2, &v1) == G_OK && m_values(&c->m, c->f, (const uint32_t[]){q, p}, 2, &v2) == G_OK);
    (void)put(c, e, M_OP_ARGS, 0, (const m_opnd[]){m_fixed(m_def(x, M_C_ANY), T_RDI), m_fixed(m_def(y, M_C_ANY), T_RSI)}, 2);
    (void)put(c, e, T_X64_JMP, 0, (const m_opnd[]){m_blockop(head, v1, 2)}, 1);
    (void)put(c, head, T_X64_CMP, 0, (const m_opnd[]){m_use(p, M_C_REG), m_use(q, M_C_REG), m_flags_def(fl)}, 3);
    uint32_t i3 = put(c, head, T_X64_JCC, T_CC_E, (const m_opnd[]){m_blockop(out, M_NONE, 0), m_flags_use(fl)}, 2);
    (void)put(c, head, T_X64_JMP, 0, (const m_opnd[]){m_blockop(body, M_NONE, 0)}, 1);
    uint32_t i5 = put(c, body, T_X64_JMP, 0, (const m_opnd[]){m_blockop(head, v2, 2)}, 1);
    uint32_t i6 = put(c, out, T_X64_RET, 0, (const m_opnd[]){m_fixed(m_use(p, M_C_REG), T_RAX)}, 1);
    c->vloc[x] = c->vloc[p] = LR(T_RDI), c->vloc[y] = c->vloc[q] = LR(T_RSI);
    ov(c, i6, 0, LR(T_RAX));
    switch (brk) {
    case 10: /* the swap done as two moves in a row */
        ins(c, i5, T_X64_MOV, LR(T_RDI), LR(T_RSI));
        ins(c, i5, T_X64_MOV, LR(T_RSI), LR(T_RDI));
        break;
    case 11: break;                                       /* the swap left out */
    default: ins(c, i5, T_X64_XCHG, LR(T_RDI), LR(T_RSI)); break;
    }
    if (brk == 12) c->vloc[q] = LR(T_RDI);                  /* both parameters in rdi */
    if (brk == 13) ins(c, i3, 0, LR(T_R10), LR(T_R10));     /* an add between cmp and jcc */
    if (brk != 14) ins(c, i6, T_X64_MOV, LR(T_RAX), LR(brk == 15 ? T_RSI : T_RDI)); /* 14: no move; 15: q's register */
    apply(c);
    if (brk == 26)
        for (uint32_t i = 0; i < c->f2->insts.len; i++) {
            const m_inst *in2 = m_func_inst(c->f2, i);
            if (in2->op != T_X64_XCHG) continue;
            m_opnd *o = m_func_opnd(c->f2, in2->ops + 3); /* the use the second def reuses */
            o->reg = T_R8;
            o->fixed = T_R8;
        }
}

/* A join: each arm passes its own value, which arrives in rdx; a lives through in rdi. */
static void case_join(acase *c, int brk) {
    uint32_t a = vr(c), cv = vr(c), d = vr(c), ev = vr(c), g = vr(c), fl = 0, e = c->f->entry, l = 0, r = 0, j = 0, v1 = 0, v2 = 0;
    CHECK(m_vreg_new(&c->m, c->f, M_RC_FLAGS, 0, &fl) == G_OK);
    CHECK(m_block_new(&c->m, c->f, &l) == G_OK && m_block_new(&c->m, c->f, &r) == G_OK && m_block_new(&c->m, c->f, &j) == G_OK);
    CHECK(m_block_param(&c->m, c->f, j, ev) == G_OK);
    CHECK(m_values(&c->m, c->f, &cv, 1, &v1) == G_OK && m_values(&c->m, c->f, &d, 1, &v2) == G_OK);
    (void)put(c, e, M_OP_ARGS, 0, (const m_opnd[]){m_fixed(m_def(a, M_C_ANY), T_RDI)}, 1);
    (void)put(c, e, T_X64_TEST, 0, (const m_opnd[]){m_use(a, M_C_REG), m_use(a, M_C_REG), m_flags_def(fl)}, 3);
    (void)put(c, e, T_X64_JCC, T_CC_NE, (const m_opnd[]){m_blockop(l, M_NONE, 0), m_flags_use(fl)}, 2);
    (void)put(c, e, T_X64_JMP, 0, (const m_opnd[]){m_blockop(r, M_NONE, 0)}, 1);
    uint32_t i4 = put(c, l, T_X64_MOV, 0, (const m_opnd[]){m_def(cv, M_C_REG), m_imm(1)}, 2);
    uint32_t i5 = put(c, l, T_X64_JMP, 0, (const m_opnd[]){m_blockop(j, v1, 1)}, 1);
    uint32_t i6 = put(c, r, T_X64_MOV, 0, (const m_opnd[]){m_def(d, M_C_REG), m_imm(2)}, 2);
    uint32_t i7 = put(c, r, T_X64_JMP, 0, (const m_opnd[]){m_blockop(j, v2, 1)}, 1);
    (void)put(c, j, T_X64_ADD, 0, (const m_opnd[]){m_reuse(m_def(g, M_C_REG), 1), m_use(ev, M_C_REG), m_use(a, M_C_REG)}, 3);
    uint32_t i9 = put(c, j, T_X64_RET, 0, (const m_opnd[]){m_fixed(m_use(g, M_C_REG), T_RAX)}, 1);
    c->vloc[a] = LR(T_RDI), c->vloc[cv] = LR(T_RAX), c->vloc[d] = LR(brk == 16 ? T_RDI : T_RCX), c->vloc[ev] = c->vloc[g] = LR(T_RDX);
    ov(c, i9, 0, LR(T_RAX));
    ins(c, i5, T_X64_MOV, LR(T_RDX), LR(T_RAX));
    if (brk != 17) ins(c, i7, T_X64_MOV, LR(T_RDX), LR(brk == 16 ? T_RDI : T_RCX)); /* 16: d over a on one arm only */
    ins(c, i9, T_X64_MOV, LR(T_RAX), LR(T_RDX));
    if (brk == 20) c->skip = i6; /* the right arm's mov left out */
    apply(c);
    if (brk == 18) { /* the left arm's constant changed */
        const m_inst *in2 = m_func_inst(c->f2, c->at2[i4]);
        m_func_opnd(c->f2, in2->ops + 1)->imm = 3;
    }
}

/* An early def beside a late use: a mov whose def is written before its late use is read. */
static void case_early(acase *c, int brk) {
    uint32_t a = vr(c), b = vr(c), r = vr(c), t = vr(c), e = c->f->entry;
    m_opnd late = m_use(b, M_C_REG), res = m_def(r, M_C_REG);
    late.when = M_LATE;
    if (brk != 100) res.when = M_EARLY; /* 100: the same allocation with a late def, which is fine */
    (void)put(c, e, M_OP_ARGS, 0, (const m_opnd[]){m_fixed(m_def(a, M_C_ANY), T_RDI), m_fixed(m_def(b, M_C_ANY), T_RSI)}, 2);
    (void)put(c, e, T_X64_MOV, 0, (const m_opnd[]){res, late}, 2);
    (void)put(c, e, T_X64_ADD, 0, (const m_opnd[]){m_reuse(m_def(t, M_C_REG), 1), m_use(r, M_C_REG), m_use(a, M_C_REG)}, 3);
    uint32_t i3 = put(c, e, T_X64_RET, 0, (const m_opnd[]){m_fixed(m_use(t, M_C_REG), T_RAX)}, 1);
    c->vloc[a] = LR(T_RDI), c->vloc[b] = LR(T_RSI), c->vloc[r] = c->vloc[t] = LR(T_RAX);
    if (brk == 19 || brk == 100) { /* the def put in b's own register */
        c->vloc[r] = c->vloc[t] = LR(T_RSI);
        ins(c, i3, T_X64_MOV, LR(T_RAX), LR(T_RSI));
        ov(c, i3, 0, LR(T_RAX));
    }
    apply(c);
}

/* Everything spilled: each value in its own slot, loaded into a register to be used and
 * stored after its def; a load through a base and an index register; a loop whose slot
 * parameters swap on the back edge, through r11 and rax. */
static void case_spill(acase *c, int brk) {
    uint32_t a = vr(c), b = vr(c), p = vr(c), q = vr(c), x = vr(c), fl = 0, e = c->f->entry, head = 0, body = 0, out = 0, v1 = 0, v2 = 0, mk = 0;
    CHECK(m_vreg_new(&c->m, c->f, M_RC_FLAGS, 0, &fl) == G_OK);
    CHECK(m_block_new(&c->m, c->f, &head) == G_OK && m_block_new(&c->m, c->f, &body) == G_OK && m_block_new(&c->m, c->f, &out) == G_OK);
    CHECK(m_block_param(&c->m, c->f, head, p) == G_OK && m_block_param(&c->m, c->f, head, q) == G_OK);
    CHECK(m_values(&c->m, c->f, (const uint32_t[]){a, b}, 2, &v1) == G_OK && m_values(&c->m, c->f, (const uint32_t[]){q, p}, 2, &v2) == G_OK);
    m_mem mm = {.base = p, .index = q, .scale = 1, .sym = M_NONE, .slot = M_NONE};
    CHECK(m_mem_new(&c->m, c->f, &mm, &mk) == G_OK);
    (void)put(c, e, M_OP_ARGS, 0, (const m_opnd[]){m_fixed(m_def(a, M_C_ANY), T_RDI), m_fixed(m_def(b, M_C_ANY), T_RSI)}, 2);
    uint32_t i1 = put(c, e, T_X64_JMP, 0, (const m_opnd[]){m_blockop(head, v1, 2)}, 1);
    uint32_t i2 = put(c, head, T_X64_MOV, 0, (const m_opnd[]){m_def(x, M_C_REG), m_memop(mk)}, 2);
    uint32_t i3 = put(c, head, T_X64_CMP, 0, (const m_opnd[]){m_use(x, M_C_REG), m_use(q, M_C_REG), m_flags_def(fl)}, 3);
    uint32_t i4 = put(c, head, T_X64_JCC, T_CC_E, (const m_opnd[]){m_blockop(out, M_NONE, 0), m_flags_use(fl)}, 2);
    uint32_t i5 = put(c, head, T_X64_JMP, 0, (const m_opnd[]){m_blockop(body, M_NONE, 0)}, 1);
    uint32_t i6 = put(c, body, T_X64_JMP, 0, (const m_opnd[]){m_blockop(head, v2, 2)}, 1);
    uint32_t i7 = put(c, out, T_X64_RET, 0, (const m_opnd[]){m_fixed(m_use(x, M_C_REG), T_RAX)}, 1);
    c->nspill = 5;
    c->vloc[a] = LS(0), c->vloc[b] = LS(1), c->vloc[p] = LS(2), c->vloc[q] = LS(3), c->vloc[x] = LS(4);
    /* entry: the arguments stored, then copied slot to slot into the parameters' slots */
    ov(c, 0, 0, LR(T_RDI));
    ov(c, 0, 1, LR(T_RSI));
    ins(c, i1, T_X64_MOV, LS(0), LR(T_RDI));
    ins(c, i1, T_X64_MOV, LS(1), LR(T_RSI));
    ins(c, i1, T_X64_MOV, LR(T_R11), LS(0));
    ins(c, i1, T_X64_MOV, LS(2), LR(T_R11));
    ins(c, i1, T_X64_MOV, LR(T_R11), LS(1));
    ins(c, i1, T_X64_MOV, LS(3), LR(T_R11));
    /* head: x = [p + q], stored; cmp x, q from registers */
    ins(c, i2, T_X64_MOV, LR(T_RAX), LS(brk == 22 ? 3 : 2)); /* 22: the base loaded from q's slot */
    ins(c, i2, T_X64_MOV, LR(T_RCX), LS(3));
    ov(c, i2, OV_BASE + 1, LR(T_RAX));
    ov(c, i2, OV_INDEX + 1, LR(T_RCX));
    ov(c, i2, 0, LR(T_RDX));
    ins(c, i3, T_X64_MOV, LS(4), LR(T_RDX));
    if (brk == 25) c->ins[c->nins - 1].width = 4; /* 25: x stored by a 4-byte move */
    ins(c, i3, T_X64_MOV, LR(T_RAX), LS(4));
    ov(c, i3, 0, LR(T_RAX));
    ov(c, i3, 1, LR(T_RCX));
    if (brk == 24) ins(c, i5, T_X64_MOV, LR(T_RAX), LR(T_RAX)); /* 24: a move between jcc and jmp */
    (void)i4;
    /* the back edge: p <- q and q <- p, slot to slot, a cycle broken by two registers */
    if (brk == 21) { /* 21: the cycle moved one after the other */
        ins(c, i6, T_X64_MOV, LR(T_R11), LS(3));
        ins(c, i6, T_X64_MOV, LS(2), LR(T_R11));
        ins(c, i6, T_X64_MOV, LR(T_R11), LS(2));
        ins(c, i6, T_X64_MOV, LS(3), LR(T_R11));
    } else {
        ins(c, i6, T_X64_MOV, LR(T_R11), LS(2));
        ins(c, i6, T_X64_MOV, LR(T_RAX), LS(3));
        ins(c, i6, T_X64_MOV, LS(2), LR(T_RAX));
        ins(c, i6, T_X64_MOV, LS(3), LR(T_R11));
    }
    ins(c, i7, T_X64_MOV, LR(T_RAX), LS(4));
    ov(c, i7, 0, LR(T_RAX));
    apply(c);
    if (brk == 23) { /* 23: the load's base left virtual */
        const m_inst *in2 = m_func_inst(c->f2, c->at2[i2]);
        m_func_mem(c->f2, m_func_opnd(c->f2, in2->ops + 1)->reg)->base_phys = 0;
    }
}

typedef void (*case_fn)(acase *, int);

static void test_checker(void) {
    static const struct {
        case_fn fn;
        int brk;
        int rule; /* -1: accepted */
        const char *what;
    } cases[] = {
        {case_call, 0, -1, "a call, a spilled value read from its slot"},
        {case_call, 101, -1, "a value kept across a call in a callee-saved register"},
        {case_swap, 0, -1, "a loop whose parameters swap by xchg"},
        {case_join, 0, -1, "a join of two arms"},
        {case_early, 0, -1, "an early def beside a late use"},
        {case_early, 100, -1, "a late def over the register of a late use"},
        {case_spill, 0, -1, "everything spilled, a load through two registers, slot parameters swapping"},
        {case_call, 1, M_CR_VALUE, "a value kept across a call in a register the call breaks"},
        {case_call, 2, M_CR_CONS, "an argument not in its fixed register"},
        {case_call, 3, M_CR_CONS, "a def not in the register of the use it reuses"},
        {case_call, 4, M_CR_LOC, "a value in a reserved register"},
        {case_call, 5, M_CR_SHAPE, "an original call marked as inserted"},
        {case_call, 6, M_CR_LOC, "a spill slot smaller than a register"},
        {case_call, 7, M_CR_CONS, "a register operand read from a spill slot"},
        {case_call, 8, M_CR_LOC, "the address of a spill slot taken"},
        {case_call, 9, M_CR_LOC, "an inserted store into the function's own slot"},
        {case_swap, 10, M_CR_PARAM, "a parallel swap done as two moves in a row"},
        {case_swap, 11, M_CR_PARAM, "the moves on a back edge left out"},
        {case_swap, 12, M_CR_LOC, "two parameters in one register"},
        {case_swap, 13, M_CR_FLAGS, "an instruction writing the flags between cmp and jcc"},
        {case_swap, 26, M_CR_CONS, "an xchg that writes a register it does not read"},
        {case_swap, 14, M_CR_VALUE, "a result returned from a register never set"},
        {case_swap, 15, M_CR_VALUE, "a result returned from the wrong register"},
        {case_join, 16, M_CR_VALUE, "a value overwritten on one arm of a join only"},
        {case_join, 17, M_CR_PARAM, "one arm not passing its value"},
        {case_join, 18, M_CR_SHAPE, "a constant of the original changed"},
        {case_early, 19, M_CR_VALUE, "an early def over the register of a late use"},
        {case_join, 20, M_CR_SHAPE, "an instruction of the original left out"},
        {case_spill, 21, M_CR_PARAM, "a cycle of slot parameters moved one after the other"},
        {case_spill, 22, M_CR_VALUE, "a load's base register loaded from the wrong slot"},
        {case_spill, 23, M_CR_SHAPE, "a load's base left virtual"},
        {case_spill, 24, M_CR_SHAPE, "a move between jcc and jmp"},
        {case_spill, 25, M_CR_VALUE, "a value stored to its slot by a 4-byte move"},
    };
    uint32_t seen = 0;
    unsigned nbroken = 0;
    loud = getenv("ALLOC_TEST_LOUD") != nullptr;
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        acase c;
        case_init(&c);
        cases[k].fn(&c, cases[k].brk);
        g_sink fdiag = {.write = to_stderr, .err = G_OK};
        CHECK(m_verify_func(&c.m, c.f, false, &fdiag, nullptr) == G_OK);
        uint32_t broken = 0;
        g_err e = m_check(&c.m, c.f, c.f2, c.origin, c.ploc, &quiet, &broken);
        if (cases[k].rule < 0) {
            g_sink diag = {.write = to_stderr, .err = G_OK};
            CHECK(m_verify_func(&c.m, c.f2, true, &diag, nullptr) == G_OK);
            CHECK(e == G_OK && broken == 0);
            if (e != G_OK) {
                fprintf(stderr, "alloc_test: a good allocation refused: %s\n", cases[k].what);
                loud = true;
                (void)m_check(&c.m, c.f, c.f2, c.origin, c.ploc, &quiet, &broken);
                loud = getenv("ALLOC_TEST_LOUD") != nullptr;
            }
        } else {
            nbroken++;
            bool hit = e == G_ERR_VERIFY && (broken >> cases[k].rule) & 1;
            CHECK(hit);
            if (!hit) fprintf(stderr, "alloc_test: not refused for %s: %s (rules 0x%x)\n", m_crule_name((m_crule)cases[k].rule), cases[k].what, broken);
            seen |= 1u << cases[k].rule;
        }
        m_mod_free(&c.m);
    }
    CHECK(seen == (1u << M_CR_COUNT) - 1); /* every rule is the one some case breaks */
    printf("alloc_test: allocation checker: %u broken allocations refused for their rule, every rule among them\n", nbroken);
}

/* ---- parallel moves ----------------------------------------------------------------------- */

static unsigned char pm_bytes[8 * 16]; /* six slots, the park */
static bool pm_load(void *ctx, uint64_t a, unsigned n, uint64_t *out) {
    (void)ctx;
    if (a < 0x1000 || a + n > 0x1000 + sizeof pm_bytes) return false;
    uint64_t v = 0;
    for (unsigned k = 0; k < n; k++) v |= (uint64_t)pm_bytes[a - 0x1000 + k] << (8 * k);
    *out = v;
    return true;
}
static bool pm_store(void *ctx, uint64_t a, unsigned n, uint64_t v) {
    (void)ctx;
    if (a < 0x1000 || a + n > 0x1000 + sizeof pm_bytes) return false;
    for (unsigned k = 0; k < n; k++) pm_bytes[a - 0x1000 + k] = (unsigned char)(v >> (8 * k));
    return true;
}
static uint64_t pm_slot(void *ctx, uint32_t k) {
    (void)ctx;
    return 0x1000 + 16ull * k;
}

/* Random parallel moves among six registers and six slots (cycles, fan-out, moves to
 * themselves), laid out by m_moves and run in the simulator: each dst gets its src's old
 * value, everything else but the scratch registers (and the park) keeps its own. */
/* ---- what the allocator refuses ------------------------------------------------------------ */

/* args v0 in rdi; then one instruction of the kind; ret v0 in rax. Allocated, refused with the
 * reason given (or, for kind 0, not refused, and accepted by the verifier and the checker). */
static void refused_case(int kind, const char *why) {
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    uint32_t s = 0, v0 = 0, v1 = 0, fv = 0;
    m_func *f = nullptr;
    CHECK(m_mod_sym(&m, "r", 1, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK);
    CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &v0) == G_OK && m_vreg_new(&m, f, M_RC_INT, 8, &v1) == G_OK);
    CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(v0, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
    if (kind == 0)
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(v1, M_C_REG), m_use(v0, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
    if (kind == 1) /* a physical register named before allocation */
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(v1, M_C_REG), m_preg(T_RCX, M_USE)}, 2, M_NONE, nullptr) == G_OK);
    if (kind == 2) /* an operand that must be on the stack */
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(v1, M_C_REG), m_use(v0, M_C_STACK)}, 2, M_NONE, nullptr) == G_OK);
    if (kind == 3) { /* a float value: into an xmm register and back, through its slot */
        uint32_t fw = 0;
        CHECK(m_vreg_new(&m, f, M_RC_FLOAT, 8, &fv) == G_OK && m_vreg_new(&m, f, M_RC_FLOAT, 8, &fw) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOVGX, 8, 0, (const m_opnd[]){m_def(fv, M_C_REG), m_use(v0, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_FSQRT, 8, 0, (const m_opnd[]){m_def(fw, M_C_REG), m_use(fv, M_C_ANY)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOVXG, 8, 0, (const m_opnd[]){m_def(v1, M_C_REG), m_use(fw, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
    }
    CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(v0, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    for (int scan = 0; scan < 2; scan++) { /* both allocators */
    m_alloc_out ao;
    CHECK((scan ? m_alloc_scan(&m, f, &a, &ao) : m_alloc_spill(&m, f, 0, &a, &ao)) == G_OK);
    if (why) {
        CHECK(ao.refused && strstr(ao.refused, why));
    } else {
        g_sink diag = {.write = to_stderr, .err = G_OK};
        CHECK(ao.refused == nullptr);
        CHECK(!ao.refused && m_verify_func(&m, ao.f2, true, &diag, nullptr) == G_OK);
        CHECK(!ao.refused && m_check(&m, f, ao.f2, ao.origin, ao.param_loc, &diag, nullptr) == G_OK);
        /* a float's spill load into an integer register: the checker refuses it */
        unsigned seen = 0;
        for (uint32_t i = 0; kind == 3 && !ao.refused && i < ao.f2->insts.len; i++) {
            const m_inst *in = m_func_inst(ao.f2, i);
            if (ao.origin[i] != M_NONE || in->op != T_X64_FMOV) continue;
            m_opnd *o = m_func_opnd(ao.f2, in->ops);
            if (o->kind != M_OK_REG || !o->phys) continue;
            m_opnd keep = *o;
            o->reg = T_RAX;
            o->fixed = T_RAX;
            uint32_t broken = 0;
            CHECK(m_check(&m, f, ao.f2, ao.origin, ao.param_loc, nullptr, &broken) != G_OK && (broken & (1u << M_CR_LOC)));
            *o = keep;
            seen++;
        }
        CHECK(kind != 3 || scan || seen > 0); /* linear scan keeps the floats in registers */
    }
    }
    g_arena_free(&a);
    m_mod_free(&m);
}

static void test_refused(void) {
    refused_case(0, nullptr);
    refused_case(1, "physical register");
    refused_case(2, "stack operands");
    refused_case(3, nullptr);
    printf("alloc_test: both allocators refuse physical registers and stack operands, with reasons; take float values\n");
}

/* ---- what the frame refuses ---------------------------------------------------------------- */

/* An allocated function: args in rdi, one instruction of the kind, ret in rax. Framed, refused
 * with the reason given (kind 0: framed, and the verifier takes it). */
static void frame_case(int kind, const char *why) {
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    uint32_t s = 0, sl = 0, v = 0, mk = 0;
    m_func *f = nullptr;
    CHECK(m_mod_sym(&m, "fr", 2, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK);
    CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF)}, 1, M_NONE, nullptr) == G_OK);
    m_opnd src = m_preg(T_RDI, M_USE);
    unsigned dst = T_RAX;
    if (kind == 0 || kind == 5) CHECK(m_slot_new(&m, f, 16, 16, &sl) == G_OK);
    if (kind == 1) src = m_preg(T_RBP, M_USE);
    if (kind == 2) CHECK(m_slot_new(&m, f, 8, 8192, &sl) == G_OK);
    if (kind == 3) CHECK(m_slot_new(&m, f, 300000, 16, &sl) == G_OK);
    if (kind == 4) {
        CHECK(m_slot_new(&m, f, 8, 64, &sl) == G_OK);
        dst = T_RBX;
    }
    if (kind == 0 || kind == 5) {
        m_mem mm = {.base = kind == 5 ? T_RDI : M_NONE, .index = M_NONE, .base_phys = kind == 5, .scale = 1, .sym = M_NONE, .slot = sl};
        CHECK(m_mem_new(&m, f, &mm, &mk) == G_OK);
        src = m_memop(mk);
    }
    if (kind == 6) {
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &v) == G_OK);
        src = m_use(v, M_C_REG);
    }
    CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(dst, M_DEF), src}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, nullptr) == G_OK);
    g_arena a;
    g_arena_init(&a, 0);
    l_frame_out fo;
    CHECK(l_x64_frame(&m, f, &a, &fo) == G_OK);
    if (why) {
        CHECK(fo.refused && strstr(fo.refused, why));
        if (!fo.refused || !strstr(fo.refused, why)) fprintf(stderr, "alloc_test: frame case %d: %s\n", kind, fo.refused ? fo.refused : "framed");
    } else {
        g_sink diag = {.write = to_stderr, .err = G_OK};
        CHECK(fo.refused == nullptr && fo.f3 && m_verify_func(&m, fo.f3, true, &diag, nullptr) == G_OK);
        CHECK(fo.slot_off && fo.slot_off[0] % 16 == 0 && fo.slot_base[0] == T_RBP);
    }
    g_arena_free(&a);
    m_mod_free(&m);
}

/* A function marked by hand as l_late marks one: the entry goes to block 1 or, on, to 2; 1 returns; 2
 * goes to 3, which returns. The frame passes follow such marks only where they can be followed. */
static void late_case(const char *what, const char *why, bool in1, bool in2, bool in3, bool call1, bool slot1, unsigned reg1, bool makes2, bool makes0) {
    m_mod m;
    CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
    uint32_t s = 0, b[4] = {0}, sl = 0, mk = 0, fl = 0;
    m_func *f = nullptr;
    CHECK(m_mod_sym(&m, "lt", 2, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK);
    CHECK(m_vreg_new(&m, f, M_RC_FLAGS, 0, &fl) == G_OK);
    b[0] = f->entry;
    for (unsigned k = 1; k < 4; k++) CHECK(m_block_new(&m, f, &b[k]) == G_OK);
    CHECK(m_slot_new(&m, f, 8, 8, &sl) == G_OK);
    m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = sl};
    CHECK(m_mem_new(&m, f, &mm, &mk) == G_OK);
    CHECK(m_emit(&m, f, b[0], M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF)}, 1, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[0], T_X64_TEST, 8, 0, (const m_opnd[]){m_preg(T_RDI, M_USE), m_preg(T_RDI, M_USE), m_flags_def(fl)}, 3, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[0], T_X64_JCC, 0, T_CC_E, (const m_opnd[]){m_blockop(b[1], M_NONE, 0), m_flags_use(fl)}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[0], T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(b[2], M_NONE, 0)}, 1, M_NONE, nullptr) == G_OK);
    if (call1) CHECK(m_emit(&m, f, b[1], T_X64_CALL, 0, 0, (const m_opnd[]){m_symop(s)}, 1, M_NONE, nullptr) == G_OK);
    if (slot1) CHECK(m_emit(&m, f, b[1], T_X64_MOV, 8, 0, (const m_opnd[]){m_memop(mk), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[1], T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(reg1, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[1], T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[2], T_X64_JMP, 0, 0, (const m_opnd[]){m_blockop(b[3], M_NONE, 0)}, 1, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[3], T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(in3 ? T_RCX : T_RBX, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
    CHECK(m_emit(&m, f, b[3], T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr) == G_OK);
    m_func_block(f, b[0])->bare = true;
    m_func_block(f, b[1])->bare = in1;
    m_func_block(f, b[2])->bare = in2;
    m_func_block(f, b[3])->bare = in3;
    m_func_block(f, b[2])->makes = makes2;
    m_func_block(f, b[0])->makes = makes0;
    g_arena a;
    g_arena_init(&a, 0);
    l_frame_out fo;
    CHECK(l_x64_frame(&m, f, &a, &fo) == G_OK);
    g_sink diag = {.write = to_stderr, .err = G_OK};
    const bool as_said = why ? fo.refused && strstr(fo.refused, why) : !fo.refused && m_verify_func(&m, fo.f3, true, &diag, nullptr) == G_OK;
    CHECK(as_said);
    if (!as_said) fprintf(stderr, "alloc_test: late frame, %s: %s\n", what, fo.refused ? fo.refused : "framed");
    g_arena_free(&a);
    m_mod_free(&m);
}

static void test_late_marks(void) {
    late_case("made at a head", nullptr, true, false, false, false, false, T_RAX, false, false);
    late_case("made before a jump", nullptr, true, true, false, false, false, T_RAX, true, false);
    late_case("a call without a frame", "needs one", true, false, false, true, false, T_RAX, false, false);
    late_case("a slot without a frame", "needs one", true, false, false, false, true, T_RAX, false, false);
    late_case("rbx without a frame", "needs one", true, false, false, false, false, T_RBX, false, false);
    late_case("bare after framed", "comes after one with a frame", true, false, true, false, false, T_RAX, false, false);
    late_case("made before a jump to a bare block", "one place that has it", true, false, false, false, false, T_RAX, false, true);
    printf("alloc_test: marks of blocks without a frame that cannot be followed are refused, with reasons\n");
}

static void test_frame_refused(void) {
    frame_case(0, nullptr);
    frame_case(1, "names rbp or rsp");
    frame_case(2, "more than 4096");
    frame_case(3, "larger than 256 KiB");
    frame_case(4, "uses rbx");
    frame_case(5, "with a base register");
    frame_case(6, "not allocated");
    printf("alloc_test: the frame refuses, with reasons, rbp named, slots aligned past 4096, frames past 256 KiB, rbx beside aligned slots, slots with a base, virtual registers\n");
}

/* park: also four float registers, cycles broken through a slot (m_moves_park), slot to slot
 * through r11, as linear scan lays them out. wide: slots of 16 bytes, and half the moves that
 * may carry 16 (between slots and float registers) do. */
static void test_moves(unsigned n, bool park, bool wide) {
    static const unsigned regs[10] = {T_RAX, T_RCX, T_RDX, T_RSI, T_RDI, T_R8, T_XMM0 + 1, T_XMM0 + 2, T_XMM0 + 3, T_XMM0 + 4};
    const unsigned scratch[4] = {T_R9, T_R10, T_XMM0 + 8, T_XMM0 + 9};
    const unsigned nr = park ? 10 : 6, nl = nr + 6;
    unsigned with_swap = 0, with_cycle_slot = 0, with_float_cycle = 0, with_wide = 0, bad = 0;
    uint32_t swap_op = m_swap_op(t_x64_target());
    for (unsigned t = 0; t < n; t++) {
        rng = 0xabcdef12ull + t * 104729 + (park ? 77 : 0) + (wide ? 1234567 : 0);
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t sym = 0;
        m_func *f = nullptr;
        CHECK(m_mod_sym(&m, "moves", 5, M_SK_FUNC, &sym) == G_OK && m_func_new(&m, sym, &f) == G_OK);
        for (unsigned k = 0; k < 7; k++) { /* six, and the park */
            uint32_t sl = 0;
            CHECK(m_slot_new(&m, f, wide ? 16 : 8, wide ? 16 : 8, &sl) == G_OK);
        }
        m_loc all[16];
        for (unsigned k = 0; k < nr; k++) all[k] = (m_loc){M_LOC_REG, regs[k]};
        for (unsigned k = 0; k < 6; k++) all[nr + k] = (m_loc){M_LOC_SLOT, k};
        bool used[16] = {false};
        m_move mv[16];
        uint32_t nm = 1 + below(park ? 14 : 10);
        for (uint32_t k = 0; k < nm; k++) {
            uint32_t d, sidx;
            do d = below(nl);
            while (used[d]);
            used[d] = true;
            /* a register takes a register of its class or a slot; a slot takes anything */
            bool dfl = d >= 6 && d < nr;
            do sidx = below(4) == 0 ? d : below(nl);
            while (d < nr && sidx < nr && (sidx >= 6) != dfl);
            bool w = wide && d >= 6 && sidx >= 6 && below(2);
            with_wide += w;
            mv[k] = (m_move){all[d], all[sidx], w};
        }
        g_arena a;
        g_arena_init(&a, 0);
        bool parks = false; /* the dry run says whether the park is needed, writing nothing */
        if (park) CHECK(m_moves_parks(&m, f, f->entry, mv, nm, T_R11, &a, &parks) == G_OK && m_func_block(f, f->entry)->first == M_NONE);
        if (park) CHECK(m_moves_park(&m, f, f->entry, mv, nm, T_R11, wide ? T_XMM0 + 8 : M_P_NONE, (m_loc){M_LOC_SLOT, 6}, &a) == G_OK);
        else CHECK(m_moves_emit(&m, f, f->entry, mv, nm, scratch, &a) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, nullptr, 0, M_NONE, nullptr) == G_OK);
        g_sink diag = {.write = to_stderr, .err = G_OK};
        CHECK(m_verify_func(&m, f, true, &diag, nullptr) == G_OK);
        /* the old values, all different */
        uint64_t old[16], oldh[16];
        m_simval v0 = {0};
        m_simstate s = {.m = &m, .f = f, .v = &v0, .load = pm_load, .store = pm_store, .slotaddr = pm_slot};
        for (unsigned k = 0; k < T_NPREGS; k++) s.p[k] = (m_simval){0x5000 + k, ~0ull, 0, 0};
        for (unsigned k = 0; k < nl; k++) {
            old[k] = 0x1111111100000000ull * (k + 1) + k;
            oldh[k] = ~old[k];
            if (k < nr) s.p[regs[k]] = (m_simval){old[k], ~0ull, oldh[k], ~0ull};
            else (void)pm_store(nullptr, pm_slot(nullptr, k - nr), 8, old[k]), (void)pm_store(nullptr, pm_slot(nullptr, k - nr) + 8, 8, oldh[k]);
        }
        bool ran = true, swapped = false, parked = false;
        const m_block *bk = m_func_block(f, f->entry);
        for (uint32_t i = bk->first; i != M_NONE && ran; i = m_func_inst(f, i)->next) {
            const m_inst *in = m_func_inst(f, i);
            if (in->op == T_X64_RET) break;
            swapped |= in->op == swap_op;
            for (uint32_t k = 0; k < in->nops; k++) { /* the park written */
                const m_opnd *o = m_func_opnd(f, in->ops + k);
                parked |= k == 0 && o->kind == M_OK_MEM && m_func_mem(f, o->reg)->slot == 6;
            }
            ran = m_sim_inst(&s, in) == M_SIM_NEXT;
        }
        CHECK(ran);
        with_swap += swapped;
        /* every dst its src's old value; the rest as it was */
        uint64_t want[16], wanth[16];
        bool high[16] = {false}; /* the high half is told: a wide move wrote it, or nothing did */
        memcpy(want, old, sizeof want);
        memcpy(wanth, oldh, sizeof wanth);
        for (unsigned k = 0; k < nl; k++) high[k] = wide && k >= 6;
        bool slot_cycle = false;
        for (uint32_t k = 0; k < nm; k++) {
            uint32_t d = 0, sidx = 0;
            for (unsigned j = 0; j < nl; j++) {
                if (all[j].kind == mv[k].dst.kind && all[j].index == mv[k].dst.index) d = j;
                if (all[j].kind == mv[k].src.kind && all[j].index == mv[k].src.index) sidx = j;
            }
            want[d] = old[sidx];
            wanth[d] = oldh[sidx];
            if (d != sidx) high[d] = mv[k].wide;
            if (d >= nr && used[sidx] && sidx != d) slot_cycle = true;
        }
        with_cycle_slot += slot_cycle;
        with_float_cycle += parked;
        CHECK(!park || parks == parked);
        for (unsigned k = 0; k < nl && ran; k++) {
            uint64_t got = 0, goth = 0;
            if (k < nr) got = s.p[regs[k]].v, goth = s.p[regs[k]].dh == ~0ull ? s.p[regs[k]].vh : ~wanth[k];
            else (void)pm_load(nullptr, pm_slot(nullptr, k - nr), 8, &got);
            if (k >= nr && wide) (void)pm_load(nullptr, pm_slot(nullptr, k - nr) + 8, 8, &goth);
            CHECK(!high[k] || goth == wanth[k]);
            if (got != want[k]) {
                bad++;
                CHECK(got == want[k]);
                break;
            }
        }
        g_arena_free(&a);
        m_mod_free(&m);
    }
    CHECK(with_swap > 0 && with_cycle_slot > 0 && (!park || with_float_cycle > 0) && (with_wide > 0) == wide);
    printf("alloc_test: %u random parallel moves laid out and run%s%s: %u with a swap, %u with a slot read after it was a dst, "
           "%u through the park; %u wrong\n",
           n, park ? " (float registers, cycles through a slot)" : "", wide ? " (half of them of 16 bytes)" : "", with_swap, with_cycle_slot, with_float_cycle, bad);
}

/* Multi-value alias tracking and constant rematerialisation checks (3 positive, 3 negative). */
static void clone_vregs_for_check(m_mod *m, const m_func *f, m_func *f2) {
    for (uint32_t v = 0; v < f->vregs.len; v++) {
        uint32_t dummy = 0;
        CHECK(m_vreg_new(m, f2, (m_rclass)m_func_vreg(f, v)->cls, m_func_vreg(f, v)->width, &dummy) == G_OK);
    }
}

static void test_checker_multi_and_remat(void) {
    /* 1. Positive: 8-byte mov v2, v1 merged into the same reg; both v1 and v2 stay readable. */
    {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, v1 = 0, v2 = 0, v3 = 0;
        m_func *f = nullptr, *f2 = nullptr;
        CHECK(m_mod_sym(&m, "mc1", 3, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK && m_func_new(&m, s, &f2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &v1) == G_OK && m_vreg_new(&m, f, M_RC_INT, 8, &v2) == G_OK && m_vreg_new(&m, f, M_RC_INT, 8, &v3) == G_OK);
        clone_vregs_for_check(&m, f, f2);
        CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(v1, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(v2, M_C_REG), m_use(v1, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_ADD, 8, 0, (const m_opnd[]){m_reuse(m_def(v3, M_C_REG), 1), m_use(v1, M_C_REG), m_use(v2, M_C_REG)}, 3, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(v3, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
        uint32_t orig[4];
        CHECK(m_emit(&m, f2, f2->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF)}, 1, M_NONE, &orig[0]) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, &orig[1]) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_ADD, 8, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF), m_preg(T_RDI, M_USE), m_preg(T_RDI, M_USE)}, 3, M_NONE, &orig[2]) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, &orig[3]) == G_OK);
        uint32_t omap[5] = {0, 1, 2, M_NONE, 3};
        m_loc pl[1] = {0};
        CHECK(m_check(&m, f, f2, omap, pl, &quiet, nullptr) == G_OK);
        m_mod_free(&m);
    }
    /* 2. Positive: copy v1 to spill slot before call, read v1 from reg before call and from slot after. */
    {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, v1 = 0, v2 = 0, sl = 0, mk = 0;
        m_func *f = nullptr, *f2 = nullptr;
        CHECK(m_mod_sym(&m, "mc2", 3, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK && m_func_new(&m, s, &f2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &v1) == G_OK && m_vreg_new(&m, f, M_RC_INT, 8, &v2) == G_OK);
        clone_vregs_for_check(&m, f, f2);
        CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(v1, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(v2, M_C_REG), m_use(v1, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_CALL, 0, 0, (const m_opnd[]){m_symop(s)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(v1, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_slot_new(&m, f2, 8, 8, &sl) == G_OK);
        m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = sl};
        CHECK(m_mem_new(&m, f2, &mm, &mk) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_memop(mk), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RSI, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_CALL, 0, 0, (const m_opnd[]){m_symop(s)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_memop(mk)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, nullptr) == G_OK);
        uint32_t omap[6] = {0, M_NONE, 1, 2, M_NONE, 3};
        m_loc pl[1] = {0};
        CHECK(m_check(&m, f, f2, omap, pl, &quiet, nullptr) == G_OK);
        m_mod_free(&m);
    }
    /* 3. Positive + 4/5. Negative: constant rematerialisation (exact ok, imm+1 fail, wrong width fail). */
    for (int mode = 0; mode < 3; mode++) {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, vc = 0;
        m_func *f = nullptr, *f2 = nullptr;
        CHECK(m_mod_sym(&m, "mc3", 3, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK && m_func_new(&m, s, &f2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &vc) == G_OK);
        clone_vregs_for_check(&m, f, f2);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_def(vc, M_C_REG), m_imm(42)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_CALL, 0, 0, (const m_opnd[]){m_symop(s)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(vc, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
        unsigned rw = mode == 2 ? 4 : 8;
        int64_t rimm = mode == 1 ? 43 : 42;
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_R10, M_DEF), m_imm(42)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_CALL, 0, 0, (const m_opnd[]){m_symop(s)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, rw, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_imm(rimm)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, nullptr) == G_OK);
        uint32_t omap[4] = {0, 1, M_NONE, 2};
        m_loc pl[1] = {0};
        uint32_t broken = 0;
        g_err e = m_check(&m, f, f2, omap, pl, &quiet, &broken);
        if (mode == 0) CHECK(e == G_OK && broken == 0);
        else CHECK(e == G_ERR_VERIFY && (broken & (1u << M_CR_VALUE)));
        m_mod_free(&m);
    }
    /* 6. Negative: 4-byte movl %rdi, %rdi MUST NOT preserve alias for original v1. */
    {
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, v1 = 0, v2 = 0, v3 = 0;
        m_func *f = nullptr, *f2 = nullptr;
        CHECK(m_mod_sym(&m, "mc6", 3, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK && m_func_new(&m, s, &f2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_INT, 8, &v1) == G_OK && m_vreg_new(&m, f, M_RC_INT, 4, &v2) == G_OK && m_vreg_new(&m, f, M_RC_INT, 8, &v3) == G_OK);
        clone_vregs_for_check(&m, f, f2);
        CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(v1, M_C_ANY), T_RDI)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_MOV, 4, 0, (const m_opnd[]){m_def(v2, M_C_REG), m_use(v1, M_C_REG)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_ADD, 8, 0, (const m_opnd[]){m_reuse(m_def(v3, M_C_REG), 1), m_use(v1, M_C_REG), m_use(v2, M_C_REG)}, 3, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(v3, M_C_REG), T_RAX)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 4, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_ADD, 8, 0, (const m_opnd[]){m_preg(T_RDI, M_DEF), m_preg(T_RDI, M_USE), m_preg(T_RDI, M_USE)}, 3, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_MOV, 8, 0, (const m_opnd[]){m_preg(T_RAX, M_DEF), m_preg(T_RDI, M_USE)}, 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_RAX, M_USE)}, 1, M_NONE, nullptr) == G_OK);
        uint32_t omap[5] = {0, 1, 2, M_NONE, 3};
        m_loc pl[1] = {0};
        uint32_t broken = 0;
        CHECK(m_check(&m, f, f2, omap, pl, &quiet, &broken) == G_ERR_VERIFY && (broken & (1u << M_CR_VALUE)));
        m_mod_free(&m);
    }
    printf("alloc_test: checker multi-value aliases and rematerialisation: 3 positive, 3 negative ok\n");
}

/* A value of 16 bytes sent to a spill slot and back: each of the two copies, and one between
 * registers, must be of 16 bytes. */
static void test_checker_wide(void) {
    for (unsigned narrow = 0; narrow < 4; narrow++) { /* 0: none; else the copy that is of 8 bytes */
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0, v = 0, sl = 0, mk = 0, broken = 0;
        m_func *f = nullptr, *f2 = nullptr;
        CHECK(m_mod_sym(&m, "wide", 4, M_SK_FUNC, &s) == G_OK && m_func_new(&m, s, &f) == G_OK && m_func_new(&m, s, &f2) == G_OK);
        CHECK(m_vreg_new(&m, f, M_RC_FLOAT, 16, &v) == G_OK);
        clone_vregs_for_check(&m, f, f2);
        CHECK(m_emit(&m, f, f->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_fixed(m_def(v, M_C_ANY), T_XMM0)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f, f->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_fixed(m_use(v, M_C_REG), T_XMM0)}, 1, M_NONE, nullptr) == G_OK);
        CHECK(m_slot_new(&m, f2, 16, 16, &sl) == G_OK);
        m_mem mm = {.base = M_NONE, .index = M_NONE, .scale = 1, .sym = M_NONE, .slot = sl};
        CHECK(m_mem_new(&m, f2, &mm, &mk) == G_OK);
        const m_opnd copy[3][2] = {{m_memop(mk), m_preg(T_XMM0, M_USE)}, {m_preg(T_XMM0 + 1, M_DEF), m_memop(mk)}, {m_preg(T_XMM0, M_DEF), m_preg(T_XMM0 + 1, M_USE)}};
        CHECK(m_emit(&m, f2, f2->entry, M_OP_ARGS, 0, 0, (const m_opnd[]){m_preg(T_XMM0, M_DEF)}, 1, M_NONE, nullptr) == G_OK);
        for (unsigned k = 0; k < 3; k++)
            CHECK(m_emit(&m, f2, f2->entry, T_X64_FMOV, narrow == k + 1 ? 8 : 16, 0, copy[k], 2, M_NONE, nullptr) == G_OK);
        CHECK(m_emit(&m, f2, f2->entry, T_X64_RET, 0, 0, (const m_opnd[]){m_preg(T_XMM0, M_USE)}, 1, M_NONE, nullptr) == G_OK);
        uint32_t omap[5] = {0, M_NONE, M_NONE, M_NONE, 1};
        m_loc pl[1] = {0};
        g_err e = m_check(&m, f, f2, omap, pl, &quiet, &broken);
        CHECK(narrow ? e == G_ERR_VERIFY && (broken & (1u << M_CR_VALUE)) : e == G_OK);
        m_mod_free(&m);
    }
}

int main(int argc, char **argv) {
    unsigned n = argc > 1 ? (unsigned)strtoul(argv[1], nullptr, 10) : 3000;
    test_known();
    test_checker();
    test_checker_multi_and_remat();
    test_checker_wide();
    for (unsigned k = 0; k < 4; k++) test_moves(n, k & 1, k & 2);
    test_refused();
    test_frame_refused();
    test_late_marks();
    unsigned bad_funcs = 0;
    for (unsigned k = 0; k < n; k++) {
        rng = 0x1234567ull + k * 7919;
        m_mod m;
        CHECK(m_mod_init(&m, t_x64_target()) == G_OK);
        uint32_t s = 0;
        CHECK(m_mod_sym(&m, "f", 1, M_SK_FUNC, &s) == G_OK);
        m_func *f = nullptr;
        random_func(&m, s, &f);
        g_arena a;
        g_arena_init(&a, 0);
        m_live l;
        CHECK(m_live_build(&m, f, &a, &l) == G_OK);
        unsigned bad = live_check(&m, f, &l, UINT64_MAX, stderr);
        CHECK(bad == 0);
        if (bad && bad_funcs++ < 3) fprintf(stderr, "alloc_test: random function %u: liveness disagrees %u times\n", k, bad);
        g_arena_free(&a);
        m_mod_free(&m);
    }
    printf("alloc_test: liveness of %u random functions checked by paths\n", n);
    printf("alloc_test: %ld checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
