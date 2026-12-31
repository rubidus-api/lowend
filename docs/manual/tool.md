# The tool `lowend`

```sh
lowend check FILE...                  # read and verify; FILE:LINE:COL: reason
lowend fmt [--check] FILE             # the canonical text, or whether FILE is it
lowend run [--steps N] FILE @F ARG... # run @F in the interpreter, print its results
lowend opt FILE [-o OUT.gir]          # the optimised module as .gir text
lowend asm FILE [-o OUT.s]            # assembly text of the whole module
lowend build FILE [@F] -o EXE [OBJECT]...  # an executable that starts at @main, or calls @F
lowend --version
```

## The target

`asm` and `build` write for x86-64 Linux, whatever machine they run on, unless `--target` names another:

| `--target` | code for |
|---|---|
| `x86-64` | x86-64 Linux, the default |
| `aarch64` | aarch64 Linux |
| `x86-64-windows` | x86-64 Windows, for GNU or LLVM tools (not Microsoft's `ml64` and `link`) |

aarch64 Linux takes everything x86-64 does but one: a call to C whose two results share one register there, as two
`i32` do in a structure of 8 bytes, is refused with the reason. Declare one `i64` instead.

aarch64 code has run only under `qemu-aarch64` so far, not on a real machine. That matters for atomics between
threads: which instruction gives which order is checked against the architecture's mapping, not by running.

x86-64 Windows takes everything x86-64 Linux does but these, each refused with the reason:

- a call to C with two results, which C returns in memory there: declare a first parameter `ptr sret @S`;
- a structure aligned to more than 16 passed by value (`byval`);
- a `calli` whose type has an `i128` when a function for C (`export`, `cabi`) of the module has the same type, since C passes an `i128`
  another way: write `calli.c`;
- a tail call that passes more on the stack than its function was given, which comes sooner there: four values go in
  registers, not six integers and eight floats.

With `--no-places`, `opt`, `asm` and `build` forget the file, line and function names in the text: a trap then gives its reason
only and a debugger shows no lines. Every place costs about 14 bytes of code and 16 of data, and each name is stored once; no
instruction that runs when nothing traps is different.

A function has unwind information, so debuggers and exceptions of other languages can pass through its frame. At `-O1` on Linux
the frame is made only on the ways that need one, so `rbp` and `x29` do not always lead from frame to frame: a profiler has to
use the unwind information. Code for
Windows runs well under wine and has run on Windows 11.

## Optimising

`opt`, `asm` and `build` optimise (`-O1`) unless `-O0` is given, which translates the module as it is
written. Both levels give the same answers and the same traps.

| `--no-pass NAME` | turns off |
|---|---|
| `merge` | leaving out loop parameters and results that are always one value, or that nothing asks for |
| `aegraph` | simplifying and sharing values without effects; overflow told only where it is asked for, and once |
| `mem` | turning stack slots into values, and removing needless copies and stores |
| `loads` | reusing a value that memory is known to hold, also when each way out of a block has read or written it |
| `checks` | leaving out checks that cannot fire: seen before, or by the facts |
| `order` | leaving out checks the order of values decides: `v < n` and `n <= len`, so `v < len`; and dividing for a remainder where `x <= n`: `(i + 1) % n` with `i < n` takes a comparison |
| `divc` | dividing by a constant without a division |
| `sets` | asking at once what one value is held against several constants for: `c == ' ' \|\| c == '\n' \|\| c == '\t'`, `'0' <= c && c <= '9'` |
| `apart` | asking each part of a check by itself: `trapif a or b` as two checks, so each can go or be compared and jumped on |
| `skip` | going past an `if` whose answer is known on the way there, as in a chain of `==` or a constant asked about at once |
| `short` | going straight on when one `if` has already decided the next, as in `a || b` |
| `ask` | where a function calls itself twice or more, as one that walks a tree does, asking what it asks first before each call, so that a call that would end at once is not made |
| `inline` | copying functions into their callers: small ones, and larger ones called from one place; and a small function that calls itself two or three times into itself |
| `fill` | writing one byte over and over with `memset` instead of a loop; a module that defines `memset` itself keeps its loops |
| `count` | adding a comparison's 0 or 1 instead of branching round `x + 1`, and `select` instead of branching between two values made before, in innermost loops |
| `strength` | carrying `n * i` round an innermost loop as a sum, `i` its counter |
| `literal` | reading bytes of `data` that nothing can write when compiling, and unrolling a short loop over them, as in comparing with `"GET"` |
| `seek` | looking for a byte, or for where two rows differ, 16 bytes at a time, where `readable` says they are there |
| `words` | comparing bytes with constants 8, 4 or 2 at a time, where `readable` says they are there |
| `lanes` | rows of integers in an innermost loop done 16 bytes at a time ahead of it, or by `memcpy`, where they lie apart |
| `walk` | an address made anew in every round of an innermost loop, `p + (row + i) * 8`, carried as a pointer instead |
| `late` | making a sum only where a way out asks for it |
| `facts` | dropping the facts, and what `readable` says, once they have been used |
| `isel` | choosing instructions that do several things at once (`asm`, `build`) |
| `layout` | ordering blocks so that the common way falls through (`asm`, `build`) |
| `unused` | leaving out functions that nothing reaches (`asm`, `build`) |

`--drops FILE` writes a line for every run-time check left out, with the reason and the numbers of
the proofs used.

`unused` keeps what the functions marked `export` (and @F, for `build`) reach by a call or an address. A
module that marks nothing `export` keeps everything in `asm`.

`--preserve-none` passes more arguments in registers between lowend's own functions. It is an
experiment.

## `run`

Give one argument for each parameter except state tokens, spelled as in `.gir` text; the lanes of a
lane value go with commas between. Parameters of type `ptr` cannot be given. Results are printed one a
line.

## `build`

```sh
lowend build prog.gir -o prog           # starts at the module's exported @main
lowend build prog.gir @f -o prog        # calls @f: prog 3 0x1.8p+0
```

`build` needs an assembler (GNU `as` or `llvm-mc`), a linker (GNU `ld` or `lld`) and a C library, and no C
compiler. It finds the first two along `PATH`, or takes them from `LOWEND_AS` and `LOWEND_LD`.

**A program with a main.** `@main` is what C's is, `int main(int argc, char **argv)`, and what it returns is
the exit status:

```gir
; build: => hello from lowend
gir 1 ptrbits=64

extern @puts(ptr, st) -> (i32, st)

data @text x"68656c6c6f2066726f6d206c6f77656e6400" align=1

func @main(%argc: i32, %argv: ptr, $s) -> (i32, st) export {
  %t: ptr = symaddr @text
  %n: i32, $s1 = call @puts(%t, $s)
  %ok: i32 = const 0
  return %ok, $s1
}
```

**One function.** With `@F` the program takes one argument for each parameter of F, spelled as for `lowend run`,
prints each result on its own line as `run` does, and exits with 0; with 2 when it cannot read an argument.
@F takes and gives a state token, or does neither.

**Traps.** A trap writes what C's stdio still holds, then `lowend: ` and its message to stderr, and ends the
program with its exit status. When another thread waits inside stdio, on input for instance, that first step
waits for it.

**Your own runtime.** Object files and static libraries after `-o EXE` are linked too, and what they define
comes first: lowend adds only what is still missing of `_start`, `__lw_trap` and, with `@F`, `main`. A program
with `@F` calls it as `void __lw_entry(const void *in, void *out)`, with 16 bytes for each value, and
`__lw_entry_sig` describes the values: a byte for the number of arguments, one for the number of results, then for
each its kind (0 integer, 1 float, 2 pointer) and its bits. A trap routine may be written in G-IR, as
`func @__lw_trap(%record: ptr, $s) -> (st) export`; [the C API](api.md) says what the record holds.

**The C library.** `build` links with the machine's `libc.so.6`, or on x86-64 with musl where there is no glibc.
`--libc FILE` names another: a shared one, or a static one for a program that needs no library when it runs.

| C library | |
|---|---|
| glibc 2.41, shared | tested, both targets |
| musl 1.2.5, shared and static | tested, x86-64 |
| glibc, static | refused: it also needs parts of a C compiler |
| older glibc; musl for aarch64; a machine with musl alone | not tested |

**Without a C library on Linux.** `--libc none` makes a static program that contains no libc and talks to the kernel
itself; it needs nothing else on the machine it runs on. Results, traps and exit values are the same. lowend then gives a program
four functions:

| | |
|---|---|
| `memcpy`, `memset` | as in C; compiled code calls them |
| `memmove` | as in C; unless the program has its own |
| `@__lw_syscall` | calls the kernel: the number of the system call, which differs between x86-64 and aarch64, and six arguments, 0 for those not used |

```
extern @__lw_syscall(i64, i64, i64, i64, i64, i64, i64, st) -> (i64, st)
```

The result is the kernel's own: an error is a number from -4095 to -1, such as -9 for `EBADF`. For an address in the place
of an argument or the result, take the function's address and call it with `ptr` there:

```
%f: ptr = symaddr @__lw_syscall
%n: i64, $b = calli.c %f(%write, %stdout, %text, %length, %zero, %zero, %zero, $a)
```

`main` may take the environment as a third argument, a `ptr`. Such a program's own functions may be called `write` or `exit`.
C objects can be linked when they ask for nothing of libc: compile them with `-ffreestanding -fno-stack-protector`. The program
is not position-independent, so its code is always at the same address. `@__lw_syscall` can be called with libc too.

For aarch64 it looks for `aarch64-linux-gnu-as` and `aarch64-linux-gnu-ld` before the plain names, and for the
C library also where cross compilers keep it (`/usr/aarch64-linux-gnu`). The result runs on another machine under
`qemu-aarch64 -L /usr/aarch64-linux-gnu`.

**Windows.** `lowend build --target x86-64-windows prog.gir -o prog.exe` works on Linux and on Windows. It looks for
`x86_64-w64-mingw32-as` and `x86_64-w64-mingw32-ld` first, then for the names without that prefix and LLVM's. The
program uses the Universal CRT, the C library that is part of Windows 10 and later; lowend itself links the functions
of C99 most programs use, `printf` among them. More libraries go after `-o EXE`.

| `--libc` on Windows | |
|---|---|
| not given | the Universal CRT |
| `msvcrt.dll` | the old C library, for Windows before 10: C89, and a `printf` without `%zu` |
| a file | an import library, such as mingw-w64's `libucrt.a` or `libmsvcrt.a`: for C that needs more functions |
| `none` | no C library, only `kernel32.dll` |

C code must be compiled for the library it is linked with. mingw-w64's gcc takes `msvcrt.dll` on some systems (Debian
among them) unless given `-D_UCRT`; for what it compiles without that, use `--libc` with `libmsvcrt.a`.

A start of your own is called `mainCRTStartup`. With a C library, `main` gets its arguments in the code page of
the system.

**Without a C library on Windows.** With `--libc none` the program needs `kernel32.dll` and nothing else. It has `memcpy`,
`memmove` and `memset`, but not `@__lw_syscall`: the numbers of Windows' system calls change from one version to the next. A
program with or without a C library can call the functions of `kernel32.dll` by their names. lowend knows about 190 of them, for
files, memory, processes, threads, waiting, the console and time; of functions that come in two spellings, only the one for
UTF-16, such as `CreateFileW`. For others, or another DLL, give its import library after `-o EXE`.

```
extern @GetStdHandle(i32, st) -> (i64, st)
extern @WriteFile(i64, ptr, i32, ptr, i64, st) -> (i32, st)
```

A `HANDLE` can be an `i64`; `BOOL` and `DWORD` are `i32`. Three things differ from a program with the C library:

- `main` gets its arguments in UTF-8, whatever the system's code page. They are split as the C library splits them.
- `main` gets no environment; `GetEnvironmentVariableW` reads it.
- Results and messages end their lines with a line feed alone, without a carriage return.

## lowend on Windows

```sh
make CC=x86_64-w64-mingw32-gcc EXE=.exe BUILD_DIR=build/windows build/windows/lowend.exe
```

makes `lowend.exe` on Linux; it needs no other file. It does there what lowend does elsewhere, and its default
target is x86-64 Linux there too. Names of files may hold any letter, and messages write them in UTF-8. GNU `as`
and `ld` read names in the code page of the system, so a name with other letters needs `llvm-mc` and `ld.lld`.

## Debugging

A module that says where its operations come from (`file 0 "prog.x"`, then a line `!0:12` above them) is
compiled with DWARF line information: a debugger stops at a function by name or at `prog.x:12`, and shows the line
of each frame. It is the same under GNU `as` and `llvm-mc`. Variables and types are not described.

## Exit status

| Status | Means |
|---|---|
| 0 | done |
| 1 | the file does not read, verify or compile; `fmt --check`: it is not canonical |
| 2 | wrong usage, or a file that cannot be read |
| 3 | `run`: the run ended without a result and without a trap code: a trap without a code, a memory access that is not allowed, a false fact, the step limit |
| 4 | `build`: the assembler or the linker is missing or failed |

When `run` meets a trap with a code, it exits with the value the trap declares.
