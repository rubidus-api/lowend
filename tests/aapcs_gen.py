#!/usr/bin/env python3
"""aapcs_gen.py - structs of every kind between lowend and C on aarch64 Linux, or x86-64 Windows.

Usage: python3 tests/aapcs_gen.py OUT.gir OUT.c [TARGET]     (prints the number of checks a run counts)

The shapes are sysv_gen.py's (sizes 1 to 40, packed, unions, over-aligned) and a few more of
floats and doubles. For each shape S there is a C function and a lowend one of one prototype:

    S f(0 to 8 int64_t, 0 to 2 struct {double x 4}, S, int8_t, float, S, bool, __int128, int16_t,
        double, int64_t)

so that structs meet every number of registers left, of both kinds. Lowend calls C's by name,
through a pointer (calli.c), and with the result over an argument; it calls its own; and C calls
lowend's. C fills and checks every byte: what is passed, that a callee writing to its struct does
not reach the caller's, that nothing past a result is written; one struct lies at the end of a
page, so that nothing past it is read. Then: narrow values with dirty upper bits both ways, two
results (integers, floats, one of each), float and __int128 results, sp at a multiple of 16, a comparison function given to qsort.
For x86-64-windows without the shapes aligned to more than 16 (lowend passes none by value there), and with
C's functions of two results, which lowend cannot call there, called for the struct they return.
"""
import random
import sys

from sysv_gen import gen_shapes, make_struct_from_items

C_TOP = r"""#define _GNU_SOURCE
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
static uint8_t *two_parts(void) { /* 64 KiB to use, then 64 KiB that no one may touch */
    DWORD was;
    uint8_t *m = VirtualAlloc(0, 1 << 17, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    return m && VirtualProtect(m + (1 << 16), 1 << 16, PAGE_NOACCESS, &was) ? m : 0;
}
#define c_two c_two_s
#define c_twod c_twod_s
#define c_twof c_twof_s
#define c_mixl c_mixl_s
#define c_mixr c_mixr_s
#else
#include <sys/mman.h>
static uint8_t *two_parts(void) {
    uint8_t *m = mmap(0, 1 << 17, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return m != MAP_FAILED && !mprotect(m + (1 << 16), 1 << 16, PROT_NONE) ? m : 0;
}
#endif
static int64_t count;
static void bad(const char *what, int64_t id, int64_t at) {
    fprintf(stderr, "aapcs: FAIL %s of shape %lld at %lld\n", what, (long long)id, (long long)at);
    exit(1);
}
static void sp_is(uintptr_t sp) { if (sp & 15) bad("sp", 0, 0); }
#ifdef _WIN32 /* the frame's address is any there */
#define SP() ({ uintptr_t sp_; __asm__("movq %%rsp, %0" : "=r"(sp_)); sp_is(sp_); })
#else
#define SP() sp_is((uintptr_t)__builtin_frame_address(0))
#endif
struct D4 { double a, b, c, d; };
static uint8_t want(int64_t id, int64_t seed, int64_t k) { return (uint8_t)(id * 7 + seed * 53 + k * 29 + 1); }
"""
C_SUB = r"""
/* cover: a byte a character; '.' padding, 'b' a bool, '#' anything else */
void c_fill(uint8_t *p, int64_t id, int64_t seed) {
    for (int64_t k = 0; cover[id][k]; k++)
        p[k] = cover[id][k] == 'b' ? want(id, seed, k) & 1 : want(id, seed, k);
}
static void check(const uint8_t *p, int64_t id, int64_t seed, unsigned align) {
    if (((uintptr_t)p & (align - 1)) != 0) bad("alignment", id, seed);
    for (int64_t k = 0; cover[id][k]; k++)
        if (cover[id][k] != '.' && p[k] != (cover[id][k] == 'b' ? want(id, seed, k) & 1 : want(id, seed, k))) bad("a byte", id, 100 * seed + k);
    count++;
}
void c_check(const uint8_t *p, int64_t id, int64_t seed) { check(p, id, seed, aligns[id]); }
/* a parameter of C's own: gcc uses one on the stack where it lies, aligned to 16 at most */
static void c_param(const void *p, int64_t id, int64_t seed) { check(p, id, seed, aligns[id] < 16 ? aligns[id] : 16); }
void c_int(int64_t got, int64_t want_, int64_t id) {
    if (got != want_) bad("an integer", id, want_);
    count++;
}
void c_f64(double got, int64_t want_, int64_t id) {
    if (got != (double)want_ + 0.5) bad("a double argument", id, want_);
    count++;
}
void c_f32(float got, int64_t want_, int64_t id) {
    if (got != (float)want_ - 0.25f) bad("a float argument", id, want_);
    count++;
}
static __int128 i128(int64_t k) { return ((__int128)(k * 0x123456789) << 64) + ~k; }
void c_i128(__int128 got, int64_t want_, int64_t id) {
    if (got != i128(want_)) bad("an __int128 argument", id, want_);
    count++;
}
/* sixteen bytes past the struct at p: set, then still so */
void c_guard(uint8_t *p, int64_t id) { memset(p + strlen(cover[id]), 0xa5, 16); }
void c_guarded(const uint8_t *p, int64_t id) {
    for (int k = 0; k < 16; k++) if (p[strlen(cover[id]) + k] != 0xa5) bad("a byte past the result", id, k);
    count++;
}
/* the struct at the end of a page with nothing after it */
uint8_t *c_page(int64_t id, int64_t seed) {
    static uint8_t *m;
    if (!m) {
        m = two_parts();
        if (!m) bad("mmap", 0, 0);
    }
    uint8_t *p = m + (1 << 16) - strlen(cover[id]);
    c_fill(p, id, seed);
    return p;
}
static void spoil(void *p) { *(volatile uint8_t *)p ^= 0xff; }
static struct D4 d4(int k) { return (struct D4){k + 1, k + 2, k + 3, k + 4}; }
void c_d4(const double *p, int64_t k, int64_t id) {
    for (int j = 0; j < 4; j++) if (p[j] != (double)(k + j + 1)) bad("a double", id, k);
    count++;
}
void c_fill_d4(struct D4 *p, int64_t k) { *p = d4((int)k); }

/* whole registers where the prototype says narrow: C may leave anything above */
int64_t c_dirty8(void) { return 0x1234567890abcd80; }
int64_t c_dirty16(void) { return 0x1234567890ab8001; }
int64_t c_dirty1(void) { return 0x1234567890abcd01; }
int64_t c_dirty32(void) { return 0x1234567880000001; }
/* what the extension words of a declaration promise: 32 bits, in a register and on the stack */
int64_t c_whole(int64_t a, int64_t b, int64_t x2, int64_t x3, int64_t x4, int64_t x5, int64_t x6, int64_t x7, int64_t c) {
    return (int64_t)(int32_t)a * 1000000 + (int32_t)b + (int64_t)(int32_t)c * 1000 + 0 * (x2 + x3 + x4 + x5 + x6 + x7);
}
struct two { int64_t a, b; };
struct two c_two(int64_t a) { return (struct two){a + 1, a * 3}; }
struct twod { double a, b; };
struct twof { float a, b; };
struct mixl { double a; int64_t b; };
struct mixr { int64_t a; float b; };
struct twod c_twod(double a) { return (struct twod){a + 1, a * 3}; }
struct twof c_twof(float a) { return (struct twof){a + 1, a * 3}; }
struct mixl c_mixl(double a) { return (struct mixl){a + 1, -7}; }
struct mixr c_mixr(float a) { return (struct mixr){-9, a * 3}; }
double c_half(double a) { return a / 2; }
float c_halff(float a) { return a / 2; }
__int128 c_neg(int64_t x0, __int128 a) { return x0 - a; }
/* nine of each: the ninth on the stack, a float in the low half of its place */
double c_nine(float a, double b, double c, double d, double e, double f, double g, double h, float i, double j) {
    SP();
    return a + 2 * b + 4 * c + 8 * d + 16 * e + 32 * f + 64 * g + 128 * h + 256 * i + 512 * j;
}
double lw_nine(float, double, double, double, double, double, double, double, float, double);
double lw_half(double);
float lw_halff(float);
__int128 lw_neg(int64_t, __int128);
static void scalars(void) {
    c_f64(lw_nine(1, 1, 1, 1, 1, 1, 1, 1, 1.5f, 1), 1151, 1);
    c_f64(lw_half(3), 1, 1);
    c_f32(lw_halff(3.5f), 2, 1);
    c_i128(lw_neg(0, -i128(5)), 5, 1);
}
extern int64_t lw_narrow() __asm__("lw_narrow");
extern int64_t lw_neg8() __asm__("lw_neg8");
typedef int64_t many(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
static void narrow(void) {
    int64_t hi = 0x5a5a5a5a00000000, h16 = hi | 0x7e7e0000, h8 = hi | 0x7e7e7e00;
    int64_t got = ((many *)(void *)lw_narrow)(h8 | 0x80, h16 | 0x9001, h8 | 1, hi | 0x80000002, 5, 6, 7, 8, h8 | 0x81, h16 | 0x8003, h8 | 0, hi | 4);
    c_int(got, 0x80 + 0x9001 + 1 + 0x80000002 + 5 + 6 + 7 + 8 + 0x81 + 0x8003 + 0 + 4, 0);
    c_int((int8_t)((int64_t(*)(int64_t))(void *)lw_neg8)(h8 | 5), -5, 0);
}
"""


def shapes():
    out = gen_shapes(random.Random(20261225))
    for size, items, align in [(16, [("f64", 2)], 16), (32, [("f64", 4)], 0), (32, [("f64", 4)], 32), (24, [("f64", 3)], 0),
                               (12, [("f32", 3)], 0), (16, [("f32", 4)], 16), (20, [("f32", 5)], 0), (40, [("f64", 5)], 0),
                               (16, [("i64", 2)], 16), (32, [("i64", 1)], 32), (64, [("i8", 3)], 64), (200, [("i64", 25)], 0),
                               (8, [("f64", 1)], 0), (4, [("f32", 1)], 0), (16, [("i128", 1)], 0), (32, [("i128", 2)], 0)]:
        sh = make_struct_from_items(len(out), size, items, forced_align=align)
        assert sh, (size, items, align)
        out.append(sh)
    for i, sh in enumerate(out):
        assert sh.idx == i
    return out


SIZE = {"i1": 1, "i8": 1, "i16": 2, "i32": 4, "i64": 8, "ptr": 8, "i128": 16, "f32": 4, "f64": 8}


# C's functions of two results: name, argument, results, the struct
TWO = [("c_two", "i64", ("i64", "i64"), "0: i64(2)"), ("c_twod", "f64", ("f64", "f64"), "0: f64(2)"),
       ("c_twof", "f32", ("f32", "f32"), "0: f32(2)"), ("c_mixl", "f64", ("f64", "i64"), "0: f64, 8: i64"),
       ("c_mixr", "f32", ("i64", "f32"), "0: i64, 8: f32")]


def cover(sh) -> str:
    c = ["."] * sh.size
    for f in sh.fields:
        for k in range(f.off, f.off + SIZE[f.gir_ty] * f.count):
            c[k] = "b" if f.gir_ty == "i1" or c[k] == "b" else "#"
    return "".join(c)


def hexf(x: float) -> str:
    """A float as .gir text has it."""
    m, e = x.hex().split("p")
    return m.rstrip("0").rstrip(".") + "p" + e


def main() -> None:
    win = sys.argv[3:] == ["x86-64-windows"]
    all_ = shapes()
    g = ["gir 1 ptrbits=64", "struct @D4 { 0: f64(4) } size=32 align=8"]
    c = [C_TOP]
    n = 0  # the checks
    for sh in all_:
        g.append(sh.gir_decl)
        pack = "__attribute__((packed)) " if sh.packed else ""
        kw = "union" if sh.is_union else "struct"
        c += sh.c_extra_defs
        c.append(f"{kw} {pack}{sh.name} {{ {' '.join(sh.c_body_lines)} }};")
        c.append(f'_Static_assert(sizeof({sh.c_type}) == {sh.size} && _Alignof({sh.c_type}) == {sh.align}, "{sh.name}");')
    c.append("static const char *const cover[] = {" + ", ".join(f'"{cover(sh)}"' for sh in all_) + "};")
    c.append("static const uint8_t aligns[] = {" + ", ".join(str(sh.align) for sh in all_) + "};")
    c.append(C_SUB)
    g += ["extern @c_fill(ptr, i64, i64, st) -> (st)", "extern @c_check(ptr, i64, i64, st) -> (st)",
          "extern @c_int(i64, i64, i64, st) -> (st)", "extern @c_f64(f64, i64, i64, st) -> (st)", "extern @c_f32(f32, i64, i64, st) -> (st)", "extern @c_i128(i128, i64, i64, st) -> (st)",
          "extern @c_twod(f64, st) -> (f64, f64, st)", "extern @c_twof(f32, st) -> (f32, f32, st)",
          "extern @c_mixl(f64, st) -> (f64, i64, st)", "extern @c_mixr(f32, st) -> (i64, f32, st)",
          "extern @c_half(f64, st) -> (f64, st)", "extern @c_halff(f32, st) -> (f32, st)", "extern @c_neg(i64, i128, st) -> (i128, st)",
          "extern @c_nine(f32, f64, f64, f64, f64, f64, f64, f64, f32, f64, st) -> (f64, st)",
          "extern @c_guard(ptr, i64, st) -> (st)",
          "extern @c_guarded(ptr, i64, st) -> (st)", "extern @c_page(i64, i64, st) -> (ptr, st)",
          "extern @c_d4(ptr, i64, i64, st) -> (st)", "extern @c_fill_d4(ptr, i64, st) -> (st)",
          "extern @c_dirty8(st) -> (i8 sext, st)", "extern @c_dirty16(st) -> (i16 zext, st)",
          "extern @c_dirty1(st) -> (i1 zext, st)", "extern @c_dirty32(st) -> (i32, st)",
          "extern @c_whole(i8 sext, i8 zext, i64, i64, i64, i64, i64, i64, i16 sext, st) -> (i64, st)",
          "extern @c_two(i64, st) -> (i64, i64, st)", "extern @c_drive(st) -> (st)", "extern @c_count(st) -> (i64, st)",
          "extern @qsort(ptr, i64, i64, ptr, st) -> (st)"]
    drive_c, body = [], []
    called = [sh for sh in all_ if not win or sh.align <= 16]
    for sh in called:
        i, nm = sh.idx, sh.name
        ni, nf = i * 5 % 9, i // 9 % 3
        g.append(f"extern @c_{i}(ptr sret @{nm}, " + "i64, " * ni + "ptr byval @D4, " * nf +
                 f"ptr byval @{nm}, i8 sext, f32, ptr byval @{nm}, i1 zext, i128, i16 zext, f64, i64, st) -> (st)")
        ints = [100 * j + i for j in range(ni)]
        n8 = -(i % 100) - 1
        b1, u16 = i & 1, 65535 - i
        # C's
        params = [f"int64_t i{j}" for j in range(ni)] + [f"struct D4 d{j}" for j in range(nf)]
        proto = ", ".join(params + [f"{sh.c_type} a, int8_t n, float f, {sh.c_type} b, bool t, __int128 w, uint16_t u, double g, int64_t z"])
        chk = "".join(f" c_int(i{j}, {v}, {i});" for j, v in enumerate(ints)) + "".join(f" c_d4(&d{j}.a, {10 * j}, {i});" for j in range(nf))
        c.append(f"{sh.c_type} c_{i}({proto});\n{sh.c_type} c_{i}({proto}) {{\n    SP();{chk}")
        c.append(f"    c_param(&a, {i}, 1); c_int(n, {n8}, {i}); c_param(&b, {i}, 2); c_int(t, {b1}, {i}); c_f32(f, {i}, {i}); c_i128(w, {i}, {i}); c_int(u, {u16}, {i}); c_f64(g, {i}, {i}); c_int(z, {i + 9}, {i});")
        c.append(f"    spoil(&a); spoil(&b);\n    {sh.c_type} r; c_fill((void *)&r, {i}, 3); return r;\n}}")
        inside = ni + nf + 9
        # C calls lowend's
        c.append(f"{sh.c_type} lw_{i}({proto});")
        args = ", ".join([f"{v}" for v in ints] + [f"d4({10 * j})" for j in range(nf)] + [f"a, {n8}, {i} - 0.25f, b, {b1}, i128({i}), {u16}, {i} + 0.5, {i + 9}"])
        drive_c.append(f"    {{ {sh.c_type} a, b, r; c_fill((void *)&a, {i}, 1); c_fill((void *)&b, {i}, 2); r = lw_{i}({args});"
                       f" c_check((void *)&r, {i}, 3); c_check((void *)&a, {i}, 1); c_check((void *)&b, {i}, 2); }}")
        n += inside + 3
        # lowend's own
        ps = ["%out: ptr sret @" + nm] + [f"%i{j}: i64" for j in range(ni)] + [f"%d{j}: ptr byval @D4" for j in range(nf)]
        body.append(f"func @lw_{i}({', '.join(ps)}, %a: ptr byval @{nm}, %n: i8, %f: f32, %b: ptr byval @{nm}, %t: i1, %w: i128, %u: i16, %g: f64, %z: i64, $s0) -> (st) export {{")
        body.append(f"  %id: i64 = const {i}")
        st = 0

        def say(call: str) -> None:
            nonlocal st
            body.append(f"  $s{st + 1} = {call.replace('$', f'$s{st}')}")
            st += 1

        def k(name: str, v: int, ty: str = "i64") -> str:
            body.append(f"  %{name}: {ty} = const {v}")
            return f"%{name}"

        for j, v in enumerate(ints):
            say(f"call @c_int(%i{j}, {k(f'wi{j}', v)}, %id, $)")
        for j in range(nf):
            say(f"call @c_d4(%d{j}, {k(f'wd{j}', 10 * j)}, %id, $)")
        k("one", 1), k("two", 2), k("three", 3)
        say("call @c_check(%a, %id, %one, $)")
        body.append("  %nx: i64 = sext %n\n  %tx: i64 = zext %t\n  %ux: i64 = zext %u")
        say(f"call @c_int(%nx, {k('wn', n8)}, %id, $)")
        say("call @c_check(%b, %id, %two, $)")
        say(f"call @c_int(%tx, {k('wt', b1)}, %id, $)")
        say(f"call @c_int(%ux, {k('wu', u16)}, %id, $)")
        say("call @c_f32(%f, %id, %id, $)")
        say("call @c_i128(%w, %id, %id, $)")
        say("call @c_f64(%g, %id, %id, $)")
        say(f"call @c_int(%z, {k('wz', i + 9)}, %id, $)")
        k("junk", 0x5b, "i8")
        say("store %a, %junk, $ align=1")
        say("store %b, %junk, $ align=1")
        say("call @c_fill(%out, %id, %three, $)")
        body.append(f"  return $s{st}\n}}\n")
        # lowend calls C's by name, by pointer, over its argument; and its own
        body.append(f"func @to_{i}($s0) -> (st) {{")
        st = 0
        k("id", i), k("one", 1), k("two", 2), k("three", 3)
        body.append(f"  %r: ptr, $s1 = slot $s0 size={sh.size + max(16, sh.align)} align={sh.align}")
        body.append(f"  %b: ptr, $s2 = slot $s1 size={sh.size} align={sh.align}")
        st = 2
        vals = [k(f"i{j}", v) for j, v in enumerate(ints)]
        for j in range(nf):
            body.append(f"  %d{j}: ptr, $s{st + 1} = slot $s{st} size=32 align=8")
            st += 1
            say(f"call @c_fill_d4(%d{j}, {k(f'kd{j}', 10 * j)}, $)")
            vals.append(f"%d{j}")
        body.append(f"  %a: ptr, $s{st + 1} = call @c_page(%id, %one, $s{st})")
        st += 1
        say("call @c_fill(%b, %id, %two, $)")
        k("n", n8 & 255, "i8"), k("t", b1, "i1"), k("u", u16, "i16"), k("z", i + 9)
        wide = (((i * 0x123456789) << 64) + ~i) % (1 << 128)
        body.append(f"  %fl: f32 = const {hexf(i - 0.25)}\n  %g: f64 = const {hexf(i + 0.5)}\n  %w: i128 = const {wide:#x}")
        body.append(f"  %f: ptr = symaddr @c_{i}")
        plain = ", ".join(vals + ["%a", "%n", "%fl", "%b", "%t", "%w", "%u", "%g", "%z"])
        typed = ", ".join([v + (" byval @D4" if v[1] == "d" else "") for v in vals] +
                          [f"%a byval @{nm}", "%n sext", "%fl", f"%b byval @{nm}", "%t zext", "%w", "%u zext", "%g", "%z"])
        for call in (f"call @c_{i}(%r, {plain}, $)", f"calli.c %f(%r sret @{nm}, {typed}, $)", f"call @lw_{i}(%r, {plain}, $)"):
            say("call @c_guard(%r, %id, $)")
            say(call)
            say("call @c_check(%r, %id, %three, $)")
            say("call @c_guarded(%r, %id, $)")
            say("call @c_check(%a, %id, %one, $)")
            say("call @c_check(%b, %id, %two, $)")
            n += inside + 4
        say(f"call @c_{i}(%b, {plain}, $)")
        say("call @c_check(%b, %id, %three, $)")
        n += inside + 1
        body.append(f"  return $s{st}\n}}\n")
    c.append("void c_drive(void) {\n    SP(); narrow(); scalars();")
    c += drive_c
    c.append("}\nint64_t c_count(void) { return count; }")
    n += 2
    g.append("\n" + "\n".join(body))
    g.append("""func @lw_narrow(%a: i8, %b: i16, %c: i1, %d: i32, %e: i64, %f: i64, %g: i64, %h: i64, %i: i8, %j: i16, %k: i1, %l: i32) -> (i64) export {
  %1: i64 = zext %a
  %2: i64 = zext %b
  %3: i64 = zext %c
  %4: i64 = zext %d
  %5: i64 = zext %i
  %6: i64 = zext %j
  %7: i64 = zext %k
  %8: i64 = zext %l
  %9: i64 = add %1, %2
  %10: i64 = add %9, %3
  %11: i64 = add %10, %4
  %12: i64 = add %11, %5
  %13: i64 = add %12, %6
  %14: i64 = add %13, %7
  %15: i64 = add %14, %8
  %16: i64 = add %15, %e
  %17: i64 = add %16, %f
  %18: i64 = add %17, %g
  %19: i64 = add %18, %h
  return %19
}

func @lw_neg8(%a: i8) -> (i8) export {
  %0: i8 = const 0
  %1: i8 = sub %0, %a
  return %1
}

func @order(%a: ptr, %b: ptr, $s) -> (i32, st) cabi {
  %x: i32, $1 = load %a, $s align=4
  %y: i32, $2 = load %b, $1 align=4
  %g: i1 = icmp.sgt %x, %y
  %l: i1 = icmp.slt %x, %y
  %gx: i32 = zext %g
  %lx: i32 = zext %l
  %r: i32 = sub %gx, %lx
  return %r, $2
}

func @lw_nine(%a: f32, %b: f64, %c: f64, %d: f64, %e: f64, %f: f64, %g: f64, %h: f64, %i: f32, %j: f64) -> (f64) export {
  %two: f64 = const 0x1p+1
  %0: f64 = fext %i
  %1: f64 = fmul %j, %two
  %2: f64 = fadd %1, %0
  %3: f64 = fmul %2, %two
  %4: f64 = fadd %3, %h
  %5: f64 = fmul %4, %two
  %6: f64 = fadd %5, %g
  %7: f64 = fmul %6, %two
  %8: f64 = fadd %7, %f
  %9: f64 = fmul %8, %two
  %10: f64 = fadd %9, %e
  %11: f64 = fmul %10, %two
  %12: f64 = fadd %11, %d
  %13: f64 = fmul %12, %two
  %14: f64 = fadd %13, %c
  %15: f64 = fmul %14, %two
  %16: f64 = fadd %15, %b
  %17: f64 = fmul %16, %two
  %18: f64 = fext %a
  %19: f64 = fadd %17, %18
  %20: f64 = const 0x1p-1
  %21: f64 = fadd %19, %20
  return %21
}

func @lw_half(%a: f64) -> (f64) export {
  %h: f64 = const 0x1p-1
  %r: f64 = fmul %a, %h
  return %r
}

func @lw_halff(%a: f32) -> (f32) export {
  %h: f32 = const 0x1p-1
  %r: f32 = fmul %a, %h
  return %r
}

func @lw_neg(%x: i64, %a: i128) -> (i128) export {
  %w: i128 = sext %x
  %r: i128 = sub %w, %a
  return %r
}

func @floats($s) -> (st) {
  %id: i64 = const 0
  %a: f64 = const 0x1.8p+1
  %b: f32 = const 0x1.cp+1
  %1: f64, $1 = call @c_half(%a, $s)
  %one: i64 = const 1
  $2 = call @c_f64(%1, %one, %id, $1)
  %2: f32, $3 = call @c_halff(%b, $2)
  %two: i64 = const 2
  $4 = call @c_f32(%2, %two, %id, $3)
  %w: i128 = const 0xfffffffa4fa4fa530000000000000006 ; -i128(5)
  %3: i128, $5 = call @c_neg(%id, %w, $4)
  %fv: i64 = const 5
  $7 = call @c_i128(%3, %fv, %id, $5)
  %8: f64, %9: f64, $8 = call @c_twod(%1, $7)
  %10: f64 = const 0x1p+1
  %11: f64 = fsub %9, %10
  $9 = call @c_f64(%8, %two, %id, $8)
  $10 = call @c_f64(%11, %two, %id, $9)
  %12: f32, %13: f32, $11 = call @c_twof(%2, $10)
  %three: i64 = const 3
  $12 = call @c_f32(%12, %three, %id, $11)
  %half: f32 = const 0x1p-1
  %13b: f32 = fsub %13, %half
  $13 = call @c_f32(%13b, %fv, %id, $12)
  %14: f64, %15: i64, $14 = call @c_mixl(%1, $13)
  %m7: i64 = const -7
  $15 = call @c_f64(%14, %two, %id, $14)
  $16 = call @c_int(%15, %m7, %id, $15)
  %16: i64, %17: f32, $17 = call @c_mixr(%2, $16)
  %m9: i64 = const -9
  $18 = call @c_int(%16, %m9, %id, $17)
  %17b: f32 = fsub %17, %half
  $19 = call @c_f32(%17b, %fv, %id, $18)
  %o: f64 = const 0x1p+0
  %of: f32 = const 0x1.8p+0
  %o1: f32 = const 0x1p+0
  %18: f64, $20 = call @c_nine(%o1, %o, %o, %o, %o, %o, %o, %o, %of, %o, $19)
  %19: i64, $21 = fcvt.s %18, $20
  %n: i64 = const 1151
  $22 = call @c_int(%19, %n, %id, $21)
  %p: ptr = symaddr @c_nine
  %20: f64, $23 = calli.c %p(%o1, %o, %o, %o, %o, %o, %o, %o, %of, %o, $22)
  %21: i64, $24 = fcvt.s %20, $23
  $25 = call @c_int(%21, %n, %id, $24)
  return $25
}

func @others($s) -> (st) {
  %id: i64 = const 0
  %d8: i8, $1 = call @c_dirty8($s)
  %d16: i16, $2 = call @c_dirty16($1)
  %d1: i1, $3 = call @c_dirty1($2)
  %d32: i32, $4 = call @c_dirty32($3)
  %x8: i64 = zext %d8
  %x16: i64 = zext %d16
  %x1: i64 = zext %d1
  %x32: i64 = zext %d32
  %w8: i64 = const 0x80
  %w16: i64 = const 0x8001
  %w1: i64 = const 1
  %w32: i64 = const 0x80000001
  $5 = call @c_int(%x8, %w8, %id, $4)
  $6 = call @c_int(%x16, %w16, %id, $5)
  $7 = call @c_int(%x1, %w1, %id, $6)
  $8 = call @c_int(%x32, %w32, %id, $7)
  %in: i64 = const 14
  %p: i64, %q: i64, $9 = call @c_two(%in, $8)
  %wp: i64 = const 15
  %wq: i64 = const 42
  $10 = call @c_int(%p, %wp, %id, $9)
  $11 = call @c_int(%q, %wq, %id, $10)
  %m: ptr, $12 = slot $11 size=16 align=8
  %v1: i64 = const 0xfffffffe00000007
  %v2: i64 = const 0x8000000000000003
  %eight: i64 = const 8
  %m2: ptr = ptradd %m, %eight
  $13 = store %m, %v1, $12 align=8
  $14 = store %m2, %v2, $13 align=8
  %four: i64 = const 4
  %cmp: ptr = symaddr @order
  $15 = call @qsort(%m, %four, %four, %cmp, $14)
  %r1: i64, $16 = load %m, $15 align=8
  %r2: i64, $17 = load %m2, $16 align=8
  %s1: i64 = const 0xfffffffe80000000
  %s2: i64 = const 0x0000000700000003
  $18 = call @c_int(%r1, %s1, %id, $17)
  $19 = call @c_int(%r2, %s2, %id, $18)
  %e8: i8 = const 0xfe
  %e16: i16 = const 0xfffd
  %e: i64, $20 = call @c_whole(%e8, %e8, %id, %id, %id, %id, %id, %id, %e16, $19)
  %we: i64 = const -2002746
  $21 = call @c_int(%e, %we, %id, $20)
  return $21
}
""")
    n += 9 + 4 + 13
    if win:
        for name, arg, tys, flds in TWO:
            old = next(x for x in g if x.startswith(f"extern @{name}("))
            g[g.index(old)] = f"extern @{name}_s(ptr sret @{name}_r, {arg}, st) -> (st)"
            size = 8 if tys == ("f32", "f32") else 16
            g.insert(1, f"struct @{name}_r {{ {flds} }} size={size} align={4 if size == 8 else 8}")
            al = [SIZE[t] for t in tys]
            g.append(f"""func @{name}(%a: {arg}, $0) -> ({tys[0]}, {tys[1]}, st) {{
  %m: ptr, $1 = slot $0 size={size} align=8
  $2 = call @{name}_s(%m, %a, $1)
  %k: i64 = const {size // 2}
  %q: ptr = ptradd %m, %k
  %x: {tys[0]}, $3 = load %m, $2 align={al[0]}
  %y: {tys[1]}, $4 = load %q, $3 align={al[1]}
  return %x, %y, $4
}}
""")
    g.append("func @drive($s0) -> (i64, st) {\n  $sf = call @floats($s0)\n  $s1 = call @others($sf)\n  $s2 = call @c_drive($s1)")
    st = 2
    for sh in called:
        g.append(f"  $s{st + 1} = call @to_{sh.idx}($s{st})")
        st += 1
    g.append(f"  %n: i64, $s{st + 1} = call @c_count($s{st})\n  return %n, $s{st + 1}\n}}")
    open(sys.argv[1], "w").write("\n".join(g) + "\n")
    open(sys.argv[2], "w").write("\n".join(c) + "\n")
    print(n)


main()
