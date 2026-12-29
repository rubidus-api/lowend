# The C API

One header, `include/lowend.h`, and one archive, `build/liblowend.a`. The header is C99 and C++, and
says what every function, member and status means; this page shows how they are used.

| Function | Gives |
|---|---|
| `lowend_check` | whether the text reads and keeps the rules of G-IR |
| `lowend_optimize` | the optimised module as canonical `.gir` text |
| `lowend_assemble` | assembly text for x86-64 or aarch64 Linux or x86-64 Windows, for GNU `as` or `llvm-mc` |

All three take the text, its length, options (`NULL` for the defaults) and a result to fill. Release the
result with `lowend_result_free` whatever the status.

## An example

[`example.c`](example.c) is a whole program: it reads a `.gir` file and writes assembly.
[`add.gir`](add.gir) is a module with one function for C to call.

```sh
make
cc -Iinclude docs/manual/example.c build/liblowend.a -o example
./example docs/manual/add.gir > add.s
cc main.c add.s -o main        # main.c declares: int64_t add(int64_t, int64_t);
```

## What to know

- **Symbols.** Every function and data symbol left in the module is global in the assembly. Mark
  the functions C calls `export`: they follow the platform's C ABI, and at level 1 a function that no
  `export` function reaches is left out. A module that marks nothing keeps everything.
- **Traps.** Code that can trap calls `void __lw_trap(const void *record)`, which your runtime defines (`lowend build` brings
  one) and which must not return. The record is four 32-bit little-endian numbers: the distance from the record to
  its reason, the distance to the file's name, the line, and the distance to the function's name. Distances are signed and in bytes. The
  file's distance is 0 when the operation has no place, and the function's is 0 when the place names none. A reason is three such numbers,
  the trap's code (`0xffffffff` for a division or conversion, which have none), its exit status and the length of its message, and then
  the message. A name is its length and then its bytes. No text ends in a zero byte. [`src/rt/trap.gir`](../../src/rt/trap.gir) is a
  routine that writes `MESSAGE at FILE:LINE in FUNCTION`. Code that cannot trap needs nothing.
- **Options.** Set `size` to `sizeof(lowend_options)` and `level` to 0 or 1; the other members may be zero.
  `no_places` set to 1 leaves out files, lines and functions, for smaller output: traps give their reason only, and debuggers see no lines.
  `target` is `"x86-64"` (also when `NULL`, on every host) `"aarch64"` or `"x86-64-windows"`. The
  last two refuse a few calls ([the tool](tool.md) says which); what a target does not take is `LOWEND_UNSUPPORTED`.
  A program built against an older header keeps working when members are added at the end.
- **Messages** are lines `FILE:LINE:COL: reason` or `FILE: @function: reason`, with `file_name` as `FILE`.
- **`LOWEND_INTERNAL`** means that lowend checked its own work and refused it. No text is given. Please
  report the module.
- **Threads.** There is no shared state. Call from as many threads as you like, each with its own result.
- **The same input gives the same text**, on every host and whatever compiler built lowend.

Building modules through C functions, running them in the interpreter, and calling the assembler and
the linker are not in the API. The tool `lowend` does the last two (`lowend run`, `lowend build`).
