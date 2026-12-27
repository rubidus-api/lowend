#!/usr/bin/env python3
"""Generate a comprehensive SysV AMD64 C-interop test suite (400 struct/union
shapes spanning sizes 1..40 bytes, plus register reversion, 16-byte stack
alignment, narrow stack args, 80-byte memcpy byval/sret, cabi callbacks incl.
qsort, calli.c incl. clang signed-char callee, aliasing, guard-page/canary
checks, assembly sret %rax check, and a pure-lowend self-test for lowend run).

Usage: python3 tests/sysv_gen.py <out.gir> <out.c> <out_asm.s>
"""
from __future__ import annotations

import random
import sys
from dataclasses import dataclass, field


def align_up(x: int, a: int) -> int:
    return (x + a - 1) // a * a


# Primitive field type specs: (gir_ty, c_ty, size, align, kind)
PRIMS = {
    "i1": ("i1", "_Bool", 1, 1, "bool"),
    "i8": ("i8", "uint8_t", 1, 1, "int"),
    "i16": ("i16", "uint16_t", 2, 2, "int"),
    "i32": ("i32", "uint32_t", 4, 4, "int"),
    "i64": ("i64", "uint64_t", 8, 8, "int"),
    "i128": ("i128", "unsigned __int128", 16, 16, "wide"),
    "f32": ("f32", "float", 4, 4, "f32"),
    "f64": ("f64", "double", 8, 8, "f64"),
    "ptr": ("ptr", "char *", 8, 8, "ptr"),
}


@dataclass
class FieldSpec:
    name: str
    gir_ty: str
    count: int
    off: int
    c_decl: str
    c_access: str  # expression relative to `s.`
    active: bool   # true if read/written in value tests (false for inactive union arm / pad)
    elem_ty: str = ""  # primitive key


@dataclass
class Shape:
    idx: int
    name: str
    size: int
    align: int
    is_union: bool
    packed: bool
    fields: list[FieldSpec] = field(default_factory=list)
    c_extra_defs: list[str] = field(default_factory=list)
    c_body_lines: list[str] = field(default_factory=list)
    offset_checks: list[tuple[str, int]] = field(default_factory=list)

    @property
    def active_fields(self) -> list[FieldSpec]:
        return [f for f in self.fields if f.active]

    @property
    def gir_decl(self) -> str:
        items = []
        for f in self.fields:
            rep = f"({f.count})" if f.count != 1 else ""
            items.append(f"{f.off}: {f.gir_ty}{rep}")
        return f"struct @{self.name} {{ {', '.join(items)} }} size={self.size} align={self.align}"

    @property
    def c_type(self) -> str:
        kw = "union" if self.is_union else "struct"
        return f"{kw} {self.name}"


def make_struct_from_items(
    idx: int,
    target_size: int,
    items: list[tuple[str, int]],
    packed: bool = False,
    forced_align: int = 0,
    nested_at: int = -1,
) -> Shape | None:
    """Build a struct shape from (prim_key, count) items, padding to target_size if needed."""
    name = f"S{idx}"
    off = 0
    max_al = 1
    fields: list[FieldSpec] = []
    c_lines: list[str] = []
    extra_defs: list[str] = []
    offset_checks: list[tuple[str, int]] = []

    for fi, (pk, cnt) in enumerate(items):
        gir_ty, c_ty, sz, al, _ = PRIMS[pk]
        if packed:
            eff_al = 1
        else:
            eff_al = al
        off = align_up(off, eff_al)
        if not packed:
            max_al = max(max_al, al)
        fname = f"f{fi}"
        if fi == nested_at and cnt == 1 and not packed:
            sub_name = f"N{idx}_{fi}"
            extra_defs.append(f"struct {sub_name} {{ {c_ty} v; }};")
            c_decl = f"struct {sub_name} {fname};"
            c_acc = f"{fname}.v"
            offset_checks.append((f"{fname}.v", off))
        elif cnt == 1:
            c_decl = f"{c_ty} {fname};"
            c_acc = fname
            offset_checks.append((fname, off))
        else:
            c_decl = f"{c_ty} {fname}[{cnt}];"
            c_acc = f"{fname}"
            offset_checks.append((f"{fname}[0]", off))
        c_lines.append(c_decl)
        fields.append(FieldSpec(fname, gir_ty, cnt, off, c_decl, c_acc, True, pk))
        off += sz * cnt

    if off > target_size:
        return None
    if forced_align:
        if target_size % forced_align != 0:
            return None
        if packed:
            return None
        if forced_align < max_al:
            return None
        if forced_align > max_al:
            # Apply _Alignas to the first field
            c_lines[0] = f"_Alignas({forced_align}) {c_lines[0]}"
            max_al = forced_align
    if target_size % max_al != 0:
        return None
    final_size = align_up(off, max_al)
    if final_size > target_size:
        return None
    if final_size < target_size:
        pad_n = target_size - final_size
        pfname = f"pad{idx}"
        if pad_n == 1:
            c_lines.append(f"uint8_t {pfname};")
            c_acc = pfname
        else:
            c_lines.append(f"uint8_t {pfname}[{pad_n}];")
            c_acc = f"{pfname}[0]"
        fields.append(FieldSpec(pfname, "i8", pad_n, off, c_lines[-1], c_acc, False, "i8"))
        offset_checks.append((c_acc, off))
        off += pad_n
    if align_up(off, max_al) != target_size:
        return None

    return Shape(
        idx=idx,
        name=name,
        size=target_size,
        align=max_al,
        is_union=False,
        packed=packed,
        fields=fields,
        c_extra_defs=extra_defs,
        c_body_lines=c_lines,
        offset_checks=offset_checks,
    )


def make_union_shape(
    idx: int,
    target_size: int,
    members: list[tuple[str, int]],
    active_i: int,
) -> Shape | None:
    name = f"S{idx}"
    max_al = 1
    max_sz = 0
    fields: list[FieldSpec] = []
    c_lines: list[str] = []
    offset_checks: list[tuple[str, int]] = []
    for fi, (pk, cnt) in enumerate(members):
        gir_ty, c_ty, sz, al, _ = PRIMS[pk]
        max_al = max(max_al, al)
        max_sz = max(max_sz, sz * cnt)
        fname = f"u{fi}"
        if cnt == 1:
            c_decl = f"{c_ty} {fname};"
            c_acc = fname
            offset_checks.append((fname, 0))
        else:
            c_decl = f"{c_ty} {fname}[{cnt}];"
            c_acc = fname
            offset_checks.append((f"{fname}[0]", 0))
        c_lines.append(c_decl)
        fields.append(FieldSpec(fname, gir_ty, cnt, 0, c_decl, c_acc, fi == active_i, pk))
    if max_sz > target_size:
        return None
    if target_size % max_al != 0:
        return None
    if align_up(max_sz, max_al) != target_size:
        return None
    return Shape(
        idx=idx,
        name=name,
        size=target_size,
        align=max_al,
        is_union=True,
        packed=False,
        fields=fields,
        c_body_lines=c_lines,
        offset_checks=offset_checks,
    )


def gen_shapes(rng: random.Random) -> list[Shape]:
    """Generate 400 distinct shapes: 10 for every size 1..40 bytes."""
    shapes: list[Shape] = []
    # Preferred primitive pool (weighted toward ABI-interesting types)
    pool_small = ["i8", "i1", "i16", "i32", "f32"]
    pool_all = ["i1", "i8", "i16", "i32", "i64", "f32", "f64", "ptr", "i128"]
    idx = 0
    for tsz in range(1, 41):
        made_sigs: set[tuple] = set()
        got = 0

        def try_add(sh: Shape | None, sig: tuple) -> bool:
            nonlocal idx, got
            if sh is None or sig in made_sigs or got >= 10:
                return False
            # Skip unaligned i128 field? No, SysV handles it as MEMORY; verify C agrees via _Static_assert.
            made_sigs.add(sig)
            shapes.append(sh)
            idx += 1
            got += 1
            return True

        # 1. Seed a few targeted ABI-interesting shapes per size when feasible
        # Exact packed unaligned (i8 + larger)
        if tsz >= 5:
            for pk in ["i16", "i32", "f32", "i64", "f64", "ptr"]:
                sz = PRIMS[pk][2]
                if 1 + sz <= tsz:
                    rem = tsz - 1 - sz
                    items = [("i8", 1), (pk, 1)]
                    if rem > 0:
                        items.append(("i8", rem))
                    sh = make_struct_from_items(idx, tsz, items, packed=True)
                    try_add(sh, ("pu", tuple(items)))
                    if got >= 2:
                        break

        # Exact packed aligned (all fields naturally aligned)
        if tsz >= 5:
            if tsz == 5:
                try_add(make_struct_from_items(idx, tsz, [("i32", 1), ("i8", 1)], packed=True), ("pa", 5))
            elif tsz == 6:
                try_add(make_struct_from_items(idx, tsz, [("i32", 1), ("i16", 1)], packed=True), ("pa", 6))
            elif tsz == 8:
                try_add(make_struct_from_items(idx, tsz, [("i32", 1), ("f32", 1)], packed=True), ("pa", 8))
            elif tsz == 9:
                try_add(make_struct_from_items(idx, tsz, [("f32", 2), ("i8", 1)], packed=True), ("pa", 9))
            elif tsz == 12:
                try_add(make_struct_from_items(idx, tsz, [("f64", 1), ("f32", 1)], packed=True), ("pa", 12))
            elif tsz == 13:
                try_add(make_struct_from_items(idx, tsz, [("f64", 1), ("i32", 1), ("i8", 1)], packed=True), ("pa", 13))
            elif tsz == 16:
                try_add(make_struct_from_items(idx, tsz, [("i128", 1)], packed=True), ("pa", 16))
            elif tsz >= 17:
                items = [("i64", 1), ("f64", 1), ("i8", tsz - 16)]
                try_add(make_struct_from_items(idx, tsz, items, packed=True), ("pa", tuple(items)))

        # Over-aligned NO_CLASS tail on multiples of 16
        if tsz in (16, 32):
            for pk in ["i8", "f32", "i32"]:
                items = [(pk, 1)]
                sh = make_struct_from_items(idx, tsz, items, forced_align=16)
                try_add(sh, ("oa16", pk))

        # Union shapes
        if tsz == 1:
            try_add(make_union_shape(idx, tsz, [("i8", 1), ("i1", 1)], 0), ("u", "i8", "i1"))
            try_add(make_union_shape(idx, tsz, [("i1", 1), ("i8", 1)], 0), ("u", "i1", "i8"))
        elif tsz == 4:
            try_add(make_union_shape(idx, tsz, [("i32", 1), ("f32", 1)], 0), ("u", "i32", "f32"))
            try_add(make_union_shape(idx, tsz, [("f32", 1), ("i8", 4)], 0), ("u", "f32", "i8x4"))
        elif tsz == 8:
            try_add(make_union_shape(idx, tsz, [("i64", 1), ("f64", 1)], 0), ("u", "i64", "f64"))
            try_add(make_union_shape(idx, tsz, [("f32", 2), ("i64", 1)], 0), ("u", "f32x2", "i64"))
        elif tsz == 12:
            try_add(make_union_shape(idx, tsz, [("f32", 3), ("i32", 3)], 0), ("u", "f32x3", "i32x3"))
        elif tsz == 16:
            try_add(make_union_shape(idx, tsz, [("f64", 2), ("i128", 1)], 0), ("u", "f64x2", "i128"))
            try_add(make_union_shape(idx, tsz, [("f32", 3), ("f64", 1)], 0), ("u", "f32x3", "f64"))
        elif tsz % 8 == 0:
            n = tsz // 8
            try_add(make_union_shape(idx, tsz, [("f64", n), ("i64", n)], 0), ("u", "f64", n))
            try_add(make_union_shape(idx, tsz, [("i8", tsz), ("ptr", n)], 1), ("u", "ptr", n))
        elif tsz % 4 == 0:
            n = tsz // 4
            try_add(make_union_shape(idx, tsz, [("f32", n), ("i32", n)], 0), ("u", "f32", n))

        # Nested struct on first field if size allows
        if tsz >= 8 and got < 10:
            for pk in ["i32", "f32", "i64", "f64", "i16"]:
                if PRIMS[pk][2] <= tsz:
                    rem = tsz - PRIMS[pk][2]
                    items = [(pk, 1)]
                    if rem > 0:
                        items.append(("i8", rem))
                    sh = make_struct_from_items(idx, tsz, items, packed=False, nested_at=0)
                    if try_add(sh, ("nest", pk, rem)):
                        break

        # Ensure mixed INT+SSE for 8, 12, 16, 20, 24
        if tsz in (8, 12, 16):
            if tsz == 8:
                try_add(make_struct_from_items(idx, tsz, [("i32", 1), ("f32", 1)]), ("is", 8))
                try_add(make_struct_from_items(idx, tsz, [("f32", 1), ("i32", 1)]), ("si", 8))
            elif tsz == 12:
                try_add(make_struct_from_items(idx, tsz, [("f32", 3)]), ("fff", 12))
                try_add(make_struct_from_items(idx, tsz, [("i32", 1), ("f32", 2)]), ("iff", 12))
            elif tsz == 16:
                try_add(make_struct_from_items(idx, tsz, [("i64", 1), ("f64", 1)]), ("id", 16))
                try_add(make_struct_from_items(idx, tsz, [("f64", 1), ("i64", 1)]), ("di", 16))
                try_add(make_struct_from_items(idx, tsz, [("f32", 4)]), ("f4", 16))

        # Random diverse structs until we have 10 for this size
        attempts = 0
        while got < 10 and attempts < 500:
            attempts += 1
            packed = (attempts % 3 == 0) and tsz >= 2
            pool = pool_small if tsz < 8 else pool_all
            items: list[tuple[str, int]] = []
            cur = 0
            max_al = 1
            nfields = rng.randint(1, min(6, max(1, tsz)))
            for _ in range(nfields):
                pk = rng.choice(pool)
                _, _, sz, al, _ = PRIMS[pk]
                eff_al = 1 if packed else al
                cand_off = align_up(cur, eff_al)
                if cand_off + sz > tsz:
                    continue
                max_cnt = min(4, (tsz - cand_off) // sz)
                cnt = 1 if rng.random() < 0.7 else rng.randint(1, max_cnt)
                items.append((pk, cnt))
                cur = cand_off + sz * cnt
                if not packed:
                    max_al = max(max_al, al)
            if not items:
                continue
            if tsz % max_al != 0:
                if attempts > 150:
                    # Fallback to byte-based shape with distinct counts/types
                    parts: list[tuple[str, int]] = []
                    left = tsz
                    while left > 0:
                        pk = rng.choice(["i8", "i1"])
                        take = 1 if (pk == "i1" or rng.random() < 0.5) else rng.randint(1, min(left, 4))
                        parts.append((pk, take))
                        left -= take
                    sh = make_struct_from_items(idx, tsz, parts, packed=False)
                    try_add(sh, ("fb", tuple(parts)))
                continue
            forced = 0
            if not packed and max_al < 16 and tsz in (16, 32) and rng.random() < 0.2:
                forced = 16
            nested_at = 0 if (not packed and forced == 0 and rng.random() < 0.25 and items[0][1] == 1) else -1
            sh = make_struct_from_items(idx, tsz, items, packed=packed, forced_align=forced, nested_at=nested_at)
            try_add(sh, (packed, forced, nested_at >= 0, tuple(items)))

        # Final deterministic fallback for tsz==1 or tight sizes
        fb_n = 0
        while got < 10:
            fb_n += 1
            if tsz == 1:
                pk = "i8" if fb_n % 2 == 0 else "i1"
                packed = fb_n % 3 == 0
                sh = make_struct_from_items(idx, 1, [(pk, 1)], packed=packed)
                try_add(sh, ("t1", fb_n))
            elif tsz == 2:
                items = [("i16", 1)] if fb_n == 1 else [("i8", 1 if fb_n % 2 else 2)]
                if items[0] == ("i8", 1):
                    items.append(("i1", 1))
                sh = make_struct_from_items(idx, 2, items, packed=(fb_n % 3 == 0))
                try_add(sh, ("t2", fb_n))
            else:
                left = tsz
                items = []
                k = fb_n
                while left > 0:
                    if left >= 2 and (k & 1):
                        items.append(("i16", 1))
                        left -= 2
                    elif (k & 2):
                        items.append(("i1", 1))
                        left -= 1
                    else:
                        items.append(("i8", 1))
                        left -= 1
                    k = (k >> 1) ^ (left * 3)
                sh = make_struct_from_items(idx, tsz, items, packed=True)
                try_add(sh, ("tfb", fb_n))
    assert len(shapes) == 400, f"expected 400 shapes, got {len(shapes)}"
    return shapes


def int_mask(ty: str) -> int:
    if ty == "i1":
        return 1
    if ty == "i8":
        return 0xFF
    if ty == "i16":
        return 0xFFFF
    if ty == "i32":
        return 0xFFFFFFFF
    if ty == "i64":
        return (1 << 64) - 1
    return (1 << 128) - 1


def field_in_val(shape_idx: int, elem_idx: int, ty: str) -> int:
    """Distinct non-commutative input bit pattern for a field element."""
    if ty == "i1":
        return (shape_idx * 3 + elem_idx * 5 + 1) & 1
    if ty in ("f32", "f64"):
        # Exact binary quarter-step floats: negative and positive mix
        mag = ((shape_idx * 7 + elem_idx * 13) % 63) + 1
        sign = -1.0 if ((shape_idx + elem_idx) & 1) else 1.0
        val = sign * (mag * 0.25)
        import struct
        if ty == "f32":
            return struct.unpack("<I", struct.pack("<f", val))[0]
        return struct.unpack("<Q", struct.pack("<d", val))[0]
    if ty == "ptr":
        return (shape_idx * 5 + elem_idx * 3) % 1024
    # Integer / i128
    base = ((shape_idx + 1) * 0x9E3779B97F4A7C15 + (elem_idx + 1) * 0xBF58476D1CE4E5B9) & ((1 << 64) - 1)
    if ty == "i128":
        hi = ((shape_idx + 3) * 0x94D049BB133111EB + (elem_idx + 7) * 0xD6E8FEB86659FD93) & ((1 << 64) - 1)
        return base | (hi << 64)
    return base & int_mask(ty)


def field_out_val(shape_idx: int, elem_idx: int, ty: str) -> int:
    """Distinct transformed output value (never a sum!)."""
    iv = field_in_val(shape_idx, elem_idx, ty)
    if ty == "i1":
        return iv ^ 1
    if ty in ("f32", "f64"):
        import struct
        if ty == "f32":
            f = struct.unpack("<f", struct.pack("<I", iv))[0]
            return struct.unpack("<I", struct.pack("<f", f + 1.25))[0]
        d = struct.unpack("<d", struct.pack("<Q", iv))[0]
        return struct.unpack("<Q", struct.pack("<d", d - 2.5))[0]
    if ty == "ptr":
        return (iv + 7) % 1024
    if ty == "i128":
        xor_k = ((0xA55A0F0F12345678 + elem_idx * 0x111) | ((0x5AA5F0F087654321 + shape_idx * 0x222) << 64))
        return iv ^ xor_k
    xor_k = (0x5A + elem_idx * 17 + shape_idx * 31) & int_mask(ty)
    return (iv ^ xor_k) & int_mask(ty)


def gir_hex(val: float) -> str:
    s = val.hex()
    m, exp = s.split("p")
    if "." in m:
        m = m.rstrip("0").rstrip(".")
    return f"{m}p{exp}"


def float_gir_hex(bits: int, ty: str) -> str:
    import struct
    if ty == "f32":
        return gir_hex(struct.unpack("<f", struct.pack("<I", bits))[0])
    return gir_hex(struct.unpack("<d", struct.pack("<Q", bits))[0])


def float_c_lit(bits: int, ty: str) -> str:
    import struct
    if ty == "f32":
        return struct.unpack("<f", struct.pack("<I", bits))[0].hex() + "f"
    return struct.unpack("<d", struct.pack("<Q", bits))[0].hex()


def emit_files(gir_path: str, c_path: str, asm_path: str) -> None:
    rng = random.Random(20261221)
    shapes = gen_shapes(rng)

    gir: list[str] = []
    c: list[str] = []

    gir.append("gir 1 ptrbits=64")
    # Struct declarations (400 shapes + ABI edge structs + 80B struct)
    for sh in shapes:
        gir.append(sh.gir_decl)
    gir.append("struct @Big80 { 0: i64(10) } size=80 align=8")
    gir.append("struct @I16 { 0: i64, 8: i64 } size=16 align=8")
    gir.append("struct @D16 { 0: f64, 8: f64 } size=16 align=8")
    gir.append("struct @ID16 { 0: i64, 8: f64 } size=16 align=8")
    gir.append("struct @A16S { 0: i64 } size=16 align=16")
    gir.append("struct @A32S { 0: i64, 24: i64 } size=32 align=16")
    gir.append("struct @EdgeS24 { 0: i64, 8: i64, 16: i64 } size=24 align=8")
    gir.append("struct @EdgeS3 { 0: i8, 1: i8, 2: i8 } size=3 align=1")
    gir.append("struct @EdgeS5 { 0: i8, 1: i32 } size=5 align=1")
    gir.append("struct @EdgeS12 { 0: f32, 4: f32, 8: f32 } size=12 align=4")
    gir.append("struct @EdgeS17 { 0: i64, 8: i64, 16: i8 } size=17 align=1")
    gir.append("struct @Item { 0: i32, 4: i32 } size=8 align=4")
    gir.append("struct @CBReg { 0: i32, 4: f32 } size=8 align=4")
    gir.append("struct @CBMem { 0: i64, 8: f64, 16: i32, 20: i32 } size=24 align=8")

    # Extern declarations
    gir.append("extern @c_base(st) -> (ptr, st)")
    gir.append("extern @c_fail(i64, st) -> (st)")
    gir.append("extern @c_print_ok(i64, st) -> (st)")
    gir.append("extern @c_check_all_lw(st) -> (i64, st)")
    gir.append("extern @c_rev_i16(i64, i64, i64, i64, i64, ptr byval @I16, i64, st) -> (i64, st)")
    gir.append("extern @c_rev_d16(f64, f64, f64, f64, f64, f64, f64, ptr byval @D16, f64, st) -> (i64, st)")
    gir.append("extern @c_rev_id16(i64, i64, i64, i64, i64, i64, ptr byval @ID16, f64, st) -> (i64, st)")
    gir.append("extern @c_stk_a16(i64, i64, i64, i64, i64, i64, i64, ptr byval @A16S, i64, st) -> (i64, st)")
    gir.append("extern @c_stk_a32(i64, i64, i64, i64, i64, i64, i64, ptr byval @A32S, i64, st) -> (i64, st)")
    gir.append("extern @c_stk_i128(i64, i64, i64, i64, i64, i64, i64, i128, i64, st) -> (i64, st)")
    gir.append("extern @c_stk_f9(f64, f64, f64, f64, f64, f64, f64, f64, f64, f32, st) -> (i64, st)")
    gir.append("extern @c_stk_narrow(i64, i64, i64, i64, i64, i64, i8 sext, i8 zext, i16 sext, i16 zext, i1 zext, st) -> (i64, st)")
    gir.append("extern @c_big80(ptr sret @Big80, i64, ptr byval @Big80, i64, st) -> (st)")
    gir.append("extern @c_schar_fp(i8 sext, i8 zext, i16 sext, i16 zext, i1 zext, i64, i8 sext, i16 sext, st) -> (i64, st)")
    gir.append("extern @c_run_qsort(ptr, st) -> (i64, st)")
    gir.append("extern @c_run_ho(ptr, ptr, st) -> (i64, st)")
    gir.append("extern @c_run_guard_pages(st) -> (i64, st)")
    gir.append("extern @a_check_sret24(st) -> (i64, st)")
    gir.append("extern @c_alias_s3(ptr sret @EdgeS3, ptr byval @EdgeS3, st) -> (st)")
    gir.append("extern @c_alias_s12(ptr sret @EdgeS12, ptr byval @EdgeS12, st) -> (st)")
    gir.append("extern @c_alias_s24(ptr sret @EdgeS24, ptr byval @EdgeS24, st) -> (st)")
    for sh in shapes:
        gir.append(f"extern @c_s_{sh.idx}(ptr sret @{sh.name}, i64, ptr byval @{sh.name}, i64, f64, st) -> (st)")

    # C header
    c.append("#define _DEFAULT_SOURCE")
    c.append("#include <stdalign.h>")
    c.append("#include <stdbool.h>")
    c.append("#include <stddef.h>")
    c.append("#include <stdint.h>")
    c.append("#include <stdio.h>")
    c.append("#include <stdlib.h>")
    c.append("#include <string.h>")
    c.append("#include <sys/mman.h>")
    c.append("")
    c.append("static char sentinel_buf[2048];")
    c.append("char *c_base(void) { return sentinel_buf; }")
    c.append("void c_fail(int64_t code) { fprintf(stderr, \"sysv_gen: FAIL code %lld\\n\", (long long)code); exit(1); }")
    c.append("void c_print_ok(int64_t n) { printf(\"%lld\\n\", (long long)n); }")
    c.append("")

    # Emit C struct definitions + Static asserts
    for sh in shapes:
        for ed in sh.c_extra_defs:
            c.append(ed)
        kw = "union" if sh.is_union else "struct"
        attr = " __attribute__((packed))" if sh.packed else ""
        c.append(f"{kw}{attr} {sh.name} {{")
        for line in sh.c_body_lines:
            c.append(f"  {line}")
        c.append("};")
        c.append(f"_Static_assert(sizeof({sh.c_type}) == {sh.size}, \"size {sh.name}\");")
        c.append(f"_Static_assert(_Alignof({sh.c_type}) == {sh.align}, \"align {sh.name}\");")
        for fld, off in sh.offset_checks:
            c.append(f"_Static_assert(offsetof({sh.c_type}, {fld}) == {off}, \"off {sh.name}.{fld}\");")

    c.append("""
struct Big80 { uint64_t a[10]; };
struct I16 { int64_t a, b; };
struct D16 { double a, b; };
struct ID16 { int64_t a; double b; };
struct A16S { _Alignas(16) uint64_t a; };
struct A32S { _Alignas(16) uint64_t a; uint64_t p1, p2; uint64_t b; };
struct EdgeS24 { uint64_t a, b, c; };
struct __attribute__((packed)) EdgeS3 { uint8_t a, b, c; };
struct __attribute__((packed)) EdgeS5 { uint8_t a; uint32_t b; };
struct EdgeS12 { float a, b, c; };
struct __attribute__((packed)) EdgeS17 { uint64_t a, b; uint8_t c; };
struct Item { int32_t key, val; };
struct CBReg { int32_t a; float b; };
struct CBMem { uint64_t a; double b; int32_t c, d; };
_Static_assert(sizeof(struct Big80) == 80 && _Alignof(struct Big80) == 8, "Big80");
_Static_assert(sizeof(struct A16S) == 16 && _Alignof(struct A16S) == 16, "A16S");
_Static_assert(sizeof(struct A32S) == 32 && _Alignof(struct A32S) == 16, "A32S");
_Static_assert(sizeof(struct EdgeS3) == 3 && _Alignof(struct EdgeS3) == 1, "S3");
_Static_assert(sizeof(struct EdgeS5) == 5 && _Alignof(struct EdgeS5) == 1, "S5");
_Static_assert(sizeof(struct EdgeS12) == 12 && _Alignof(struct EdgeS12) == 4, "S12");
_Static_assert(sizeof(struct EdgeS17) == 17 && _Alignof(struct EdgeS17) == 1, "S17");
_Static_assert(sizeof(struct EdgeS24) == 24 && _Alignof(struct EdgeS24) == 8, "S24");
_Static_assert(sizeof(struct CBReg) == 8 && _Alignof(struct CBReg) == 4, "CBReg");
_Static_assert(sizeof(struct CBMem) == 24 && _Alignof(struct CBMem) == 8, "CBMem");

static uint32_t f32_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t f64_bits(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static float bits_f32(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static double bits_f64(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }

/* Prototypes for lowend exported functions */
""")
    for sh in shapes:
        c.append(f"{sh.c_type} lw_s_{sh.idx}(int64_t, {sh.c_type}, int64_t, double);")
    c.append("""
struct Big80 lw_big80(int64_t, struct Big80, int64_t);
struct EdgeS24 lw_sret24(uint64_t, uint64_t, uint64_t);
struct EdgeS3 lw_s3_echo(struct EdgeS3);
struct EdgeS5 lw_s5_echo(struct EdgeS5);
struct EdgeS12 lw_s12_echo(struct EdgeS12);
void lw_guard_s3(struct EdgeS3 *out, struct EdgeS3 *in);
void lw_guard_s5(struct EdgeS5 *out, struct EdgeS5 *in);
void lw_guard_s12(struct EdgeS12 *out, struct EdgeS12 *in);
void lw_guard_s17(struct EdgeS17 *out, struct EdgeS17 *in);
int64_t lw_rev_i16(int64_t, int64_t, int64_t, int64_t, int64_t, struct I16, int64_t);
int64_t lw_stk_a16(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, struct A16S, int64_t);
int64_t lw_stk_i128(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, unsigned __int128, int64_t);
int64_t lw_stk_narrow(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int8_t, uint8_t, int16_t, uint16_t, bool);
""")

    # Emit C shape functions: c_s_k (called by lowend)
    for sh in shapes:
        pre_v = 0x10000 + sh.idx * 7
        post_i_v = -0x20000 - sh.idx * 11
        post_f_v = (sh.idx % 31 + 1) * 0.5
        c.append(f"{sh.c_type} c_s_{sh.idx}(int64_t pre, {sh.c_type} in, int64_t post_i, double post_f) {{")
        c.append(f"  if (pre != {pre_v}LL || post_i != {post_i_v}LL || f64_bits(post_f) != f64_bits({post_f_v.hex()})) c_fail({10000 + sh.idx});")
        c.append(f"  {sh.c_type} out; memset(&out, 0, sizeof(out));")
        eidx = 0
        for f in sh.active_fields:
            for ci in range(f.count):
                acc = f"in.{f.c_access}" + (f"[{ci}]" if f.count > 1 else "")
                oacc = f"out.{f.c_access}" + (f"[{ci}]" if f.count > 1 else "")
                iv = field_in_val(sh.idx, eidx, f.elem_ty)
                ov = field_out_val(sh.idx, eidx, f.elem_ty)
                if f.elem_ty == "i1":
                    c.append(f"  if (({acc} ? 1 : 0) != {iv}) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = {'true' if ov else 'false'};")
                elif f.elem_ty == "f32":
                    c.append(f"  if (f32_bits({acc}) != 0x{iv:x}u) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = bits_f32(0x{ov:x}u);")
                elif f.elem_ty == "f64":
                    c.append(f"  if (f64_bits({acc}) != 0x{iv:x}ULL) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = bits_f64(0x{ov:x}ULL);")
                elif f.elem_ty == "ptr":
                    c.append(f"  if ({acc} != sentinel_buf + {iv}) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = sentinel_buf + {ov};")
                elif f.elem_ty == "i128":
                    lo, hi = iv & ((1 << 64) - 1), iv >> 64
                    olo, ohi = ov & ((1 << 64) - 1), ov >> 64
                    c.append(f"  if ({acc} != (((unsigned __int128)0x{hi:x}ULL << 64) | 0x{lo:x}ULL)) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = ((unsigned __int128)0x{ohi:x}ULL << 64) | 0x{olo:x}ULL;")
                else:
                    sfx = "ULL" if f.elem_ty == "i64" else "u"
                    c.append(f"  if ({acc} != 0x{iv:x}{sfx}) c_fail({20000 + sh.idx});")
                    c.append(f"  {oacc} = 0x{ov:x}{sfx};")
                eidx += 1
        c.append("  return out;")
        c.append("}")

    # Emit c_check_all_lw split into 20 small functions so -O2 stays linear and fast
    for gidx in range(20):
        c.append(f"static void c_chk_{gidx}(void) {{")
        for sh in shapes[gidx * 20 : (gidx + 1) * 20]:
            pre_v = 0x10000 + sh.idx * 7
            post_i_v = -0x20000 - sh.idx * 11
            post_f_v = (sh.idx % 31 + 1) * 0.5
            c.append("  {")
            c.append(f"    {sh.c_type} in; memset(&in, 0, sizeof(in));")
            eidx = 0
            for f in sh.active_fields:
                for ci in range(f.count):
                    iacc = f"in.{f.c_access}" + (f"[{ci}]" if f.count > 1 else "")
                    iv = field_in_val(sh.idx, eidx, f.elem_ty)
                    if f.elem_ty == "i1":
                        c.append(f"    {iacc} = {'true' if iv else 'false'};")
                    elif f.elem_ty == "f32":
                        c.append(f"    {iacc} = bits_f32(0x{iv:x}u);")
                    elif f.elem_ty == "f64":
                        c.append(f"    {iacc} = bits_f64(0x{iv:x}ULL);")
                    elif f.elem_ty == "ptr":
                        c.append(f"    {iacc} = sentinel_buf + {iv};")
                    elif f.elem_ty == "i128":
                        lo, hi = iv & ((1 << 64) - 1), iv >> 64
                        c.append(f"    {iacc} = ((unsigned __int128)0x{hi:x}ULL << 64) | 0x{lo:x}ULL;")
                    else:
                        sfx = "ULL" if f.elem_ty == "i64" else "u"
                        c.append(f"    {iacc} = 0x{iv:x}{sfx};")
                    eidx += 1
            c.append(f"    {sh.c_type} out = lw_s_{sh.idx}({pre_v}LL, in, {post_i_v}LL, {post_f_v.hex()});")
            eidx = 0
            for f in sh.active_fields:
                for ci in range(f.count):
                    oacc = f"out.{f.c_access}" + (f"[{ci}]" if f.count > 1 else "")
                    ov = field_out_val(sh.idx, eidx, f.elem_ty)
                    if f.elem_ty == "i1":
                        c.append(f"    if (({oacc} ? 1 : 0) != {ov}) c_fail({30000 + sh.idx});")
                    elif f.elem_ty == "f32":
                        c.append(f"    if (f32_bits({oacc}) != 0x{ov:x}u) c_fail({30000 + sh.idx});")
                    elif f.elem_ty == "f64":
                        c.append(f"    if (f64_bits({oacc}) != 0x{ov:x}ULL) c_fail({30000 + sh.idx});")
                    elif f.elem_ty == "ptr":
                        c.append(f"    if ({oacc} != sentinel_buf + {ov}) c_fail({30000 + sh.idx});")
                    elif f.elem_ty == "i128":
                        lo, hi = ov & ((1 << 64) - 1), ov >> 64
                        c.append(f"    if ({oacc} != (((unsigned __int128)0x{hi:x}ULL << 64) | 0x{lo:x}ULL)) c_fail({30000 + sh.idx});")
                    else:
                        sfx = "ULL" if f.elem_ty == "i64" else "u"
                        c.append(f"    if ({oacc} != 0x{ov:x}{sfx}) c_fail({30000 + sh.idx});")
                    eidx += 1
            c.append("  }")
        c.append("}")
    c.append("int64_t c_check_all_lw(void) {")
    for gidx in range(20):
        c.append(f"  c_chk_{gidx}();")
    # Also test C -> lowend for ABI edge cases
    c.append("""
  {
    struct Big80 bi, bo;
    for (int i = 0; i < 10; i++) bi.a[i] = 0x10000ULL + (uint64_t)i * 0x111ULL;
    bo = lw_big80(55, bi, 77);
    for (int i = 0; i < 10; i++) if (bo.a[i] != bi.a[9 - i] + (uint64_t)i) c_fail(40001);
  }
  {
    struct I16 x = {0xaa11, 0xbb22};
    if (lw_rev_i16(1, 2, 3, 4, 5, x, 0x77) != (1 + 2 + 3 + 4 + 5 + 0xaa11 + 0xbb22 + 0x77)) c_fail(40002);
  }
  {
    struct A16S x = {0x123456789abcdef0ULL};
    if (lw_stk_a16(1, 2, 3, 4, 5, 6, 7, x, 99) != (int64_t)(1+2+3+4+5+6+7+99+0x123456789abcdef0ULL)) c_fail(40003);
  }
  {
    unsigned __int128 w = ((unsigned __int128)0x5555666677778888ULL << 64) | 0x1111222233334444ULL;
    if (lw_stk_i128(1, 2, 3, 4, 5, 6, 7, w, 88) != (int64_t)(1+2+3+4+5+6+7+88+0x1111222233334444ULL+0x5555666677778888ULL)) c_fail(40004);
  }
  {
    if (lw_stk_narrow(1, 2, 3, 4, 5, 6, -100, 200, -30000, 60000, true) != (1+2+3+4+5+6-100+200-30000+60000+1)) c_fail(40005);
  }
  return 1;
}

int64_t c_rev_i16(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, struct I16 s, int64_t t) {
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && s.a == 0xaa11 && s.b == 0xbb22 && t == 0x77) ? 1 : 0;
}
int64_t c_rev_d16(double a, double b, double cc, double d, double e, double f, double g, struct D16 s, double t) {
  return (a == 1.0 && b == 2.0 && cc == 3.0 && d == 4.0 && e == 5.0 && f == 6.0 && g == 7.0 && s.a == 11.5 && s.b == 22.5 && t == 99.0) ? 1 : 0;
}
int64_t c_rev_id16(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, int64_t f, struct ID16 s, double t) {
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && f == 6 && s.a == 0x4444 && s.b == 8.5 && t == 33.0) ? 1 : 0;
}
int64_t c_stk_a16(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, int64_t f, int64_t g, struct A16S s, int64_t h) {
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && f == 6 && g == 7 && s.a == 0x123456789abcdef0ULL && h == 99) ? 1 : 0;
}
int64_t c_stk_a32(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, int64_t f, int64_t g, struct A32S s, int64_t h) {
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && f == 6 && g == 7 && s.a == 0x1111222233334444ULL && s.b == 0x9999aaaabbbbccccULL && h == 123) ? 1 : 0;
}
int64_t c_stk_i128(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, int64_t f, int64_t g, unsigned __int128 w, int64_t h) {
  unsigned __int128 want = ((unsigned __int128)0x5555666677778888ULL << 64) | 0x1111222233334444ULL;
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && f == 6 && g == 7 && w == want && h == 88) ? 1 : 0;
}
int64_t c_stk_f9(double a, double b, double cc, double d, double e, double f, double g, double h, double i, float j) {
  return (a == 1.0 && b == 2.0 && cc == 3.0 && d == 4.0 && e == 5.0 && f == 6.0 && g == 7.0 && h == 8.0 && i == 9.0 && j == 10.5f) ? 1 : 0;
}
int64_t c_stk_narrow(int64_t a, int64_t b, int64_t cc, int64_t d, int64_t e, int64_t f, int8_t s8, uint8_t u8, int16_t s16, uint16_t u16, bool bl) {
  return (a == 1 && b == 2 && cc == 3 && d == 4 && e == 5 && f == 6 && s8 == -100 && u8 == 200 && s16 == -30000 && u16 == 60000 && bl == true) ? 1 : 0;
}
struct Big80 c_big80(int64_t pre, struct Big80 in, int64_t post) {
  if (pre != 55 || post != 77) c_fail(40010);
  struct Big80 out;
  for (int i = 0; i < 10; i++) out.a[i] = in.a[9 - i] + (uint64_t)i;
  return out;
}
__attribute__((noinline))
int64_t c_schar_fp(int8_t s8, uint8_t u8, int16_t s16, uint16_t u16, bool bl, int64_t x, int8_t st8, int16_t st16) {
  return (int64_t)s8 * 1000 + (int64_t)u8 * 100 + (int64_t)s16 * 10 + (int64_t)u16 + (bl ? 1 : 0) + x + (int64_t)st8 * 7 + (int64_t)st16 * 3;
}
struct EdgeS3 c_alias_s3(struct EdgeS3 in) { struct EdgeS3 o = {in.c, in.b, in.a}; return o; }
struct EdgeS12 c_alias_s12(struct EdgeS12 in) { struct EdgeS12 o = {in.c, in.b + 1.0f, in.a + 2.0f}; return o; }
struct EdgeS24 c_alias_s24(struct EdgeS24 in) { struct EdgeS24 o = {in.c, in.b ^ 0x55ULL, in.a + 9}; return o; }

int64_t c_run_qsort(void *cmp_fn) {
  struct Item arr[8] = {{5, 50}, {-2, 20}, {9, 90}, {0, 0}, {3, 30}, {-7, 70}, {5, 51}, {1, 10}};
  qsort(arr, 8, sizeof(arr[0]), (int (*)(const void *, const void *))cmp_fn);
  for (int i = 1; i < 8; i++) if (arr[i - 1].key > arr[i].key) return 0;
  return (arr[0].key == -7 && arr[7].key == 9) ? 1 : 0;
}
int64_t c_run_ho(void *cb_reg_p, void *cb_mem_p) {
  struct CBReg (*cb_reg)(struct CBReg, int64_t) = cb_reg_p;
  struct CBMem (*cb_mem)(struct CBMem, double) = cb_mem_p;
  struct CBReg r = cb_reg((struct CBReg){10, 1.5f}, 7);
  if (r.a != 17 || f32_bits(r.b) != f32_bits(3.0f)) return 0;
  struct CBMem m = cb_mem((struct CBMem){100, 2.5, 3, 4}, 5.5);
  if (m.a != 107 || f64_bits(m.b) != f64_bits(8.0) || m.c != 4 || m.d != 3) return 0;
  return 1;
}
int64_t c_run_guard_pages(void) {
  long pg = 4096;
  uint8_t *buf = mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (buf == MAP_FAILED) return 0;
  if (mprotect(buf + pg, (size_t)pg, PROT_NONE) != 0) { munmap(buf, (size_t)pg * 2); return 0; }
  /* Place odd-sized structs right at end of writable page and pass raw pointers to lowend:
   * any 1-byte over-read (byval) or over-write (sret) by lowend SIGSEGVs immediately. */
  struct EdgeS3 *p3 = (struct EdgeS3 *)(buf + pg - sizeof(struct EdgeS3));
  p3->a = 11; p3->b = 22; p3->c = 33;
  lw_guard_s3(p3, p3);
  if (p3->a != 33 || p3->b != 22 || p3->c != 11) { munmap(buf, (size_t)pg * 2); return 0; }
  struct EdgeS5 *p5 = (struct EdgeS5 *)(buf + pg - sizeof(struct EdgeS5));
  p5->a = 0x7a; p5->b = 0x11223344u;
  lw_guard_s5(p5, p5);
  if (p5->a != 0x7a || p5->b != 0x11223344u) { munmap(buf, (size_t)pg * 2); return 0; }
  struct EdgeS12 *p12 = (struct EdgeS12 *)(buf + pg - sizeof(struct EdgeS12));
  p12->a = 1.0f; p12->b = 2.0f; p12->c = 3.0f;
  lw_guard_s12(p12, p12);
  if (f32_bits(p12->a) != f32_bits(3.0f) || f32_bits(p12->b) != f32_bits(3.0f) || f32_bits(p12->c) != f32_bits(3.0f)) {
    munmap(buf, (size_t)pg * 2); return 0;
  }
  struct EdgeS17 *p17 = (struct EdgeS17 *)(buf + pg - sizeof(struct EdgeS17));
  p17->a = 0x1122334455667788ULL; p17->b = 0x99aabbccddeeff00ULL; p17->c = 0x42;
  lw_guard_s17(p17, p17);
  if (p17->a != 0x99aabbccddeeff00ULL || p17->b != 0x1122334455667788ULL || p17->c != 0x43) {
    munmap(buf, (size_t)pg * 2); return 0;
  }
  /* Canary check immediately after size for odd-sized sret writes */
  uint8_t can3[16]; memset(can3, 0xa5, sizeof(can3));
  struct EdgeS3 c3i = {1, 2, 3};
  lw_guard_s3((struct EdgeS3 *)can3, &c3i);
  for (size_t i = sizeof(struct EdgeS3); i < sizeof(can3); i++) if (can3[i] != 0xa5) { munmap(buf, (size_t)pg * 2); return 0; }
  uint8_t can12[24]; memset(can12, 0xa5, sizeof(can12));
  struct EdgeS12 c12i = {1.0f, 2.0f, 3.0f};
  lw_guard_s12((struct EdgeS12 *)can12, &c12i);
  for (size_t i = sizeof(struct EdgeS12); i < sizeof(can12); i++) if (can12[i] != 0xa5) { munmap(buf, (size_t)pg * 2); return 0; }
  munmap(buf, (size_t)pg * 2);
  return 1;
}
""")

    # Helper to emit G-IR load/store/check for one shape
    def emit_shape_lw_func(sh: Shape) -> None:
        pre_v = 0x10000 + sh.idx * 7
        post_i_v = -0x20000 - sh.idx * 11
        post_f_v = (sh.idx % 31 + 1) * 0.5
        gir.append(f"func @lw_s_{sh.idx}(%out: ptr sret @{sh.name}, %pre: i64, %in: ptr byval @{sh.name}, %pi: i64, %pf: f64, $s) -> (st) export {{")
        gir.append(f"  %wpre: i64 = const {pre_v}")
        gir.append("  %ok1: i1 = icmp.eq %pre, %wpre")
        gir.append(f"  %wpi: i64 = const {post_i_v}")
        gir.append("  %ok2: i1 = icmp.eq %pi, %wpi")
        gir.append(f"  %wpf: f64 = const {gir_hex(post_f_v)}")
        gir.append("  %ok3: i1 = fcmp.oeq %pf, %wpf")
        gir.append("  %ok12: i1 = and %ok1, %ok2")
        gir.append("  %okall: i1 = and %ok12, %ok3")
        gir.append("  $s0 = if %okall {")
        gir.append("    yield $s")
        gir.append("  } else {")
        gir.append("    %z: i64 = const 0")
        gir.append("    %zr: i64, $zt = div.s %z, %z, $s")
        gir.append("    yield $zt")
        gir.append("  }")
        st = "$s0"
        snum = 1
        base_loaded = False
        eidx = 0
        for f in sh.active_fields:
            esz = PRIMS[f.elem_ty][2]
            for ci in range(f.count):
                off = f.off + ci * esz
                iv = field_in_val(sh.idx, eidx, f.elem_ty)
                ov = field_out_val(sh.idx, eidx, f.elem_ty)
                if off == 0:
                    ip = "%in"
                    op = "%out"
                else:
                    gir.append(f"  %off_{eidx}: i64 = const {off}")
                    ip = f"%ip_{eidx}"
                    op = f"%op_{eidx}"
                    gir.append(f"  {ip}: ptr = ptradd %in, %off_{eidx}")
                    gir.append(f"  {op}: ptr = ptradd %out, %off_{eidx}")
                if f.elem_ty == "i1":
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: i8, {nst} = load {ip}, {st} align=1"); st = nst
                    gir.append(f"  %vb_{eidx}: i1 = trunc %v_{eidx}")
                    gir.append(f"  %one_{eidx}: i1 = const 1")
                    gir.append(f"  %o_{eidx}: i1 = xor %vb_{eidx}, %one_{eidx}")
                    gir.append(f"  %ob_{eidx}: i8 = zext %o_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %ob_{eidx}, {st} align=1"); st = nst
                elif f.elem_ty == "f32":
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: f32, {nst} = load {ip}, {st} align=1"); st = nst
                    gir.append(f"  %k_{eidx}: f32 = const 0x1.4p+0")
                    gir.append(f"  %o_{eidx}: f32 = fadd %v_{eidx}, %k_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %o_{eidx}, {st} align=1"); st = nst
                elif f.elem_ty == "f64":
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: f64, {nst} = load {ip}, {st} align=1"); st = nst
                    gir.append(f"  %k_{eidx}: f64 = const 0x1.4p+1")
                    gir.append(f"  %o_{eidx}: f64 = fsub %v_{eidx}, %k_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %o_{eidx}, {st} align=1"); st = nst
                elif f.elem_ty == "ptr":
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: ptr, {nst} = load {ip}, {st} align=1"); st = nst
                    delta = ov - iv
                    gir.append(f"  %d_{eidx}: i64 = const {delta}")
                    gir.append(f"  %o_{eidx}: ptr = ptradd %v_{eidx}, %d_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %o_{eidx}, {st} align=1"); st = nst
                elif f.elem_ty == "i128":
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: i128, {nst} = load {ip}, {st} align=1"); st = nst
                    xor_k = iv ^ ov
                    gir.append(f"  %k_{eidx}: i128 = const 0x{xor_k:x}")
                    gir.append(f"  %o_{eidx}: i128 = xor %v_{eidx}, %k_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %o_{eidx}, {st} align=1"); st = nst
                else:
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  %v_{eidx}: {f.gir_ty}, {nst} = load {ip}, {st} align=1"); st = nst
                    xor_k = iv ^ ov
                    gir.append(f"  %k_{eidx}: {f.gir_ty} = const 0x{xor_k:x}")
                    gir.append(f"  %o_{eidx}: {f.gir_ty} = xor %v_{eidx}, %k_{eidx}")
                    nst = f"$s{snum}"; snum += 1
                    gir.append(f"  {nst} = store {op}, %o_{eidx}, {st} align=1"); st = nst
                eidx += 1
        gir.append(f"  return {st}")
        gir.append("}")

    for sh in shapes:
        emit_shape_lw_func(sh)

    # Lowend -> C test groups (20 shapes per function keeps regalloc super fast!)
    for gidx in range(20):
        gir.append(f"func @grp_{gidx}(%base: ptr, $s) -> (st) {{")
        st = "$s"
        snum = 1
        for sh in shapes[gidx * 20 : (gidx + 1) * 20]:
            k = sh.idx
            pre_v = 0x10000 + k * 7
            post_i_v = -0x20000 - k * 11
            post_f_v = (k % 31 + 1) * 0.5
            nst = f"$s{snum}"; snum += 1
            gir.append(f"  %in_{k}: ptr, {nst} = slot {st} size={sh.size} align={sh.align}"); st = nst
            nst = f"$s{snum}"; snum += 1
            gir.append(f"  %out_{k}: ptr, {nst} = slot {st} size={sh.size} align={sh.align}"); st = nst
            eidx = 0
            for f in sh.active_fields:
                esz = PRIMS[f.elem_ty][2]
                for ci in range(f.count):
                    off = f.off + ci * esz
                    iv = field_in_val(k, eidx, f.elem_ty)
                    if off == 0:
                        ip = f"%in_{k}"
                    else:
                        gir.append(f"  %ioff_{k}_{eidx}: i64 = const {off}")
                        ip = f"%ip_{k}_{eidx}"
                        gir.append(f"  {ip}: ptr = ptradd %in_{k}, %ioff_{k}_{eidx}")
                    if f.elem_ty == "i1":
                        gir.append(f"  %iv_{k}_{eidx}: i8 = const {iv}")
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  {nst} = store {ip}, %iv_{k}_{eidx}, {st} align=1"); st = nst
                    elif f.elem_ty in ("f32", "f64"):
                        gir.append(f"  %iv_{k}_{eidx}: {f.gir_ty} = const {float_gir_hex(iv, f.elem_ty)}")
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  {nst} = store {ip}, %iv_{k}_{eidx}, {st} align=1"); st = nst
                    elif f.elem_ty == "ptr":
                        gir.append(f"  %io_{k}_{eidx}: i64 = const {iv}")
                        gir.append(f"  %iv_{k}_{eidx}: ptr = ptradd %base, %io_{k}_{eidx}")
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  {nst} = store {ip}, %iv_{k}_{eidx}, {st} align=1"); st = nst
                    else:
                        gir.append(f"  %iv_{k}_{eidx}: {f.gir_ty} = const 0x{iv:x}")
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  {nst} = store {ip}, %iv_{k}_{eidx}, {st} align=1"); st = nst
                    eidx += 1
            gir.append(f"  %pre_{k}: i64 = const {pre_v}")
            gir.append(f"  %pi_{k}: i64 = const {post_i_v}")
            gir.append(f"  %pf_{k}: f64 = const {gir_hex(post_f_v)}")
            nst = f"$s{snum}"; snum += 1
            gir.append(f"  {nst} = call @c_s_{k}(%out_{k}, %pre_{k}, %in_{k}, %pi_{k}, %pf_{k}, {st})"); st = nst
            eidx = 0
            shape_ok = None
            for f in sh.active_fields:
                esz = PRIMS[f.elem_ty][2]
                for ci in range(f.count):
                    off = f.off + ci * esz
                    ov = field_out_val(k, eidx, f.elem_ty)
                    if off == 0:
                        op = f"%out_{k}"
                    else:
                        gir.append(f"  %ooff_{k}_{eidx}: i64 = const {off}")
                        op = f"%op_{k}_{eidx}"
                        gir.append(f"  {op}: ptr = ptradd %out_{k}, %ooff_{k}_{eidx}")
                    if f.elem_ty == "i1":
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  %gv_{k}_{eidx}: i8, {nst} = load {op}, {st} align=1"); st = nst
                        gir.append(f"  %wv_{k}_{eidx}: i8 = const {ov}")
                        gir.append(f"  %ok_{k}_{eidx}: i1 = icmp.eq %gv_{k}_{eidx}, %wv_{k}_{eidx}")
                    elif f.elem_ty == "f32":
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  %gv_{k}_{eidx}: f32, {nst} = load {op}, {st} align=1"); st = nst
                        gir.append(f"  %gb_{k}_{eidx}: i32 = bitcast %gv_{k}_{eidx}")
                        gir.append(f"  %wv_{k}_{eidx}: i32 = const 0x{ov:x}")
                        gir.append(f"  %ok_{k}_{eidx}: i1 = icmp.eq %gb_{k}_{eidx}, %wv_{k}_{eidx}")
                    elif f.elem_ty == "f64":
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  %gv_{k}_{eidx}: f64, {nst} = load {op}, {st} align=1"); st = nst
                        gir.append(f"  %gb_{k}_{eidx}: i64 = bitcast %gv_{k}_{eidx}")
                        gir.append(f"  %wv_{k}_{eidx}: i64 = const 0x{ov:x}")
                        gir.append(f"  %ok_{k}_{eidx}: i1 = icmp.eq %gb_{k}_{eidx}, %wv_{k}_{eidx}")
                    elif f.elem_ty == "ptr":
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  %gv_{k}_{eidx}: ptr, {nst} = load {op}, {st} align=1"); st = nst
                        gir.append(f"  %wo_{k}_{eidx}: i64 = const {ov}")
                        gir.append(f"  %wv_{k}_{eidx}: ptr = ptradd %base, %wo_{k}_{eidx}")
                        gir.append(f"  %ok_{k}_{eidx}: i1 = icmp.eq %gv_{k}_{eidx}, %wv_{k}_{eidx}")
                    else:
                        nst = f"$s{snum}"; snum += 1
                        gir.append(f"  %gv_{k}_{eidx}: {f.gir_ty}, {nst} = load {op}, {st} align=1"); st = nst
                        gir.append(f"  %wv_{k}_{eidx}: {f.gir_ty} = const 0x{ov:x}")
                        gir.append(f"  %ok_{k}_{eidx}: i1 = icmp.eq %gv_{k}_{eidx}, %wv_{k}_{eidx}")
                    if shape_ok is None:
                        shape_ok = f"%ok_{k}_{eidx}"
                    else:
                        nxt_ok = f"%oka_{k}_{eidx}"
                        gir.append(f"  {nxt_ok}: i1 = and {shape_ok}, %ok_{k}_{eidx}")
                        shape_ok = nxt_ok
                    eidx += 1
            nst = f"$s{snum}"; snum += 1
            gir.append(f"  {nst} = if {shape_ok} {{")
            gir.append(f"    yield {st}")
            gir.append("  } else {")
            gir.append(f"    %fc_{k}: i64 = const {50000 + k}")
            gir.append(f"    $ft_{k} = call @c_fail(%fc_{k}, {st})")
            gir.append(f"    yield $ft_{k}")
            gir.append("  }"); st = nst
        gir.append(f"  return {st}")
        gir.append("}")

    # Exported ABI edge functions + cabi callbacks + pure-lowend self test
    gir.append("""
func @lw_big80(%out: ptr sret @Big80, %pre: i64, %in: ptr byval @Big80, %post: i64, $s) -> (st) export {
  %c55: i64 = const 55
  %c77: i64 = const 77
  %ok1: i1 = icmp.eq %pre, %c55
  %ok2: i1 = icmp.eq %post, %c77
  %ok: i1 = and %ok1, %ok2
  $s0 = if %ok {
    yield $s
  } else {
    %z: i64 = const 0
    %d: i64, $zt = div.s %z, %z, $s
    yield $zt
  }
  %c0: i64 = const 0
  %c10: i64 = const 10
  %c8: i64 = const 8
  %c9: i64 = const 9
  %c1: i64 = const 1
  $sf = loop (%i: i64 = %c0, $ls = $s0) {
    %done: i1 = icmp.eq %i, %c10
    $l1 = if %done {
      exit 1, $ls
    } else {
      yield $ls
    }
    %ri: i64 = sub %c9, %i
    %sr: i64 = mul %ri, %c8
    %sp: ptr = ptradd %in, %sr
    %v: i64, $t1 = load %sp, $l1 align=8
    %nv: i64 = add %v, %i
    %dr: i64 = mul %i, %c8
    %dp: ptr = ptradd %out, %dr
    $t2 = store %dp, %nv, $t1 align=8
    %ni: i64 = add %i, %c1
    next %ni, $t2
  }
  return $sf
}

func @lw_sret24(%out: ptr sret @EdgeS24, %a: i64, %b: i64, %c: i64, $s) -> (st) export {
  %c8: i64 = const 8
  %c16: i64 = const 16
  $s1 = store %out, %a, $s align=8
  %p8: ptr = ptradd %out, %c8
  $s2 = store %p8, %b, $s1 align=8
  %p16: ptr = ptradd %out, %c16
  $s3 = store %p16, %c, $s2 align=8
  return $s3
}

func @lw_s3_echo(%out: ptr sret @EdgeS3, %in: ptr byval @EdgeS3, $s) -> (st) export {
  %c1: i64 = const 1
  %c2: i64 = const 2
  %a: i8, $s1 = load %in, $s align=1
  %p1: ptr = ptradd %in, %c1
  %b: i8, $s2 = load %p1, $s1 align=1
  %p2: ptr = ptradd %in, %c2
  %c: i8, $s3 = load %p2, $s2 align=1
  $s4 = store %out, %c, $s3 align=1
  %q1: ptr = ptradd %out, %c1
  $s5 = store %q1, %b, $s4 align=1
  %q2: ptr = ptradd %out, %c2
  $s6 = store %q2, %a, $s5 align=1
  return $s6
}

func @lw_s5_echo(%out: ptr sret @EdgeS5, %in: ptr byval @EdgeS5, $s) -> (st) export {
  %c1: i64 = const 1
  %a: i8, $s1 = load %in, $s align=1
  %p1: ptr = ptradd %in, %c1
  %b: i32, $s2 = load %p1, $s1 align=1
  $s3 = store %out, %a, $s2 align=1
  %q1: ptr = ptradd %out, %c1
  $s4 = store %q1, %b, $s3 align=1
  return $s4
}

func @lw_s12_echo(%out: ptr sret @EdgeS12, %in: ptr byval @EdgeS12, $s) -> (st) export {
  %c4: i64 = const 4
  %c8: i64 = const 8
  %a: f32, $s1 = load %in, $s align=4
  %p1: ptr = ptradd %in, %c4
  %b: f32, $s2 = load %p1, $s1 align=4
  %p2: ptr = ptradd %in, %c8
  %c: f32, $s3 = load %p2, $s2 align=4
  $s4 = store %out, %c, $s3 align=4
  %q1: ptr = ptradd %out, %c4
  $s5 = store %q1, %b, $s4 align=4
  %q2: ptr = ptradd %out, %c8
  $s6 = store %q2, %a, $s5 align=4
  return $s6
}

func @lw_s17_echo(%out: ptr sret @EdgeS17, %in: ptr byval @EdgeS17, $s) -> (st) export {
  %c8: i64 = const 8
  %c16: i64 = const 16
  %a: i64, $s1 = load %in, $s align=1
  %p1: ptr = ptradd %in, %c8
  %b: i64, $s2 = load %p1, $s1 align=1
  %p2: ptr = ptradd %in, %c16
  %c: i8, $s3 = load %p2, $s2 align=1
  $s4 = store %out, %b, $s3 align=1
  %q1: ptr = ptradd %out, %c8
  $s5 = store %q1, %a, $s4 align=1
  %q2: ptr = ptradd %out, %c16
  %k: i8 = const 1
  %c2: i8 = add %c, %k
  $s6 = store %q2, %c2, $s5 align=1
  return $s6
}

func @lw_guard_s3(%out: ptr, %in: ptr, $s) -> (st) export {
  $s1 = call @c_alias_s3(%out, %in, $s)
  return $s1
}

func @lw_guard_s5(%out: ptr, %in: ptr, $s) -> (st) export {
  $s1 = call @lw_s5_echo(%out, %in, $s)
  return $s1
}

func @lw_guard_s12(%out: ptr, %in: ptr, $s) -> (st) export {
  $s1 = call @c_alias_s12(%out, %in, $s)
  return $s1
}

func @lw_guard_s17(%out: ptr, %in: ptr, $s) -> (st) export {
  $s1 = call @lw_s17_echo(%out, %in, $s)
  return $s1
}

func @lw_rev_i16(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %in: ptr byval @I16, %t: i64, $s) -> (i64, st) export {
  %c8: i64 = const 8
  %x0: i64, $s1 = load %in, $s align=8
  %p8: ptr = ptradd %in, %c8
  %x1: i64, $s2 = load %p8, $s1 align=8
  %r1: i64 = add %a, %b
  %r2: i64 = add %r1, %c
  %r3: i64 = add %r2, %d
  %r4: i64 = add %r3, %e
  %r5: i64 = add %r4, %x0
  %r6: i64 = add %r5, %x1
  %r7: i64 = add %r6, %t
  return %r7, $s2
}

func @lw_stk_a16(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64, %g: i64, %in: ptr byval @A16S, %h: i64, $s) -> (i64, st) export {
  %x0: i64, $s1 = load %in, $s align=16
  %r1: i64 = add %a, %b
  %r2: i64 = add %r1, %c
  %r3: i64 = add %r2, %d
  %r4: i64 = add %r3, %e
  %r5: i64 = add %r4, %f
  %r6: i64 = add %r5, %g
  %r7: i64 = add %r6, %h
  %r8: i64 = add %r7, %x0
  return %r8, $s1
}

func @lw_stk_i128(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64, %g: i64, %w: i128, %h: i64, $s) -> (i64, st) export {
  %lo: i64 = trunc %w
  %sh: i128 = const 64
  %whi: i128 = shr.u %w, %sh
  %hi: i64 = trunc %whi
  %r1: i64 = add %a, %b
  %r2: i64 = add %r1, %c
  %r3: i64 = add %r2, %d
  %r4: i64 = add %r3, %e
  %r5: i64 = add %r4, %f
  %r6: i64 = add %r5, %g
  %r7: i64 = add %r6, %h
  %r8: i64 = add %r7, %lo
  %r9: i64 = add %r8, %hi
  return %r9, $s
}

func @lw_stk_narrow(%a: i64, %b: i64, %c: i64, %d: i64, %e: i64, %f: i64, %s8: i8, %u8: i8, %s16: i16, %u16: i16, %bl: i1, $s) -> (i64, st) export {
  %w1: i64 = sext %s8
  %w2: i64 = zext %u8
  %w3: i64 = sext %s16
  %w4: i64 = zext %u16
  %w5: i64 = zext %bl
  %r1: i64 = add %a, %b
  %r2: i64 = add %r1, %c
  %r3: i64 = add %r2, %d
  %r4: i64 = add %r3, %e
  %r5: i64 = add %r4, %f
  %r6: i64 = add %r5, %w1
  %r7: i64 = add %r6, %w2
  %r8: i64 = add %r7, %w3
  %r9: i64 = add %r8, %w4
  %r10: i64 = add %r9, %w5
  return %r10, $s
}

func @cb_cmp(%pa: ptr, %pb: ptr, $s) -> (i32, st) cabi {
  %a: i32, $s1 = load %pa, $s align=4
  %b: i32, $s2 = load %pb, $s1 align=4
  %lt: i1 = icmp.slt %a, %b
  %gt: i1 = icmp.sgt %a, %b
  %m1: i32 = const -1
  %z: i32 = const 0
  %p1: i32 = const 1
  %t: i32 = select %gt, %p1, %z
  %r: i32 = select %lt, %m1, %t
  return %r, $s2
}

func @cb_reg(%out: ptr sret @CBReg, %in: ptr byval @CBReg, %k: i64, $s) -> (st) cabi {
  %c4: i64 = const 4
  %a: i32, $s1 = load %in, $s align=4
  %p4: ptr = ptradd %in, %c4
  %b: f32, $s2 = load %p4, $s1 align=4
  %k32: i32 = trunc %k
  %na: i32 = add %a, %k32
  %nb: f32 = fadd %b, %b
  $s3 = store %out, %na, $s2 align=4
  %q4: ptr = ptradd %out, %c4
  $s4 = store %q4, %nb, $s3 align=4
  return $s4
}

func @cb_mem(%out: ptr sret @CBMem, %in: ptr byval @CBMem, %d: f64, $s) -> (st) cabi {
  %c8: i64 = const 8
  %c16: i64 = const 16
  %c20: i64 = const 20
  %c7: i64 = const 7
  %a: i64, $s1 = load %in, $s align=8
  %p8: ptr = ptradd %in, %c8
  %b: f64, $s2 = load %p8, $s1 align=8
  %p16: ptr = ptradd %in, %c16
  %c: i32, $s3 = load %p16, $s2 align=4
  %p20: ptr = ptradd %in, %c20
  %e: i32, $s4 = load %p20, $s3 align=4
  %na: i64 = add %a, %c7
  %nb: f64 = fadd %b, %d
  $s5 = store %out, %na, $s4 align=8
  %q8: ptr = ptradd %out, %c8
  $s6 = store %q8, %nb, $s5 align=8
  %q16: ptr = ptradd %out, %c16
  $s7 = store %q16, %e, $s6 align=4
  %q20: ptr = ptradd %out, %c20
  $s8 = store %q20, %c, $s7 align=4
  return $s8
}

func @sysv_drive($s) -> (i64, st) {
  %base: ptr, $s0 = call @c_base($s)
""")
    st = "$s0"
    snum = 1
    for gidx in range(20):
        nst = f"$s{snum}"; snum += 1
        gir.append(f"  {nst} = call @grp_{gidx}(%base, {st})"); st = nst
    # Also run C -> lowend, ABI edge cases, callbacks, calli.c, aliasing, guard pages, asm sret check
    gir.append(f"""
  %ok_lw: i64, $sa = call @c_check_all_lw({st})
  %c1: i64 = const 1
  %ok_lw_b: i1 = icmp.eq %ok_lw, %c1
  $sb = if %ok_lw_b {{
    yield $sa
  }} else {{
    %k: i64 = const 60001
    $kt = call @c_fail(%k, $sa)
    yield $kt
  }}

  %c2: i64 = const 2
  %c3: i64 = const 3
  %c4: i64 = const 4
  %c5: i64 = const 5
  %c6: i64 = const 6
  %c7: i64 = const 7
  %c8: i64 = const 8
  %c16: i64 = const 16
  %c24: i64 = const 24
  %c77: i64 = const 0x77

  %i16: ptr, $r0 = slot $sb size=16 align=8
  %xa: i64 = const 0xaa11
  %xb: i64 = const 0xbb22
  $r1 = store %i16, %xa, $r0 align=8
  %i16_8: ptr = ptradd %i16, %c8
  $r2 = store %i16_8, %xb, $r1 align=8
  %r_i16: i64, $r3 = call @c_rev_i16(%c1, %c2, %c3, %c4, %c5, %i16, %c77, $r2)

  %d16: ptr, $r4 = slot $r3 size=16 align=8
  %df1: f64 = const 0x1.7p+3
  %df2: f64 = const 0x1.68p+4
  $r5 = store %d16, %df1, $r4 align=8
  %d16_8: ptr = ptradd %d16, %c8
  $r6 = store %d16_8, %df2, $r5 align=8
  %f1: f64 = const 0x1p+0
  %f2: f64 = const 0x1p+1
  %f3: f64 = const 0x1.8p+1
  %f4: f64 = const 0x1p+2
  %f5: f64 = const 0x1.4p+2
  %f6: f64 = const 0x1.8p+2
  %f7: f64 = const 0x1.cp+2
  %f8: f64 = const 0x1p+3
  %f9: f64 = const 0x1.2p+3
  %f10: f32 = const 0x1.5p+3
  %f99: f64 = const 0x1.8cp+6
  %r_d16: i64, $r7 = call @c_rev_d16(%f1, %f2, %f3, %f4, %f5, %f6, %f7, %d16, %f99, $r6)

  %id16: ptr, $r8 = slot $r7 size=16 align=8
  %id_a: i64 = const 0x4444
  %id_b: f64 = const 0x1.1p+3
  %f33: f64 = const 0x1.08p+5
  $r9 = store %id16, %id_a, $r8 align=8
  %id16_8: ptr = ptradd %id16, %c8
  $r10 = store %id16_8, %id_b, $r9 align=8
  %r_id16: i64, $r11 = call @c_rev_id16(%c1, %c2, %c3, %c4, %c5, %c6, %id16, %f33, $r10)

  %a16s: ptr, $r12 = slot $r11 size=16 align=16
  %a16v: i64 = const 0x123456789abcdef0
  $r13 = store %a16s, %a16v, $r12 align=16
  %c99: i64 = const 99
  %r_a16: i64, $r14 = call @c_stk_a16(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %a16s, %c99, $r13)

  %a32s: ptr, $r15 = slot $r14 size=32 align=16
  %a32v0: i64 = const 0x1111222233334444
  %a32v1: i64 = const 0x9999aaaabbbbcccc
  $r16 = store %a32s, %a32v0, $r15 align=16
  %a32_24: ptr = ptradd %a32s, %c24
  $r17 = store %a32_24, %a32v1, $r16 align=8
  %c123: i64 = const 123
  %r_a32: i64, $r18 = call @c_stk_a32(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %a32s, %c123, $r17)

  %w128: i128 = const 0x55556666777788881111222233334444
  %c88: i64 = const 88
  %r_w128: i64, $r19 = call @c_stk_i128(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %w128, %c88, $r18)
  %r_f9: i64, $r20 = call @c_stk_f9(%f1, %f2, %f3, %f4, %f5, %f6, %f7, %f8, %f9, %f10, $r19)

  %ns8: i8 = const 0x9c
  %nu8: i8 = const 200
  %ns16: i16 = const 0x8ad0
  %nu16: i16 = const 60000
  %nbl: i1 = const 1
  %r_nar: i64, $r21 = call @c_stk_narrow(%c1, %c2, %c3, %c4, %c5, %c6, %ns8, %nu8, %ns16, %nu16, %nbl, $r20)

  %fp_sc: ptr = symaddr @c_schar_fp
  %r_sc: i64, $r22 = calli.c %fp_sc(%ns8 sext, %nu8 zext, %ns16 sext, %nu16 zext, %nbl zext, %c5, %ns8 sext, %ns16 sext, $r21)
  %want_sc: i64 = const -410694
  %ok_sc: i1 = icmp.eq %r_sc, %want_sc

  %big: ptr, $b0 = slot $r22 size=80 align=8
  %bv0: i64 = const 0x10000
  %bv9: i64 = const 0x10999
  $b1 = store %big, %bv0, $b0 align=8
  %c72: i64 = const 72
  %big72: ptr = ptradd %big, %c72
  $b2 = store %big72, %bv9, $b1 align=8
  %c55: i64 = const 55
  %c77d: i64 = const 77
  $b3 = call @c_big80(%big, %c55, %big, %c77d, $b2)
  %br0: i64, $b4 = load %big, $b3 align=8
  %br9: i64, $b5 = load %big72, $b4 align=8
  %w_br9: i64 = const 0x10009
  %ok_big1: i1 = icmp.eq %br0, %bv9
  %ok_big2: i1 = icmp.eq %br9, %w_br9

  %al3: ptr, $a0 = slot $b5 size=3 align=1
  %ab1: i8 = const 11
  %ab2: i8 = const 22
  %ab3: i8 = const 33
  $a1 = store %al3, %ab1, $a0 align=1
  %al3_1: ptr = ptradd %al3, %c1
  $a2 = store %al3_1, %ab2, $a1 align=1
  %al3_2: ptr = ptradd %al3, %c2
  $a3 = store %al3_2, %ab3, $a2 align=1
  $a4 = call @c_alias_s3(%al3, %al3, $a3)
  %ar0: i8, $a5 = load %al3, $a4 align=1
  %ar2: i8, $a6 = load %al3_2, $a5 align=1
  %ok_al3_1: i1 = icmp.eq %ar0, %ab3
  %ok_al3_2: i1 = icmp.eq %ar2, %ab1

  %al12: ptr, $a7 = slot $a6 size=12 align=4
  %af0: f32 = const 0x1p+0
  %af1: f32 = const 0x1p+1
  %af2: f32 = const 0x1.8p+1
  $a8 = store %al12, %af0, $a7 align=4
  %al12_4: ptr = ptradd %al12, %c4
  $a9 = store %al12_4, %af1, $a8 align=4
  %al12_8: ptr = ptradd %al12, %c8
  $a10 = store %al12_8, %af2, $a9 align=4
  %fp_a12: ptr = symaddr @c_alias_s12
  $a11 = calli.c %fp_a12(%al12 sret @EdgeS12, %al12 byval @EdgeS12, $a10)
  %arf0: f32, $a12 = load %al12, $a11 align=4
  %ok_al12: i1 = fcmp.oeq %arf0, %af2

  %al24: ptr, $a13 = slot $a12 size=24 align=8
  %ax0: i64 = const 10
  %ax1: i64 = const 0xaa
  %ax2: i64 = const 30
  $a14 = store %al24, %ax0, $a13 align=8
  %al24_8: ptr = ptradd %al24, %c8
  $a15 = store %al24_8, %ax1, $a14 align=8
  %al24_16: ptr = ptradd %al24, %c16
  $a16 = store %al24_16, %ax2, $a15 align=8
  $a17 = call @c_alias_s24(%al24, %al24, $a16)
  %arx0: i64, $a18 = load %al24, $a17 align=8
  %arx2: i64, $a19 = load %al24_16, $a18 align=8
  %w_arx2: i64 = const 19
  %ok_al24_1: i1 = icmp.eq %arx0, %ax2
  %ok_al24_2: i1 = icmp.eq %arx2, %w_arx2

  %p_cmp: ptr = symaddr @cb_cmp
  %r_qs: i64, $q0 = call @c_run_qsort(%p_cmp, $a19)
  %p_cbr: ptr = symaddr @cb_reg
  %p_cbm: ptr = symaddr @cb_mem
  %r_ho: i64, $q1 = call @c_run_ho(%p_cbr, %p_cbm, $q0)
  %r_gp: i64, $q2 = call @c_run_guard_pages($q1)
  %r_as: i64, $q3 = call @a_check_sret24($q2)

  %sum0: i64 = add %r_i16, %r_d16
  %sum1: i64 = add %sum0, %r_id16
  %sum2: i64 = add %sum1, %r_a16
  %sum3: i64 = add %sum2, %r_a32
  %sum4: i64 = add %sum3, %r_w128
  %sum5: i64 = add %sum4, %r_f9
  %sum6: i64 = add %sum5, %r_nar
  %sum7: i64 = add %sum6, %r_qs
  %sum8: i64 = add %sum7, %r_ho
  %sum9: i64 = add %sum8, %r_gp
  %sum10: i64 = add %sum9, %r_as
  %c12: i64 = const 12
  %ok_sums: i1 = icmp.eq %sum10, %c12
  %ok_m1: i1 = and %ok_sums, %ok_sc
  %ok_m2: i1 = and %ok_big1, %ok_big2
  %ok_m3: i1 = and %ok_al3_1, %ok_al3_2
  %ok_m4: i1 = and %ok_al12, %ok_al24_1
  %ok_m5: i1 = and %ok_m4, %ok_al24_2
  %ok_m6: i1 = and %ok_m1, %ok_m2
  %ok_m7: i1 = and %ok_m3, %ok_m5
  %ok_fin: i1 = and %ok_m6, %ok_m7
  $q4 = if %ok_fin {{
    yield $q3
  }} else {{
    %kf: i64 = const 60002
    $kft = call @c_fail(%kf, $q3)
    yield $kft
  }}
  %c400: i64 = const 400
  return %c400, $q4
}}

func @sysv_self($s) -> (i64, st) {{
  %c1: i64 = const 1
  %c2: i64 = const 2
  %c4: i64 = const 4
  %c8: i64 = const 8
  %s3: ptr, $s1 = slot $s size=3 align=1
  %b1: i8 = const 11
  %b2: i8 = const 22
  %b3: i8 = const 33
  $s2 = store %s3, %b1, $s1 align=1
  %s3_1: ptr = ptradd %s3, %c1
  $s3t = store %s3_1, %b2, $s2 align=1
  %s3_2: ptr = ptradd %s3, %c2
  $s4 = store %s3_2, %b3, $s3t align=1
  $s5 = call @lw_s3_echo(%s3, %s3, $s4)
  %r0: i8, $s6 = load %s3, $s5 align=1
  %r2: i8, $s7 = load %s3_2, $s6 align=1

  %cb: ptr, $s8 = slot $s7 size=8 align=4
  %ca: i32 = const 10
  %cf: f32 = const 0x1.8p+0
  $s9 = store %cb, %ca, $s8 align=4
  %cb4: ptr = ptradd %cb, %c4
  $s10 = store %cb4, %cf, $s9 align=4
  %p_cbr: ptr = symaddr @cb_reg
  %c7: i64 = const 7
  $s11 = calli.c %p_cbr(%cb sret @CBReg, %cb byval @CBReg, %c7, $s10)
  %ra: i32, $s12 = load %cb, $s11 align=4

  %c3: i64 = const 3
  %c5: i64 = const 5
  %c6: i64 = const 6
  %a16: ptr, $s13 = slot $s12 size=16 align=16
  %av: i64 = const 100
  $s14 = store %a16, %av, $s13 align=16
  %rv: i64, $s15 = call @lw_stk_a16(%c1, %c2, %c3, %c4, %c5, %c6, %c7, %a16, %c8, $s14)

  %t0: i64 = zext %r0
  %t1: i64 = zext %r2
  %t2: i64 = zext %ra
  %u0: i64 = add %t0, %t1
  %u1: i64 = add %u0, %t2
  %u2: i64 = add %u1, %rv
  return %u2, $s15
}}
""")

    asm = """\t.text
\t.globl a_check_sret24
\t.type a_check_sret24,@function
a_check_sret24:
\tpushq %rbx
\tpushq %rbp
\tpushq %r12
\tpushq %r13
\tpushq %r14
\tpushq %r15
\tsubq $40, %rsp
\tmovabsq $0x0c0c0c0c0c0c0c01, %rbx
\tmovabsq $0x0c0c0c0c0c0c0c02, %rbp
\tmovabsq $0x0c0c0c0c0c0c0c03, %r12
\tmovabsq $0x0c0c0c0c0c0c0c04, %r13
\tmovabsq $0x0c0c0c0c0c0c0c05, %r14
\tmovabsq $0x0c0c0c0c0c0c0c06, %r15
\tmovq %rsp, %rdi
\tmovq $111, %rsi
\tmovq $222, %rdx
\tmovq $333, %rcx
\tcall lw_sret24@PLT
\tcmpq %rsp, %rax
\tjne 1f
\tcmpq $111, (%rsp)
\tjne 1f
\tcmpq $222, 8(%rsp)
\tjne 1f
\tcmpq $333, 16(%rsp)
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c01, %rcx
\tcmpq %rcx, %rbx
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c02, %rcx
\tcmpq %rcx, %rbp
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c03, %rcx
\tcmpq %rcx, %r12
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c04, %rcx
\tcmpq %rcx, %r13
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c05, %rcx
\tcmpq %rcx, %r14
\tjne 1f
\tmovabsq $0x0c0c0c0c0c0c0c06, %rcx
\tcmpq %rcx, %r15
\tjne 1f
\tmovl $1, %eax
\tjmp 2f
1:\txorl %eax, %eax
2:\taddq $40, %rsp
\tpopq %r15
\tpopq %r14
\tpopq %r13
\tpopq %r12
\tpopq %rbp
\tpopq %rbx
\tret
\t.size a_check_sret24, .-a_check_sret24
\t.section .note.GNU-stack,"",@progbits
"""

    with open(gir_path, "w", encoding="utf-8") as f:
        f.write("\n".join(gir) + "\n")
    with open(c_path, "w", encoding="utf-8") as f:
        f.write("\n".join(c) + "\n")
    with open(asm_path, "w", encoding="utf-8") as f:
        f.write(asm)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("usage: sysv_gen.py <out.gir> <out.c> <out_asm.s>")
    emit_files(sys.argv[1], sys.argv[2], sys.argv[3])
