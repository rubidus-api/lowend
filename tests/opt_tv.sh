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

same_as() { # <before> <after>; ample time, for a busy machine is no counterexample
    python3 tests/gir_tv.py verify "$tmp/$name.$1.gir" "$tmp/$name.$2.gir" --timeout-ms 120000 --require-z3 >"$tmp/$name.said" || {
        echo "opt_tv: FAIL Z3 verification failed for $name, $1 to $2"
        cat "$tmp/$name.said"
        exit 1
    }
}

facts_only=
for p in merge aegraph mem loads checks order divc inline sets apart skip fill count strength literal seek words lanes walk short ask late; do facts_only="$facts_only --no-pass $p"; done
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
    # a function copied into itself and then asked before its calls is shown in two steps, each much easier than both
    "$tool" opt --no-pass ask "$tmp/$name.before.gir" -o "$tmp/$name.unasked.gir"
    from=before
    if ! cmp -s "$tmp/$name.unasked.gir" "$tmp/$name.after.gir"; then
        same_as before unasked
        from=unasked
    fi
    if grep -q '^ *readable ' "$tmp/$name.before.gir"; then # what is read by leave of it is shown while it is there; then it alone goes
        "$tool" opt --no-pass facts "$tmp/$name.before.gir" -o "$tmp/$name.stated.gir"
        same_as "$from" stated
        "$tool" opt $facts_only "$tmp/$name.stated.gir" -o "$tmp/$name.dropped.gir"
        ! grep -q '^ *readable ' "$tmp/$name.after.gir" || { echo "opt_tv: FAIL $name: a statement is left at the end"; exit 1; }
        cmp "$tmp/$name.dropped.gir" "$tmp/$name.after.gir" || { echo "opt_tv: FAIL $name: more than the statements went at the end"; exit 1; }
    else
        same_as "$from" after
    fi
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

# what is done to rows, 16 bytes at a time: with a check of another length, and what differs gathered
verify_case lanes <<'EOF'
gir 1 ptrbits=64
trap 1 "bounds" exit=1
func @mix(%d: ptr, %a: ptr, %b: ptr, %n: i64, %len: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %q: i1 = icmp.uge %i, %n
    if %q {
      exit 1, %i, $l
    } else {
      yield
    }
    %t: i1 = icmp.uge %i, %len
    $t = trapif %t, $l code=1
    %pa: ptr = ptradd %a, %i
    %u: i8, $u = load %pa, $t align=1
    %pb: ptr = ptradd %b, %i
    %v: i8, $v = load %pb, $u align=1
    %x: i8 = xor %u, %v
    %pd: ptr = ptradd %d, %i
    $w = store %pd, %x, $v align=1
    %j: i64 = add %i, %one
    next %j, $w
  }
  return %r, $e
}
func @same(%a: ptr, %b: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, %g: i64 = %z, $l = $s) {
    %q: i1 = icmp.uge %i, %n
    if %q {
      exit 1, %g, $l
    } else {
      yield
    }
    %pa: ptr = ptradd %a, %i
    %u: i8, $u = load %pa, $l align=1
    %pb: ptr = ptradd %b, %i
    %v: i8, $v = load %pb, $u align=1
    %x: i8 = xor %u, %v
    %y: i64 = zext %x
    %h: i64 = or %g, %y
    %j: i64 = add %i, %one
    next %j, %h, $v
  }
  return %r, $e
}
func @copy(%d: ptr, %a: ptr, %n: i64, $s) -> (st) {
  %z: i64 = const 0
  %one: i64 = const 1
  %three: i64 = const 3
  $e = loop (%i: i64 = %z, $l = $s) {
    %q: i1 = icmp.uge %i, %n
    if %q {
      exit 1, $l
    } else {
      yield
    }
    %o: i64 = shl %i, %three
    %pa: ptr = ptradd %a, %o
    %u: i64, $u = load %pa, $l align=8
    %pd: ptr = ptradd %d, %o
    $w = store %pd, %u, $u align=8
    %j: i64 = add %i, %one
    next %j, $w
  }
  return $e
}
EOF
[ "$(grep -c 'memcpy' "$tmp/lanes.after.gir")" = 1 ] && [ "$(grep -c ' = loop ' "$tmp/lanes.after.gir")" = 5 ] || { echo "opt_tv: FAIL lanes: not one memcpy and two loops of lanes"; exit 1; }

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

# a function with two calls of itself, copied into itself two levels deep: eight are left
verify_case inline_self <<'EOF'
gir 1 ptrbits=64
trap 1 "overflow" exit=1
trap 3 "depth" exit=3
func @fib(%d: i64, %n: i64, $s) -> (i64, st) {
  %one: i64 = const 1
  %two: i64 = const 2
  %max: i64 = const 128
  %e: i64 = add %d, %one
  %deep: i1 = icmp.ugt %e, %max
  $a = trapif %deep, $s code=3
  %small: i1 = icmp.ult %n, %two
  if %small {
    return %n, $a
  } else {
    yield
  }
  %n1: i64 = sub %n, %one
  %x: i64, $b = call @fib(%e, %n1, $a)
  %n2: i64 = sub %n, %two
  %y: i64, $c = call @fib(%e, %n2, $b)
  %r: i64, %o: i1 = addo.u %x, %y
  $t = trapif %o, $c code=1
  return %r, $t
}
EOF
test "$(grep -c 'call @fib' "$tmp/inline_self.after.gir")" = 8 || {
    echo "opt_tv: FAIL inline_self did not copy @fib into itself twice"
    exit 1
}

# a walk of a tree with four ways down, too many to be copied into itself: what it asks first is asked before each call
verify_case ask <<'EOF'
gir 1 ptrbits=64
trap 1 "overflow" exit=1
trap 3 "depth" exit=3
func @walk(%t: ptr, %n: i64, %d: i64, $s) -> (i64, st) {
  %one: i64 = const 1
  %max: i64 = const 128
  %zero: i64 = const 0
  %e: i64 = add %d, %one
  %deep: i1 = icmp.ugt %e, %max
  $a = trapif %deep, $s code=3
  %end: i1 = icmp.eq %n, %zero
  if %end {
    return %zero, $a
  } else {
    yield
  }
  %four: i64 = const 4
  %o: i64 = shl %n, %four
  %p: ptr = ptradd %t, %o
  %l: i64, $b = load %p, $a align=8
  %x: i64, $c = call @walk(%t, %l, %e, $b)
  %eight: i64 = const 8
  %qy: ptr = ptradd %p, %eight
  %ly: i64, $fy = load %qy, $c align=8
  %y: i64, $gy = call @walk(%t, %ly, %e, $fy)
  %qz: ptr = ptradd %qy, %eight
  %lz: i64, $fz = load %qz, $gy align=8
  %z: i64, $gz = call @walk(%t, %lz, %e, $fz)
  %qw: ptr = ptradd %qz, %eight
  %lw: i64, $fw = load %qw, $gz align=8
  %w: i64, $gw = call @walk(%t, %lw, %e, $fw)
  %h1: i64 = add %x, %y
  %h2: i64 = xor %h1, %z
  %h3: i64 = add %h2, %w
  %i: i64 = add %h3, %one
  return %i, $gw
}
EOF
[ "$(grep -c '= if ' "$tmp/ask.after.gir")" = 4 ] && [ "$(grep -c 'call @walk' "$tmp/ask.after.gir")" = 4 ] || {
    echo "opt_tv: FAIL ask: not all four calls are asked"
    exit 1
}

# counting without a branch, and a product with the counter carried as a sum
verify_case count <<'EOF'
gir 1 ptrbits=64
func @count(%p: ptr, %n: i64, %k: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %z, %a: i64 = %z, $l = $s) {
    %go: i1 = icmp.uge %i, %n
    if %go {
      exit 1, %a, $l
    } else {
      yield
    }
    %q: i64, $q = block {
      %at: ptr = ptradd %p, %i
      %x: i8, $1 = load %at, $l align=1
      %w: i64 = zext %x
      %c: i1 = icmp.ult %w, %k
      if %c {
        %b: i64 = add %a, %o
        exit 1, %b, $1
      } else {
        yield
      }
      yield %a, $1
    }
    %j: i64 = add %i, %o
    next %j, %q, $q
  }
  return %r, $e
}
EOF
[ "$(grep -c 'if %' "$tmp/count.after.gir")" = 1 ] || { echo "opt_tv: FAIL count: the counting branch stayed"; exit 1; }

# the larger child of a heap: 2i + 1 made once with its overflow asked once, and the child taken without a branch
verify_case choose <<'EOF'
gir 1 ptrbits=64
trap 1 "overflow" exit=1
func @down(%p: ptr, %n: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %two: i64 = const 2
  %eight: i64 = const 8
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %a: i64, %a1: i1 = mulo.u %i, %two
    $1 = trapif %a1, $l code=1
    %b: i64, %b1: i1 = addo.u %a, %o
    $2 = trapif %b1, $1 code=1
    %go: i1 = icmp.uge %b, %n
    if %go {
      exit 1, %i, $2
    } else {
      yield
    }
    %q: i64, $q = block {
      %c: i64, %c1: i1 = mulo.u %i, %two
      $3 = trapif %c1, $2 code=1
      %d: i64, %d1: i1 = addo.u %c, %o
      $4 = trapif %d1, $3 code=1
      %x: i64 = mul %d, %eight
      %xp: ptr = ptradd %p, %x
      %v: i64, $5 = load %xp, $4 align=1
      %f: i64, %f1: i1 = addo.u %d, %o
      %y: i64 = mul %f, %eight
      %yp: ptr = ptradd %p, %y
      %w: i64, $6 = load %yp, $5 align=1
      %less: i1 = icmp.ult %v, %w
      if %less {
        exit 1, %f, $6
      } else {
        yield
      }
      yield %d, $6
    }
    next %q, $q
  }
  return %r, $e
}
EOF
[ "$(grep -c 'mulo\|addo' "$tmp/choose.after.gir")" = 2 ] && grep -q 'select' "$tmp/choose.after.gir" && [ "$(grep -c 'trapif' "$tmp/choose.after.gir")" = 2 ] ||
    { echo "opt_tv: FAIL choose: not one product, one sum and a select"; exit 1; }

verify_case strength <<'EOF'
gir 1 ptrbits=64
trap 1 "overflow" exit=1
func @col(%p: ptr, %n: i64, %k: i64, %m: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %m, %a: i64 = %z, $l = $s) {
    %end: i1 = icmp.uge %i, %n
    if %end {
      exit 1, %a, $l
    } else {
      yield
    }
    %a2: i64, $l2 = block {
      %go: i1 = icmp.ne %i, %k
      if %go {
        %t: i64 = mul %k, %i
        %at: ptr = ptradd %p, %t
        %x: i64, $1 = load %at, $l align=1
        %b: i64, %v: i1 = addo.u %a, %x
        $2 = trapif %v, $1 code=1
        exit 1, %b, $2
      } else {
        yield
      }
      yield %a, $l
    }
    %j: i64 = add %i, %o
    next %j, %a2, $l2
  }
  return %r, $e
}
func @down(%n: i32, %k: i32, $s) -> (i32, st) {
  %z: i32 = const 0
  %o: i32 = const 3
  %r: i32, $e = loop (%i: i32 = %n, %a: i32 = %z, $l = $s) {
    %go: i1 = icmp.ule %i, %o
    if %go {
      exit 1, %a, $l
    } else {
      yield
    }
    %m: i32 = mul %i, %k
    %b: i32 = xor %a, %m
    %j: i32 = sub %i, %o
    next %j, %b, $l
  }
  return %r, $e
}
EOF
[ "$(awk '/ = loop /{l=1} /^}/{l=0} l && / = mul /' "$tmp/strength.after.gir" | wc -l)" = 0 ] || { echo "opt_tv: FAIL strength: a product stayed in a loop"; exit 1; }

verify_case literal <<'EOF'
gir 1 ptrbits=64
trap 1 "bounds" exit=1
data @lit x"474554" align=1
data @four x"0100000002000000fffffffff0ffffff" align=4
func @same(%p: ptr, %n: i64, %w: ptr, %m: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %d: i1 = icmp.ne %n, %m
  if %d {
    return %z, $s
  } else {
    yield
  }
  %r: i64, $e = loop (%i: i64 = %z, $l = $s) {
    %end: i1 = icmp.uge %i, %m
    if %end {
      exit 1, %o, $l
    } else {
      yield
    }
    %q: ptr = ptradd %p, %i
    %x: i8, $1 = load %q, $l align=1
    %u: ptr = ptradd %w, %i
    %y: i8, $2 = load %u, $1 align=1
    %c: i1 = icmp.ne %x, %y
    if %c {
      exit 1, %z, $2
    } else {
      yield
    }
    %j: i64 = add %i, %o
    next %j, $2
  }
  return %r, $e
}
func @get(%p: ptr, %n: i64, $s) -> (i64, st) export {
  %w: ptr = symaddr @lit
  %m: i64 = const 3
  %r: i64, $e = call @same(%p, %n, %w, %m, $s)
  return %r, $e
}
func @got(%p: ptr, %n: i64, $s) -> (i64, st) export {
  %w: ptr = symaddr @lit
  %m: i64 = const 3
  %r: i64, $e = call @same(%p, %n, %w, %m, $s)
  return %r, $e
}
func @sum(%p: ptr, %a: i32, $s) -> (i32, i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %two: i64 = const 2
  %four: i64 = const 4
  %t: ptr = symaddr @four
  %r: i32, %k: i64, $e = loop (%i: i64 = %z, %b: i32 = %a, $l = $s) {
    %y: i64 = shl %i, %two
    %u: ptr = ptradd %t, %y
    %v: i32, $1 = load %u, $l align=4
    %c: i32 = mul %b, %v
    %q: ptr = ptradd %p, %y
    $2 = store %q, %c, $1 align=4
    %bad: i1 = icmp.eq %c, %a
    $3 = trapif %bad, $2 code=1
    %j: i64 = add %i, %o
    %end: i1 = icmp.eq %j, %four
    if %end {
      exit 1, %c, %j, $3
    } else {
      yield
    }
    next %j, %c, $3
  }
  return %r, %k, $e
}
EOF
[ "$(awk '/^func @(get|got|sum)/{f=1} /^}/{f=0} f && / = (loop|symaddr|call) /' "$tmp/literal.after.gir" | wc -l)" = 0 ] ||
    { echo "opt_tv: FAIL literal: a loop, a call or a load of the literal is left"; exit 1; }

verify_case walk <<'EOF'
gir 1 ptrbits=64
trap 1 "overflow" exit=1
func @cell(%p: ptr, %q: ptr, %n: i64, %row: i64, %col: i64, $s) -> (i64, st) {
  %z: i64 = const 0
  %o: i64 = const 1
  %c: i64 = const 3
  %r: i64, $e = loop (%k: i64 = %z, %at: i64 = %z, %a: i64 = %z, $l = $s) {
    %end: i1 = icmp.uge %k, %n
    if %end {
      exit 1, %a, $l
    } else {
      yield
    }
    %t: i64 = add %row, %k
    %u: i64 = shl %t, %c
    %x: ptr = ptradd %p, %u
    %v: i64, $1 = load %x, $l align=1
    %t2: i64 = add %col, %at
    %u2: i64 = shl %t2, %c
    %y: ptr = ptradd %q, %u2
    %w: i64, $2 = load %y, $1 align=1
    %m: i64 = mul %v, %w
    %b: i64, %f: i1 = addo.u %a, %m
    $3 = trapif %f, $2 code=1
    %at2: i64 = add %at, %n
    %k2: i64 = add %k, %o
    next %k2, %at2, %b, $3
  }
  return %r, $e
}
func @from(%p: ptr, %n: i64, %row: i64, %from: i64, $s) -> (st) {
  %o: i64 = const 3
  %c: i64 = const 2
  %v: i32 = const 7
  $e = loop (%k: i64 = %from, $l = $s) {
    %end: i1 = icmp.uge %k, %n
    if %end {
      exit 1, $l
    } else {
      yield
    }
    %t: i64 = add %k, %row
    %u: i64 = shl %t, %c
    %x: ptr = ptradd %p, %u
    $1 = store %x, %v, $l align=1
    %k2: i64 = add %k, %o
    next %k2, $1
  }
  return $e
}
EOF
[ "$(awk '/ = loop /{l=1} /^}/{l=0} l && / = shl /' "$tmp/walk.after.gir" | wc -l)" = 0 ] ||
    { echo "opt_tv: FAIL walk: an address made anew in a loop"; exit 1; }
[ "$(grep -c ' = loop (%[0-9]*: i64 = %[0-9]*, %[0-9]*: i64 = %[0-9]*, %[0-9]*: ptr = %[0-9]*, %[0-9]*: ptr = %[0-9]*, \$' "$tmp/walk.after.gir")" = 1 ] ||
    { echo "opt_tv: FAIL walk: a counter nobody asks for is carried"; exit 1; }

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

# an arm that writes and leaves changes nothing for what comes behind it
verify_case leaves <<'EOF'
gir 1 ptrbits=64
func @f(%p: ptr, %q: ptr, %x: i64, $s) -> (i64, st) {
  %a: i64, $1 = load %p, $s align=8
  %b: i64, $2 = load %q, $1 align=8
  %r: i64, $3 = block {
    %c: i1 = icmp.ule %a, %b
    if %c {
      $4 = store %q, %x, $2 align=8
      exit 1, %x, $4
    } else {
      yield
    }
    %d: i64, $5 = load %p, $2 align=8
    $6 = store %q, %d, $5 align=8
    yield %d, $6
  }
  %e: i64, $7 = load %p, $3 align=8
  %g: i64 = add %e, %r
  return %g, $7
}
EOF
[ "$(grep -c ' = load ' "$tmp/leaves.after.gir")" = 3 ] || { echo "opt_tv: FAIL leaves: not 3 loads left"; exit 1; }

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

# checks the order of values decides: a stack that grows only below its end, a remainder, a sum of what is below
verify_case order <<'EOF'
gir 1 ptrbits=64
trap 1 "bounds" exit=1
trap 2 "overflow" exit=2
func @f(%p: ptr, %n: i64, %len: i64, %k: i64, $s) -> (i64, st) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %far: i1 = icmp.ugt %n, %len
  $1 = trapif %far, $s code=1
  %none: i1 = icmp.eq %n, %zero
  $2 = trapif %none, $1 code=1
  %r: i64, $3 = loop (%i: i64 = %zero, %d: i64 = %zero, $l = $2) {
    %h: i1 = icmp.uge %i, %k
    if %h {
      exit 1, %d, $l
    } else {
      yield
    }
    %at: i64 = rem.u.nt %i, %n
    %c: i1 = icmp.uge %at, %len
    $4 = trapif %c, $l code=1
    %a: ptr = ptradd %p, %at
    %b: i8, $5 = load %a, $4 align=1
    %up: i1 = icmp.ult %d, %len
    %e: i64, $6 = if %up {
      %f: ptr = ptradd %p, %d
      $7 = store %f, %b, $5 align=1
      %g: i64, %o: i1 = addo.u %d, %one
      $8 = trapif %o, $7 code=2
      yield %g, $8
    } else {
      %m: i64 = sub %d, %one
      %q: i1 = icmp.uge %m, %len
      $9 = trapif %q, $5 code=1
      %t: ptr = ptradd %p, %m
      $10 = store %t, %b, $9 align=1
      yield %m, $10
    }
    %j: i64 = add %i, %one
    next %j, %e, $6
  }
  return %r, $3
}
EOF
[ "$(grep -c ' = trapif ' "$tmp/order.after.gir")" = 2 ] || { echo "opt_tv: FAIL order: not 2 checks left"; exit 1; }
others=
for p in merge aegraph mem loads checks divc inline sets apart skip fill count strength literal seek words lanes walk short ask late facts; do others="$others --no-pass $p"; done
"$tool" opt $others "$tmp/order.before.gir" -o "$tmp/order.alone.gir"
python3 tests/gir_tv.py check-gone "$tmp/order.before.gir" "$tmp/order.alone.gir" --require-z3
sed 's/icmp.ult %d, %len/icmp.ule %d, %len/' "$tmp/order.before.gir" >"$tmp/order.wrong.gir"
sed 's/icmp.ult \(%[0-9a-z]*\), \(%[0-9a-z]*\)$/icmp.ule \1, \2/' "$tmp/order.alone.gir" >"$tmp/order.wrong.after.gir"
! python3 tests/gir_tv.py check-gone "$tmp/order.wrong.gir" "$tmp/order.wrong.after.gir" --require-z3 >/dev/null || { echo "opt_tv: FAIL order: a stack that may pass its end is accepted"; exit 1; }

# a byte looked for 16 at a time, where two rows differ likewise, and four bytes compared at once: within `readable`
verify_case find <<'EOF'
gir 1 ptrbits=64
trap 1 "past the end" exit=1
func @find(%p: ptr, %n: i64, %from: i64, %c: i64, $s) -> (i64, st) export {
  readable %p, %n
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %from, $l = $s) {
    %in: i1 = icmp.ult %i, %n
    if %in {
      yield
    } else {
      exit 1, %n, $l
    }
    %at: ptr = ptradd %p, %i
    %b: i8, $m = load %at, $l align=1
    %w: i64 = zext %b
    %hit: i1 = icmp.eq %w, %c
    if %hit {
      exit 1, %i, $m
    } else {
      yield
    }
    %j: i64 = add %i, %one
    next %j, $m
  }
  return %r, $e
}
EOF
verify_case differ <<'EOF'
gir 1 ptrbits=64
func @same(%p: ptr, %q: ptr, %n: i64, $s) -> (i64, st) export {
  readable %p, %n
  readable %q, %n
  %zero: i64 = const 0
  %one: i64 = const 1
  %quote: i64 = const 34
  %r: i64, $e = loop (%i: i64 = %zero, $l = $s) {
    %in: i1 = icmp.ult %i, %n
    if %in {
      yield
    } else {
      exit 1, %n, $l
    }
    %at: ptr = ptradd %p, %i
    %b: i8, $m = load %at, $l align=1
    %aq: ptr = ptradd %q, %i
    %b2: i8, $m2 = load %aq, $m align=1
    %w: i64 = zext %b
    %w2: i64 = zext %b2
    %hit: i1 = icmp.ne %w, %w2
    if %hit {
      exit 1, %i, $m2
    } else {
      yield
    }
    %end: i1 = icmp.eq %w, %quote
    if %end {
      exit 1, %zero, $m2
    } else {
      yield
    }
    %j: i64 = add %i, %one
    next %j, $m2
  }
  return %r, $e
}
EOF
verify_case word <<'EOF'
gir 1 ptrbits=64
func @word(%p: ptr, %n: i64, %at: i64, $s) -> (i64, st) export {
  readable %p, %n
  %zero: i64 = const 0
  %one: i64 = const 1
  %four: i64 = const 4
  %end: i64, %o: i1 = addo.u %at, %four
  %past: i1 = icmp.ugt %end, %n
  %no: i1 = or %o, %past
  if %no {
    return %zero, $s
  } else {
    yield
  }
  %q: ptr = ptradd %p, %at
  $e = block {
    %a: i8, $1 = load %q, $s align=1
    %ka: i8 = const 116
    %ca: i1 = icmp.ne %a, %ka
    if %ca {
      exit 1, $1
    } else {
      yield
    }
    %q1: ptr = ptradd %q, %one
    %b: i8, $2 = load %q1, $1 align=1
    %kb: i8 = const 114
    %cb: i1 = icmp.ne %b, %kb
    if %cb {
      exit 1, $2
    } else {
      yield
    }
    %two: i64 = const 2
    %q2: ptr = ptradd %q, %two
    %c: i8, $3 = load %q2, $2 align=1
    %cc: i1 = icmp.ne %c, %ka
    if %cc {
      exit 1, $3
    } else {
      yield
    }
    %three: i64 = const 3
    %q3: ptr = ptradd %q, %three
    %d: i8, $4 = load %q3, $3 align=1
    %cd: i1 = icmp.ne %d, %kb
    if %cd {
      exit 1, $4
    } else {
      yield
    }
    return %one, $4
  }
  return %zero, $e
}
EOF
[ "$(grep -c ': v16xi8, .* = load ' "$tmp/find.after.gir")" = 1 ] || { echo "opt_tv: FAIL find: not looked for by lanes"; exit 1; }
[ "$(grep -c ': v16xi8, .* = load ' "$tmp/differ.after.gir")" = 2 ] || { echo "opt_tv: FAIL differ: not by lanes"; exit 1; }
[ "$(grep -c ' = load ' "$tmp/word.after.gir")" = 1 ] || { echo "opt_tv: FAIL word: not one load"; exit 1; }
for name in find differ word; do # the same, with nothing stated, is refused
    for x in before stated; do grep -v '^ *readable ' "$tmp/$name.$x.gir" >"$tmp/$name.unsaid.$x.gir"; done
    ! python3 tests/gir_tv.py verify "$tmp/$name.unsaid.before.gir" "$tmp/$name.unsaid.stated.gir" --require-z3 >/dev/null || { echo "opt_tv: FAIL $name: bytes read that nothing says are there"; exit 1; }
done

# a place in a ring moves on by a comparison; what a slice asks of its two ends is asked one after the other
cat >"$tmp/ring.before.gir" <<'EOF'
gir 1 ptrbits=64
trap 1 "bounds" exit=1
func @f(%p: ptr, %h: i64, %n: i64, %k: i8, $s) -> (i64, st) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %none: i1 = icmp.eq %n, %zero
  $1 = trapif %none, $s code=1
  %b: i64 = rem.u.nt %h, %n
  %r: i64, $r = loop (%i: i64 = %b, $l = $1) {
    %a: ptr = ptradd %p, %i
    %v: i8, $2 = load %a, $l align=1
    %c: i1 = icmp.eq %v, %k
    if %c {
      exit 1, %i, $2
    } else {
      yield
    }
    %j: i64 = add %i, %one
    %m: i64 = rem.u.nt %j, %n
    next %m, $2
  }
  return %r, $r
}
EOF
"$tool" opt $others "$tmp/ring.before.gir" -o "$tmp/ring.alone.gir"
[ "$(grep -c 'rem.u' "$tmp/ring.alone.gir")" = 1 ] || { echo "opt_tv: FAIL ring: not 1 remainder left"; exit 1; }
python3 tests/gir_tv.py check-gone "$tmp/ring.before.gir" "$tmp/ring.alone.gir" --require-z3
verify_case apart <<'EOF'
gir 1 ptrbits=64
trap 1 "slice" exit=1
func @f(%p: ptr, %len: i64, %a: i64, %b: i64, $s) -> (i8, st) {
  %zero: i64 = const 0
  %c: i1 = icmp.sgt %b, %len
  %d: i1 = icmp.slt %a, %zero
  %e: i1 = icmp.sge %a, %b
  %f: i1 = or %d, %e
  %g: i1 = or %c, %f
  $1 = trapif %g, $s code=1
  %q: ptr = ptradd %p, %a
  %v: i8, $2 = load %q, $1 align=1
  return %v, $2
}
EOF
[ "$(grep -c ' = trapif ' "$tmp/apart.after.gir")" = 3 ] || { echo "opt_tv: FAIL apart: not 3 checks"; exit 1; }

# an answer about one value behind a question about another, and a way out that writes (Lowent's lowpack, 2026-12-29)
verify_case answers <<'EOF'
gir 1 ptrbits=64
trap 1 "bounds" exit=1
func @kind(%p: ptr, %n: i64, $s) -> (i64, st) {
  %one: i64 = const 1
  %zero: i64 = const 0
  %two: i64 = const 2
  %nine: i8 = const 9
  %v: i64, %plain: i64, $1 = block {
    %far: i1 = icmp.uge %one, %n
    $2 = trapif %far, $s code=1
    %q: ptr = ptradd %p, %one
    %b: i8, $3 = load %q, $2 align=1
    %w: i64 = zext %b
    %c: i1 = icmp.ne %w, %one
    if %c {
      %d: i1 = icmp.eq %w, %zero
      %e: i64 = zext %d
      exit 1, %w, %e, $3
    } else {
      yield
    }
    yield %w, %one, $3
  }
  %folder: i1 = icmp.eq %v, %two
  %good: i64, $4 = block {
    %f: i1 = icmp.eq %plain, %zero
    if %f {
      %g: i64 = zext %folder
      exit 1, %g, $1
    } else {
      yield
    }
    yield %one, $1
  }
  %no: i1 = icmp.eq %good, %zero
  if %no {
    $5 = store %p, %nine, $4 align=1
    return %zero, $5
  } else {
    yield
  }
  if %folder {
    return %two, $4
  } else {
    yield
  }
  return %one, $4
}
EOF

# one value held against several constants: white space, digits, letters of either case
verify_case sets <<'EOF'
gir 1 ptrbits=64
func @ws(%c: i8, $s) -> (i64, st) {
  %one: i64 = const 1
  %k: i8 = const 32
  %l: i8 = const 10
  %m: i8 = const 13
  %n: i8 = const 9
  %r: i64, $1 = block {
    %a: i1 = icmp.eq %c, %k
    if %a {
      exit 1, %one, $s
    } else {
      yield
    }
    %b: i1 = icmp.eq %c, %l
    if %b {
      exit 1, %one, $s
    } else {
      yield
    }
    %d: i1 = icmp.eq %c, %m
    if %d {
      exit 1, %one, $s
    } else {
      yield
    }
    %e: i1 = icmp.eq %c, %n
    %f: i64 = zext %e
    yield %f, $s
  }
  return %r, $1
}
func @letter(%c: i32, $s) -> (i1, st) {
  %a: i32 = const 65
  %z: i32 = const 90
  %A: i32 = const 97
  %Z: i32 = const 122
  %p: i1 = icmp.uge %c, %a
  %q: i1 = icmp.ule %c, %z
  %t: i1 = and %p, %q
  %u: i1 = icmp.uge %c, %A
  %v: i1 = icmp.ule %c, %Z
  %w: i1 = and %u, %v
  %r: i1 = or %t, %w
  return %r, $s
}
EOF
[ "$(grep -c ' = icmp' "$tmp/sets.after.gir")" -le 3 ] || { echo "opt_tv: FAIL sets: more than 3 comparisons left"; exit 1; }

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
