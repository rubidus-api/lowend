#!/bin/sh
# opt_tv.sh - independent Z3 translation verification of `lowend opt` on key shapes.
# Standalone (zero dependency on operating docs). Skips cleanly when z3 is absent.
# Usage: sh tests/opt_tv.sh <lowend>
set -eu
tool=${1:?usage: opt_tv.sh <lowend>}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lowend-opt-tv.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM

if ! python3 -c "import z3" >/dev/null 2>&1; then
    echo "opt_tv: skipped (z3 not installed)"
    exit 0
fi

cases=0
verify_case() { # <name> <gir content>
    name=$1
    cat >"$tmp/$name.before.gir"
    "$tool" check "$tmp/$name.before.gir"
    "$tool" opt "$tmp/$name.before.gir" -o "$tmp/$name.after.gir"
    "$tool" check "$tmp/$name.after.gir"
    "$tool" opt "$tmp/$name.after.gir" -o "$tmp/$name.after2.gir"
    cmp -s "$tmp/$name.after.gir" "$tmp/$name.after2.gir" || {
        echo "opt_tv: FAIL $name is not idempotent"
        diff -u "$tmp/$name.after.gir" "$tmp/$name.after2.gir" | head -n 20
        exit 1
    }
    python3 tests/gir_tv.py verify "$tmp/$name.before.gir" "$tmp/$name.after.gir" --timeout-ms 30000 --require-z3 >/dev/null || {
        echo "opt_tv: FAIL Z3 verification failed for $name"
        python3 tests/gir_tv.py verify "$tmp/$name.before.gir" "$tmp/$name.after.gir" --timeout-ms 30000 --require-z3 || true
        exit 1
    }
    cases=$((cases + 1))
}

# every live variable handed to every loop: most of them never change
verify_case merge <<'EOF'
gir 1 ptrbits=64
trap 1 "never" exit=1
func @sum(%p: ptr, %n: i64, %k: i64, $s) -> (i64, i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %r: i64, %q: ptr, %u: i64, $e = loop (%i: i64 = %z, %a: i64 = %z, %b: ptr = %p, %m: i64 = %n, %c: i64 = %k, $l = $s) {
    %i2: i64, %a2: i64, %b2: ptr, %m2: i64, %c2: i64, $l2 = block {
      %go: i1 = icmp.ult %i, %m
      if %go {
        %at: ptr = ptradd %b, %i
        %x8: i8, $1 = load %at, $l align=1
        %x: i64 = zext %x8
        %y: i64 = mul %x, %c
        %t: i64 = add %a, %y
        %j: i64 = add %i, %o
        exit 1, %j, %t, %b, %m, %c, $1
      } else {
        exit 2, %a, %b, %c, $l
      }
      trap $l code=1
    }
    next %i2, %a2, %b2, %m2, %c2, $l2
  }
  %w: i8, $f = load %q, $e align=1
  %v: i64 = zext %w
  %g: i64 = add %v, %u
  return %r, %g, $f
}
EOF

# the answer of a comparison given out as a number and asked about after
verify_case skip <<'EOF'
gir 1 ptrbits=64
func @f(%p: ptr, %a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %m: i64, $1 = block {
    %c: i1 = icmp.ult %a, %b
    if %c {
      %x: i8, $2 = load %p, $s align=1
      %w: i64 = zext %x
      %d: i1 = icmp.eq %w, %a
      %e: i64 = zext %d
      exit 1, %e, $2
    } else {
      yield
    }
    yield %z, $s
  }
  %r: i64, $r = block {
    %k: i1 = icmp.ne %m, %z
    if %k {
      $3 = store %p, %b, $1 align=1
      exit 1, %o, $3
    } else {
      yield
    }
    yield %a, $1
  }
  return %r, $r
}
EOF

# what each way out of a block knows of a place is not read again: once read, once written
verify_case loads <<'EOF'
gir 1 ptrbits=64
func @f(%p: ptr, %q: ptr, %a: i64, %b: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %m: i64, $1 = block {
    %n: i64, $5 = block {
      %c: i1 = icmp.ult %a, %b
      if %c {
        %x: i64, $2 = load %p, $s align=1
        %d: i1 = icmp.eq %x, %a
        if %d {
          exit 3, %b, $2
        } else {
          yield
        }
        $6 = store %q, %b, $2 align=1
        $7 = store %p, %z, $6 align=1
        exit 1, %x, $7
      } else {
        yield
      }
      %y: i64, $3 = load %p, $s align=1
      yield %y, $3
    }
    %g: i64 = add %n, %a
    yield %g, $5
  }
  %u: i64, $4 = load %p, $1 align=1
  %r: i64 = sub %u, %m
  return %r, $4
}
EOF

# a loop that writes one byte over and over
verify_case fill <<'EOF'
gir 1 ptrbits=64
func @f(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  %v: i64 = const -1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    $g = block {
      %c: i1 = icmp.ult %i, %n
      if %c {
        %d: i64 = shl %i, %three
        %q: ptr = ptradd %p, %d
        $m = store %q, %v, $l align=8
        exit 1, $m
      } else {
        yield
      }
      exit 1, %i, $l
    }
    %j: i64 = add %i, %one
    next %j, $g
  }
  return %r, $e
}
EOF

# a chain of questions about one number, and a constant given and at once asked about
verify_case skip <<'EOF'
gir 1 ptrbits=64
trap 1 "never" exit=1
func @chain(%op: i64, %a: i64, %b: i64, $s) -> (i64, i64, st) {
  %0: i64 = const 0
  %1: i64 = const 1
  %2: i64 = const 2
  %x: i64, $1 = block {
    %c0: i1 = icmp.eq %op, %0
    if %c0 {
      %t: i64 = mul %a, %b
      exit 1, %t, $s
    } else {
      yield
    }
    yield %a, $s
  }
  %y: i64, $2 = block {
    %c1: i1 = icmp.eq %op, %1
    if %c1 {
      %u: i64 = add %b, %x
      exit 1, %u, $1
    } else {
      yield
    }
    yield %b, $1
  }
  %z: i64, $3 = block {
    %c2: i1 = icmp.eq %op, %2
    if %c2 {
      %v: i64 = xor %x, %y
      exit 1, %v, $2
    } else {
      yield
    }
    yield %x, $2
  }
  return %z, %y, $3
}
func @found(%p: ptr, %n: i64, $s) -> (i64, st) {
  %0: i64 = const 0
  %1: i64 = const 1
  %5: i64 = const 5
  %at: i64, $1 = block {
    %c: i1 = icmp.slt %n, %5
    if %c {
      exit 1, %0, $s
    } else {
      yield
    }
    %v: i64, $2 = load %p, $s align=8
    %w: i64 = or %v, %1
    yield %w, $2
  }
  %none: i1 = icmp.eq %at, %0
  if %none {
    return %n, $1
  } else {
    yield
  }
  %big: i1 = icmp.ult %n, %5
  $3 = trapif %big, $1 code=1
  %r: i64 = mul %at, %n
  return %r, $3
}
EOF

verify_case lanes <<'EOF'
gir 1 ptrbits=64
func @lanes(%p: ptr, %n: i64, %k: i32, $s) -> (i32, i32, st) {
  %zero: i64 = const 0
  %c16: i64 = const 16
  %z128: i128 = const 0
  %none: v4xi32 = bitcast %z128
  %slot: ptr, $a = slot $s size=16 align=16
  $b = store %slot, %none, $a align=16
  %all: v4xi32, $c = load %slot, $b align=16
  %r: v4xi32, $d = loop (%i: i64 = %zero, %acc: v4xi32 = %all, $e = $c) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc, $e
    } else {
      yield
    }
    %q: ptr = ptradd %p, %i
    %v: v4xi32, $f = load %q, $e align=4 class=1
    %w: v4xi32, $g = load %q, $f align=4 class=1
    %ks: v4xi32 = splat %k
    %ks2: v4xi32 = splat %k
    %m: v4xi32 = vicmp.sgt %v, %ks
    %m2: v4xi32 = vicmp.sgt %w, %ks2
    %x: v4xi32 = and %v, %m
    %y: v4xi32 = and %w, %m2
    %s1: v4xi32 = add %acc, %x
    %s2: v4xi32 = add %s1, %y
    %i2: i64 = add %i, %c16
    next %i2, %s2, $g
  }
  %r0: i32 = extract %r lane=0
  %r3: i32 = extract %r lane=3
  return %r0, %r3, $d
}
EOF

verify_case arith_gvn <<'EOF'
gir 1 ptrbits=64
func @arith_gvn(%n: i64) -> (i64) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %c3: i64 = const 3
  %c7: i64 = const 7
  %c11: i64 = const 11
  %c13: i64 = const 13
  %r: i64 = loop (%i: i64 = %zero, %acc: i64 = %zero) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc
    } else {
      yield
    }
    %inv1: i64 = mul %c7, %c11
    %inv2: i64 = add %inv1, %c13
    %inv3: i64 = mul %c7, %c11
    %inv4: i64 = add %inv3, %c13
    %t1: i64 = mul %i, %c3
    %t2: i64 = mul %i, %c3
    %t3: i64 = add %t1, %inv2
    %t4: i64 = add %t2, %inv4
    %id1: i64 = add %t3, %zero
    %id2: i64 = mul %id1, %one
    %id3: i64 = xor %t4, %t4
    %dead1: i64 = mul %t3, %t4
    %dead2: i64 = add %dead1, %inv1
    %mix1: i64 = add %id2, %t4
    %mix2: i64 = add %mix1, %id3
    %acc2: i64 = add %acc, %mix2
    %i2: i64 = add %i, %one
    next %i2, %acc2
  }
  return %r
}
EOF

verify_case zeroinit_ow <<'EOF'
gir 1 ptrbits=64
func @zeroinit_ow(%src: ptr, $s) -> (i64, st) {
  %sz: i64 = const 256
  %off: i64 = const 248
  %buf: ptr, $s1 = slot $s size=256 align=8
  $s2 = memcpy %buf, %src, %sz, $s1
  %w0: i64, $s3 = load %buf, $s2 align=8
  %pl: ptr = ptradd %buf, %off
  %w1: i64, $s4 = load %pl, $s3 align=8
  %sum: i64 = add %w0, %w1
  return %sum, $s4
}
EOF

verify_case sret_a <<'EOF'
gir 1 ptrbits=64
struct @Big9K { 0: i64(1152) } size=9216 align=8
func @sret_z(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {
  %sz: i64 = const 9216
  %tmp: ptr, $s1 = slot $s size=9216 align=8
  $s2 = store %tmp, %val, $s1 align=8
  $s3 = memcpy %out, %tmp, %sz, $s2
  return $s3
}
EOF

verify_case sret_b <<'EOF'
gir 1 ptrbits=64
struct @Big9K { 0: i64(1152) } size=9216 align=8
func @sret_z(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {
  %sz: i64 = const 9216
  %z8: i8 = const 0
  %tmp: ptr, $s1 = slot $s size=9216 align=8
  $s2 = memset %tmp, %z8, %sz, $s1
  $s3 = store %tmp, %val, $s2 align=8
  $s4 = memcpy %out, %tmp, %sz, $s3
  return $s4
}
EOF

verify_case sret_c <<'EOF'
gir 1 ptrbits=64
struct @Big9K { 0: i64(1152) } size=9216 align=8
func @sret_z(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {
  %sz: i64 = const 9216
  %t1: ptr, $s1 = slot $s size=9216 align=8
  $s2 = store %t1, %val, $s1 align=8
  %t2: ptr, $s3 = slot $s2 size=9216 align=8
  $s4 = memcpy %t2, %t1, %sz, $s3
  $s5 = memcpy %out, %t2, %sz, $s4
  return $s5
}
EOF

verify_case sret_d <<'EOF'
gir 1 ptrbits=64
struct @Big9K { 0: i64(1152) } size=9216 align=8
func @sret_z(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {
  %sz: i64 = const 9216
  %dead: i64 = const 999
  %tmp: ptr, $s1 = slot $s size=9216 align=8
  $s2 = store %tmp, %dead, $s1 align=8
  $s3 = store %tmp, %val, $s2 align=8
  $s4 = memcpy %out, %tmp, %sz, $s3
  return $s4
}
EOF

verify_case sret_e <<'EOF'
gir 1 ptrbits=64
struct @Big9K { 0: i64(1152) } size=9216 align=8
func @sret_z(%out: ptr sret @Big9K, %val: i64, $s) -> (st) export {
  %sz: i64 = const 9216
  %z64: i64 = const 0
  %off: i64 = const 8
  %tmp: ptr, $s1 = slot $s size=9216 align=8
  %p8: ptr = ptradd %tmp, %off
  $s2 = store %p8, %z64, $s1 align=8
  $s3 = store %tmp, %val, $s2 align=8
  $s4 = memcpy %out, %tmp, %sz, $s3
  return $s4
}
EOF

# Confirm all 5 shapes produce byte-identical canonical .gir output
for x in b c d e; do
    cmp -s "$tmp/sret_a.after.gir" "$tmp/sret_$x.after.gir" || {
        echo "opt_tv: FAIL sret_a and sret_$x did not converge to the same canonical .gir"
        diff -u "$tmp/sret_a.after.gir" "$tmp/sret_$x.after.gir"
        exit 1
    }
done

verify_case mem2reg_if <<'EOF'
gir 1 ptrbits=64
func @m2r_if(%c: i1, %x: i64, %y: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  $s2 = store %p, %x, $s1 align=8
  $s3 = if %c {
    $st1 = store %p, %y, $s2 align=8
    yield $st1
  } else {
    yield $s2
  }
  %v: i64, $s4 = load %p, $s3 align=8
  return %v, $s4
}
EOF

# calls copied into their callers: returns inside regions, a tail call on each side, a slot, a trap
verify_case inline_calls <<'EOF'
gir 1 ptrbits=64
trap 1 "negative" exit=1
func @clamp(%x: i64, %hi: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %n: i1 = icmp.slt %x, %z
  $s1 = trapif %n, $s code=1
  %over: i1 = icmp.sgt %x, %hi
  $s2 = if %over {
    return %hi, $s1
  } else {
    yield $s1
  }
  return %x, $s2
}
func @twice(%x: i64, %hi: i64, $s) -> (i64, st) {
  %d: i64 = add %x, %x
  tailcall @clamp(%d, %hi, $s)
}
func @put(%p: ptr, %v: i64, $s) -> (st) {
  $s1 = store %p, %v, $s align=8
  return $s1
}
func @f(%a: i64, %b: i64, $s) -> (i64, st) {
  %p: ptr, $s1 = slot $s size=8 align=8
  %r: i64, $s2 = call @twice(%a, %b, $s1)
  $s3 = call @put(%p, %r, $s2)
  %v: i64, $s4 = load %p, $s3 align=8
  tailcall @clamp(%v, %a, $s4)
}
EOF
sed -n '/^func @f(/,/^}/p' "$tmp/inline_calls.after.gir" | grep -qE 'call @|slot' && {
    echo "opt_tv: FAIL inline_calls left a call or a slot in @f"
    exit 1
}

verify_case loads <<'EOF'
gir 1 ptrbits=64
func @f(%p: ptr, %q: ptr, %x: i64, $s) -> (i64, st) {
  %c8: i64 = const 8
  %zero: i64 = const 0
  %pos: i1 = icmp.sgt %x, %zero
  %r: ptr = ptradd %p, %c8
  %a: i64, $1 = load %p, $s align=8
  $2 = store %r, %x, $1 align=8
  %b: i64, $3 = load %p, $2 align=8
  %c: i64, $4 = if %pos {
    $5 = store %q, %b, $3 align=8
    %d: i64, $6 = load %r, $5 align=8
    yield %d, $6
  } else {
    %e: i64, $7 = load %r, $3 align=8
    yield %e, $7
  }
  %g: i64, $8 = load %p, $4 align=8
  %h: i64 = add %a, %b
  %i: i64 = add %h, %c
  %j: i64 = add %i, %g
  return %j, $8
}
EOF
[ "$(grep -c ' = load ' "$tmp/loads.after.gir")" = 3 ] || { echo "opt_tv: FAIL loads: not 3 loads left"; exit 1; }

verify_case classes <<'EOF'
gir 1 ptrbits=64
disjoint 1 2 cert=5
func @f(%p: ptr, %q: ptr, %x: i32, $s) -> (i32, st) {
  %zero: i32 = const 0
  %pos: i1 = icmp.sgt %x, %zero
  %a: i32, $1 = load %p, $s align=4 class=1
  $2 = if %pos {
    $3 = store %q, %x, $1 align=4 class=2
    yield $3
  } else {
    yield $1
  }
  %b: i32, $4 = load %p, $2 align=4 class=1
  %c: i32 = add %a, %b
  return %c, $4
}
EOF
[ "$(grep -c ' = load ' "$tmp/classes.after.gir")" = 1 ] || { echo "opt_tv: FAIL classes: the second load stayed"; exit 1; }

# checks that cannot fire: a condition already passed, in a loop, in an else arm; one that must stay
verify_case checks <<'EOF'
gir 1 ptrbits=64
trap 1 "one" exit=1
trap 2 "two" exit=2
func @f(%x: i64, %y: i64, $s) -> (i64, st) {
  %zero: i64 = const 0
  %c: i1 = icmp.slt %x, %zero
  %e: i1 = icmp.slt %y, %zero
  $1 = trapif %c, $s code=1
  $2 = if %e {
    $3 = trapif %c, $1 code=2
    yield $3
  } else {
    $4 = trapif %e, $1 code=2
    yield $4
  }
  $5 = trapif %e, $2 code=2
  $6 = trapif %c, $5 code=1
  %r: i64 = add %x, %y
  return %r, $6
}
EOF
[ "$(grep -c ' = trapif ' "$tmp/checks.after.gir")" = 2 ] || { echo "opt_tv: FAIL checks: not 2 checks left"; exit 1; }
"$tool" opt --no-pass inline --drops "$tmp/drops" "$tmp/checks.before.gir" -o "$tmp/checks.noinline.gir"
python3 tests/gir_tv.py check-certs "$tmp/checks.before.gir" "$tmp/checks.noinline.gir" --drops "$tmp/drops"

# checks the facts decide: signed and unsigned bounds, one proof and two; one the facts leave open
verify_case facts <<'EOF'
gir 1 ptrbits=64
trap 1 "one" exit=1
func @f(%x: i32, %y: i32, $s) -> (i32, st) {
  %k: i32 = const 10
  fact %x lo=-3 hi=9 cert=4
  %c: i1 = icmp.sge %x, %k
  $1 = trapif %c, $s code=1
  fact %y lo=10 hi=2000000000 cert=5
  %d: i1 = icmp.sgt %x, %y
  $2 = trapif %d, $1 code=1
  %e: i1 = icmp.uge %x, %k
  $3 = trapif %e, $2 code=1
  %r: i32 = add %x, %y
  return %r, $3
}
EOF
[ "$(grep -c ' = trapif ' "$tmp/facts.after.gir")" = 1 ] || { echo "opt_tv: FAIL facts: not 1 check left"; exit 1; }

# division by constants of every kind; what is left is what may trap
verify_case divc <<'EOF'
gir 1 ptrbits=64
func @u(%x: i64, $s) -> (i64, i64, i64, st) {
  %ten: i64 = const 10
  %seven: i64 = const 7
  %big: i64 = const 0x8000000000000001
  %q: i64, $1 = div.u %x, %ten, $s
  %r: i64, $2 = rem.u %x, %ten, $1
  %w: i64, $3 = div.u %x, %seven, $2
  %b: i64, $4 = div.u %x, %big, $3
  %wb: i64 = add %w, %b
  return %q, %r, %wb, $4
}
func @s(%x: i32, %y: i128, $s) -> (i32, i32, i128, i32, st) {
  %d: i32 = const -7
  %e: i32 = const 100
  %f: i128 = const -16
  %m: i32 = const -1
  %q: i32, $1 = div.s %x, %d, $s
  %r: i32, $2 = rem.s %x, %e, $1
  %w: i128, $3 = div.s %y, %f, $2
  %t: i32, $4 = div.s %x, %m, $3
  return %q, %r, %w, %t, $4
}
EOF
verify_case zero <<'EOF'
gir 1 ptrbits=64
func @odd(%x: i64, %y: i32, %z: i8) -> (i1, i1, i1, i1) {
  %two: i64 = const 2
  %e: i32 = const 1024
  %f: i8 = const 64
  %z0: i64 = const 0
  %z1: i32 = const 0
  %z2: i8 = const 0
  %a: i64 = rem.s.nt %x, %two
  %b: i32 = rem.s.nt %y, %e
  %c: i8 = rem.s.nt %z, %f
  %p: i1 = icmp.eq %a, %z0
  %q: i1 = icmp.ne %b, %z1
  %r: i1 = icmp.eq %c, %z2
  %s: i1 = icmp.sgt %b, %z1
  return %p, %q, %r, %s
}
func @moved(%x: i32, %y: i32) -> (i1, i1, i1, i1, i32) {
  %k: i32 = const 7
  %m: i32 = const -2147483648
  %z: i32 = const 0
  %t: i32 = const 31
  %d: i32 = sub %x, %y
  %a: i1 = icmp.eq %d, %z
  %e: i32 = add %x, %k
  %b: i1 = icmp.ne %e, %m
  %f: i32 = sub %x, %m
  %c: i1 = icmp.eq %f, %k
  %g: i1 = icmp.slt %d, %z
  %h: i32 = shr.s %x, %k
  %i: i32 = shr.u %h, %t
  return %a, %b, %c, %g, %i
}
func @near(%x: i32) -> (i1, i1, i1, i32) {
  %z: i32 = const 0
  %t: i32 = const 31
  %u: i32 = const 29
  %w: i32 = const 30
  %f: i32 = const -4
  %s: i32 = shr.s %x, %t
  %b: i32 = shr.u %s, %u
  %y: i32 = add %x, %b
  %m: i32 = and %y, %f
  %r: i32 = sub %x, %m
  %p: i1 = icmp.eq %r, %z
  %b2: i32 = shr.u %x, %u
  %y2: i32 = add %x, %b2
  %m2: i32 = and %y2, %f
  %r2: i32 = sub %x, %m2
  %q: i1 = icmp.eq %r2, %z
  %g: i32 = const 3
  %h: i32 = shr.s %x, %g
  %i: i32 = shr.u %h, %w
  %n: i32 = add %x, %g
  %o: i1 = icmp.eq %n, %w
  return %p, %q, %o, %i
}
EOF
[ "$(sed '/@near/,$d' "$tmp/zero.after.gir" | grep -cE ' = (sub|shr\.s)')" = 3 ] || { echo "opt_tv: FAIL zero: a difference or a remainder only compared with 0 is still made"; grep -nE ' = (sub|shr)' "$tmp/zero.after.gir"; exit 1; }

[ "$(grep -cE ' = (div|rem)\.' "$tmp/divc.after.gir")" = 1 ] || { echo "opt_tv: FAIL divc: not 1 division left"; exit 1; }

# the texts of the other tests, whatever they hold: floats, atomics, i128, switch, calls through pointers
for f in asm examples inline isel layout native native_atomic native_c native_export native_float native_threads native_wide short traps unused; do
    verify_case "golden_$f" <"tests/golden/$f.gir"
done

echo "opt_tv: ok ($cases Z3-verified cases, 5 sret shapes canonical-identical)"
