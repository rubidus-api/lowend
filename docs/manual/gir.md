# G-IR

G-IR is the language lowend reads: functions of typed values, structured control flow and explicit
effects, as text in a `.gir` file. This page is its reference. Every module shown whole here is checked and
run by lowend's own tests.

## A first module

```gir
; run: @sum_to 10 => 45
; run: @safe_div 7 2 => 3
; run: @safe_div 7 0 => exit 101
gir 1 ptrbits=64
trap 1 "division by zero" exit=101

func @sum_to(%n: i64) -> (i64) {
  %zero: i64 = const 0
  %one: i64 = const 1
  %sum: i64 = loop (%i: i64 = %zero, %acc: i64 = %zero) {
    %done: i1 = icmp.uge %i, %n
    if %done {
      exit 1, %acc                      ; leaves the loop, which gives %acc
    } else {
      yield                             ; goes on after the if
    }
    %acc2: i64 = add %acc, %i
    %i2: i64 = add %i, %one
    next %i2, %acc2                     ; the next round
  }
  return %sum
}

func @safe_div(%a: i64, %b: i64, $s) -> (i64, st) {
  %zero: i64 = const 0
  %bad: i1 = icmp.eq %b, %zero
  $s1 = trapif %bad, $s code=1
  %q: i64, $s2 = div.s %a, %b, $s1
  return %q, $s2
}
```

## Text

- A line holds one statement; the end of the line ends it. Indentation and empty lines mean nothing. `;`
  starts a comment.
- `%name` is a value, `$name` a state token, `@name` a symbol or a struct. Names are made of letters,
  digits, `_` and `.` (symbols also `$`); a symbol with other characters is quoted, `@"a b"`. A value name
  belongs to its function and is defined once, before it is used. Symbols may be used before they are declared.
- Every definition says its type: `%x: i32 = add %a, %b`.
- Integers are written in decimal, negative decimal or `0x` hexadecimal, and must fit the type. Floats are
  written in hexadecimal, `0x1.8p+0` for 1.5, or as `inf`, `-inf`, `nan`, `nan:0xPAYLOAD`.
- Attributes follow the operands as `key=value`, in the order this page gives them.
- `!1:42` on a line of its own says that the statements below come from line 42 of file 1. It holds up to the next such
  line or the end of the function, whatever regions open or close between; `!-` ends it. At the end of a statement,
  before a `{`, `!1:42` is for that statement alone. A trap
  tells the place, with the function: `trap 1: integer overflow at main.src:42 in f`. The function is the one the line
  stands in; `!1:42 @g` names another, as `lowend opt` writes for what it inlined from `@g`. No symbol `@g` need exist.

`lowend fmt` prints the canonical text: values numbered from 0 in each function, one spelling for each number.
The same module always has the same canonical text.

## Types

| Type | Values |
|---|---|
| `i1` `i8` `i16` `i32` `i64` `i128` | integers of that many bits; the operation, not the type, says signed or unsigned |
| `f32` `f64` | IEEE 754 floats |
| `ptr` | an address, `ptrbits` wide |
| `v16xi8` `v8xi16` `v4xi32` `v2xi64` `v4xf32` `v2xf64` | 128 bits as equal lanes, lane 0 lowest |
| `st` | the state token, written `$name` without a type |

## The state token

An operation that touches memory, calls or may trap takes a state token last and gives a new one. The
chain of tokens is the order in which effects happen; operations without a token may be moved, shared
or left out. On each path a token is used once: not twice, and not forgotten.

A function that does any of this takes a token as its last parameter and gives one as its last result. The
token exists in the text only: it costs nothing when the program runs, and C does not see it.

## The module

```text
gir 1 ptrbits=64                            the first line: version of the text form, width of ptr
trap 1 "integer overflow" exit=101          a trap code, its message, the exit status it asks for
file 1 "main.src"                           a source file that locations name
disjoint 1 2 cert=17                        memory of class 1 and class 2 never meets (see Memory)
struct @S { 0: i32, 4: f32(2) } size=12 align=4
extern @putc(i8 sext, st) -> (i32, st)      a C function
data @table x"01000000ff000000" align=4     bytes, writable
func @f(%a: i64, $s) -> (i64, st) {         a function; `export` or `cabi` may stand before the {
```

- **`struct`** gives offsets and types of fields, for passing structures to and from C. `(2)` repeats a
  field; fields may overlap, as in a union.
- **`extern`**: `i1`, `i8` and `i16` say how C widens them, `sext` or `zext` (`i1`: `zext`).
- **`export`** marks a function that C calls by its prototype; its symbol is global.
- **`cabi`** marks one that C calls through its address only (`symaddr`), such as a callback.

## Functions and C

`extern`, `export` and `cabi` functions follow the C calling convention of the platform (System V on x86-64 Linux, AAPCS64 on aarch64, the x64 convention on Windows).
Other functions use a convention of lowend's own, which may change.

- Parameters may be of any scalar type. A structure is passed as `ptr byval @S`. One returned is written
  as a first parameter `ptr sret @R`, with no other result.
- There is at most one result besides the state token.
- Narrow parameters of an `export` function are widened on entry, whatever C left above them. A
  narrow result comes back zero-extended.
- Lane types do not cross into C.
- A `byval` structure aligned to more than 16 bytes is not supported on x86-64 yet.

```gir
gir 1 ptrbits=64

struct @Pair { 0: i64, 8: i64 } size=16 align=8

extern @abs(i32, st) -> (i32, st)

func @total(%p: ptr byval @Pair, $s) -> (i64, st) export {   ; int64_t total(struct pair p);
  %8: i64 = const 8
  %a: i64, $s1 = load %p, $s align=8
  %q: ptr = ptradd %p, %8
  %b: i64, $s2 = load %q, $s1 align=8
  %t: i64 = add %a, %b
  return %t, $s2
}

func @magnitude(%x: i32, $s) -> (i32, st) export {           ; int32_t magnitude(int32_t x);
  %r: i32, $s1 = call @abs(%x, $s)
  return %r, $s1
}
```

## Control flow

Regions nest; there are no labels and no jumps. A region ends with exactly one of:

| Ends with | Goes |
|---|---|
| `yield v, …` | out of this region, whose operation gives the values; written `yield` alone when there are none |
| `exit N, v, …` | out of N regions more: `exit 1` leaves the region around this one |
| `next v, …` | to the next round of the loop whose body this is |
| `return v, …` | out of the function |
| `trap $s code=N` | out of the program |
| `tailcall @f(v, …)` | into `@f`, in place of this function; the stack does not grow |

| Operation | |
|---|---|
| `r = if %c { … } else { … }` | `%c` is an `i1`; the `else` is always written |
| `r = switch %x { case 1 { … } case 2 { … } default { … } }` | the cases each on their own lines, `default` last |
| `r = loop (%i: T = %init, …) { … }` | the body runs again on `next`; `yield` or `exit` ends the loop |
| `r = block { … }` | a region to `exit` from |

The results stand on the left with their types, state token included: `%x: i32, $s2 = if %c {`.

```gir
; run: @name 2 => 20
; run: @name 9 => 0
; run: @clamp 50 => 9
gir 1 ptrbits=64

func @name(%k: i8) -> (i32) {
  %r: i32 = switch %k {
    case 1 {
      %a: i32 = const 10
      yield %a
    }
    case 2 {
      %b: i32 = const 20
      yield %b
    }
    default {
      %z: i32 = const 0
      yield %z
    }
  }
  return %r
}

func @clamp(%x: i32) -> (i32) {
  %max: i32 = const 9
  %big: i1 = icmp.sgt %x, %max
  %r: i32 = if %big {
    yield %max
  } else {
    yield %x
  }
  return %r
}
```

## Operations

`a, b` are operands of one type, which is the type of the result unless the table says otherwise. An
operation marked $ takes and gives the state token, after what is shown.

### Integers

| Operation | |
|---|---|
| `const N` | a constant of the type written at the definition, integer or float |
| `add` `sub` `mul` a, b | wrap at the width |
| `mulhi.s` `mulhi.u` a, b | the high half of the double-width product |
| `div.s` `div.u` `rem.s` `rem.u` a, b $ | round toward zero; the remainder has the sign of a. Trap when b is 0 and when `MIN / -1` (signed) |
| `addo.s` `addo.u` `subo.s` `subo.u` `mulo.s` `mulo.u` a, b | two results: the wrapped value, and an `i1` that is 1 when the exact one does not fit |
| `and` `or` `xor` a, b | |
| `shl` `shr.s` `shr.u` `rotl` a, b | b counts modulo the width |
| `clz` `ctz` `popcnt` `bswap` a | `clz` and `ctz` of 0 are the width |
| `icmp.P` a, b | gives `i1`. P is `eq ne slt sle sgt sge ult ule ugt uge`. Also compares `ptr` |

`div.s.nt` (and `.nt` on the others of its line, and on `fcvt.s`, `fcvt.u`) takes no state token: you promise
that it does not trap.

### Floats

| Operation | |
|---|---|
| `fadd` `fsub` `fmul` `fdiv` a, b | round to nearest, ties to even; never fused, never reordered |
| `fmin` `fmax` a, b | NaN if either is; -0 is below +0 |
| `fsqrt` `fneg` `fabs` a | |
| `fcmp.P` a, b | gives `i1`. P is `oeq one olt ole ogt oge ord`, false for a NaN, or `ueq une ult ule ugt uge uno`, true for one |

The sign and payload of a NaN that an operation makes are not specified.

### Choosing and converting

| Operation | |
|---|---|
| `select` c, a, b | a when the `i1` c is 1, else b |
| `zext` `sext` `trunc` a | to a wider or narrower integer |
| `fcvt.s` `fcvt.u` a $ | float to integer, toward zero. Traps on a NaN and out of range |
| `itof.s` `itof.u` a | integer to float, to nearest |
| `fext` `ftrunc` a | `f32` to `f64`, and back |
| `bitcast` a | the same bits as another type of the same size |

### Memory

| Operation | |
|---|---|
| `load` p $ `align=N` | the value of the type written, little-endian. `i1` is not kept in memory |
| `store` p, v $ `align=N` | |
| `memcpy` to, from, n $ | n bytes, which must not overlap |
| `memset` p, byte, n $ | |
| `slot` $ `size=N align=N` | a new stack object filled with zeros, which lives until the function returns |
| `symaddr @x` | the address of a function or data |
| `ptradd` p, n | p plus n bytes |

`load` and `store` also take `class=N` and `volatile`, in this order, after `align`.

An access must lie inside a live object, at a multiple of `align`. `lowend run` stops at one that does not;
compiled code trusts you.

**Classes.** `disjoint 1 2 cert=17` states that a byte touched under class 1 is not touched under class 2 while
its object lives, unless neither writes. The optimiser then keeps what it read of one class across
writes of the other. `cert` is the number of your proof.

### Atomics

| Operation | |
|---|---|
| `aload.O` p $ | |
| `astore.O` p, v $ | |
| `armw.R.O` p, v $ | R is `add sub and or xor xchg`; gives the old value |
| `acas.O` p, old, new $ | two results: the value found, and an `i1` that is 1 when it was swapped |
| `fence.O` $ | |

O is an order, `relaxed acquire release acq_rel seq_cst`, where C11 allows it for the operation. Atomics work
on `i8` to `i64` and `ptr`, at a multiple of their size.

### Traps and facts

| Operation | |
|---|---|
| `trapif` c $ `code=N` | traps when the `i1` c is 1 |
| `fact` a `lo=N hi=N cert=N` | states that a lies from lo to hi here |

A fact is about an integer of at most 64 bits. The values are those met going up from `lo` to `hi`, past the
largest back to 0, so `lo=-5 hi=5` means the same read signed or unsigned. The optimiser leaves out the checks
that facts make needless. `lowend run` stops at a fact that is false; compiled code trusts it.

| | |
|---|---|
| `readable` p, n | states that the n bytes at p may be read, from here until a call that may reach C |

n is an `i64` read unsigned; 0 says nothing. The optimiser may then read more of these bytes than the program does: it
compares several at once, and looks for a byte 16 at a time. It takes them to be there, not to stay as they are, for
another thread may write them. Do not state it of memory where reading is an action, as in a device. `lowend run`
stops where the bytes are not all inside one object; compiled code trusts it.

```gir
gir 1 ptrbits=64
func @find(%p: ptr, %n: i64, %c: i8, $s) -> (i64, st) export {
  readable %p, %n
  %zero: i64 = const 0
  %one: i64 = const 1
  %r: i64, $e = loop (%i: i64 = %zero, $l = $s) {
    %in: i1 = icmp.ult %i, %n
    if %in {
      yield
    } else {
      exit 1, %n, $l
    }
    %at: ptr = ptradd %p, %i
    %b: i8, $m = load %at, $l align=1
    %hit: i1 = icmp.eq %b, %c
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
```

### Calls

| Operation | |
|---|---|
| `call @f(a, …, $s)` | the results on the left, with their types |
| `calli %p(a, …, $s)` | through an address, of a function of exactly this type |
| `calli.c %p(a sext, …, $s)` | the same for a C function, with `sext` `zext` `byval @S` `sret @R` after arguments as in `extern` |

### Stacks

| Operation | |
|---|---|
| `newctx %place, %stack, %size, %fn, %arg, $s` | makes a place from which `%fn(%arg)` starts, on the `%size` bytes at `%stack` |
| `swapctx %from, %to, $s` | keeps this place in `%from` and goes on from the one in `%to` |

Tasks that take turns on one thread each have a stack; these two operations start them and go from one to another.
A place is 64 bytes at a multiple of 16, whose contents are lowend's own: do not read, write or copy them. The
program goes on after a `swapctx` when another one goes to the place it kept. That uses the place up; to come back
again it has to be kept again. To leave a task for good, go on from elsewhere and never return to its place.

```gir
gir 1 ptrbits=64

; b: the asker's place, then at 64 the task's, at 128 a number
func @count(%b: ptr, $s) -> (st) cabi {
  %k64: i64 = const 64
  %k128: i64 = const 128
  %one: i64 = const 1
  %me: ptr = ptradd %b, %k64
  %at: ptr = ptradd %b, %k128
  $e = loop (%i: i64 = %one, $l = $s) {
    $1 = store %at, %i, $l align=8
    $2 = swapctx %me, %b, $1
    %j: i64 = add %i, %one
    next %j, $2
  }
  return $e
}

func @third($s) -> (i64, st) {
  %b: ptr, $1 = slot $s size=144 align=16
  %stack: ptr, $2 = slot $1 size=16384 align=16
  %size: i64 = const 16384
  %k64: i64 = const 64
  %k128: i64 = const 128
  %task: ptr = ptradd %b, %k64
  %at: ptr = ptradd %b, %k128
  %fn: ptr = symaddr @count
  $3 = newctx %task, %stack, %size, %fn, %b, $2
  $4 = swapctx %b, %task, $3
  $5 = swapctx %b, %task, $4
  $6 = swapctx %b, %task, $5
  %n: i64, $7 = load %at, $6 align=8
  return %n, $7
}
```

- `%fn` is a function `(ptr, st) -> (st)` that follows the C convention (`cabi`, `export` or `extern`), and must not
  return: compiled code dies there.
- The stack is the program's to provide and to free; at least 1024 bytes, and as much more as what runs on it needs (C
  functions such as `printf` take tens of kilobytes). Below it, a page that cannot be written is the only guard against
  running over; frames larger than a page touch each page, so they do not jump it.
- `newctx` on a stack that was in use ends what ran there. It must not be the stack in use now.
- Kept over a `swapctx` is what a C function gives back. Not kept are the signal mask and how floats are rounded: a
  C function that changes them in one task changes them for all.
- Another thread may go on from a place, one at a time. C code that holds the address of a thread's variable over a
  switch does not expect that.
- To the optimiser both are calls of C: other tasks may have changed any memory they can reach, and `readable` ends.

`lowend run` runs them, and stops at a place that was never kept, was used already, or whose stack is gone. Compiled
code does not check. The routines come with the module, so no library is needed; on Windows they also tell the system
which stack is in use.

### Lanes

`add sub mul and or xor` and the float operations above (not the comparisons and conversions) also take
lane types, and work on each lane by itself. `select`, `load`, `store` and `bitcast` take a lane type whole.

| Operation | |
|---|---|
| `vicmp.P` `vfcmp.P` a, b | in each lane all ones where P holds, else 0; an integer lane type |
| `vsel` m, a, b | bit by bit: a where m has a 1, else b |
| `splat` a | a in every lane |
| `extract` v `lane=K` | |
| `insert` v, a `lane=K` | |
| `shuffle` v, n | byte i is the byte of v that byte i of n numbers; 0 for a number past 15. `v16xi8` |

lowend makes lanes by itself only for whole rows of integers in an innermost loop (`+ - & | ^`, and their `| ^ &` or sum
gathered; the pass `lanes`). A loop over single numbers of any other kind stays one.

```gir
; run: @hsum_scaled 1 2 3 4 => 100
gir 1 ptrbits=64

func @hsum_scaled(%a: i32, %b: i32, %c: i32, %d: i32) -> (i32) {
  %ten: i32 = const 10
  %tens: v4xi32 = splat %ten
  %v0: v4xi32 = splat %a
  %v1: v4xi32 = insert %v0, %b lane=1
  %v2: v4xi32 = insert %v1, %c lane=2
  %v3: v4xi32 = insert %v2, %d lane=3
  %w: v4xi32 = mul %v3, %tens
  %w0: i32 = extract %w lane=0
  %w1: i32 = extract %w lane=1
  %w2: i32 = extract %w lane=2
  %w3: i32 = extract %w lane=3
  %s1: i32 = add %w0, %w1
  %s2: i32 = add %s1, %w2
  %s3: i32 = add %s2, %w3
  return %s3
}
```
