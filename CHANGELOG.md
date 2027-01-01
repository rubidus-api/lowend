# Changelog

All notable changes to this project will be documented in this file.

This project follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and
[Semantic Versioning](https://semver.org/). Before 1.0.0, a new minor version may change the C API and the text form.

## [Unreleased]

## [0.4.1] - 2027-01-01

Fewer checks and reads in the code it makes, and loops over rows no longer depend on where they land. The C API and `.gir` are as in 0.4.0.

### Changed
- `order` knows that a place in a ring, `c == end ? 0 : c`, is below its end whichever way round the comparison is written:
  `hash` takes 6% less time.
- `loads` no longer forgets what was read because of a write in an arm that leaves for further out: `msort` takes 2% less time,
  `reactor` 3% less, `json` 2% more.
- On x86-64 a loop of one block over rows of 16 bytes begins on a 32-byte boundary. Where it fell badly before, it could take 1.9
  times as long. Code is about 0.2% larger.

## [0.4.0] - 2027-01-01

Text is compared and searched many bytes at a time, and tasks change stacks without the C library.

### Added
- `.gir`: `readable %p, %n` states that n bytes may be read from here until a call that may reach C. lowend then compares with
  constants 8, 4 or 2 bytes at a time (`words`), and looks for a byte 16 at a time (`seek`): with it added to what Lowent writes,
  `http` takes 14% less time.
- `.gir`: `newctx` and `swapctx` start a function on a stack of its own and change from one stack to another, without the C
  library and on all three targets. A switch takes about 4 ns on x86-64, `swapcontext` of glibc about 800; musl and Windows
  have no such function. `lowend run` runs them and stops at a place used wrongly.

### Changed
- `order` knows that `a` and `b` are k apart where `a - b == k` was found true, and removes checks that follow from it.

## [0.3.0] - 2026-12-31

Compiling takes a third of the time, functions that need no frame have none, and `.gir` says a place once.

### Added
- `.gir`: a line that is only a place, `!0:42`, gives it to the statements below, up to the next such line or the end of the
  function; `!-` ends it. What Lowent writes is 21% shorter so, and its largest module reads in two thirds of the time.
- `--libc none`: `memmove`, on every target, for C objects and front ends that call it.

### Changed
- Compiling at `-O1` takes a third of the time over what Lowent writes, a fifth for its largest modules. The code is the same.
- An address an innermost loop makes anew each round out of a row and its counter is carried as a pointer (`walk`), and a counter
  that then only counts is gone: `matmul` takes 8% less time.
- A comparison with a short literal, a call such as `same(s, "GET")`, is written out byte by byte with constants (`literal`): `http`
  takes 5% less time, and Lowent's modules are a little smaller.
- A function that calls itself twice or more and begins with a question, as in `if n < 2 return n`, is asked it before each such
  call (`ask`); a call that would end at once is not made: `fib` takes 23% less time.
- x86-64 Linux and aarch64 at `-O1`: a function makes its frame, and saves registers, only on the ways through it that need them. One
  that asks something and returns, or that calls nothing but on its way to a trap, returns without. Windows' unwinder wants the
  frame at the top, so code for Windows is as before.
- aarch64 at `-O1`: 13% fewer instructions in what Lowent writes. Neighbouring loads and stores become `ldp` and `stp`, a branch
  on zero, on the sign or on one bit is one instruction, a shift and a mask are `ubfx`, and a function that calls nothing and
  keeps nothing on the stack has no frame.
- `lowend fmt` and `lowend opt` write places so, where they change, not at the end of every line. Places at the ends of lines
  are read as before, so every text of 0.2.0 still reads and means the same; 0.2.0 does not read the new lines.

## [0.2.0] - 2026-12-30

Faster code, traps that name the function, and a public tree without made files.

### Added
- A trap says the function as well: `trap 1: integer overflow at main.src:42 in f`. In `.gir`, `!0:42 @g` gives a line
  that comes from another function than the one it stands in; `lowend opt` writes it for what it copied out of `@g`.
- Two optimisations: a loop that writes one byte over and over becomes `memset` (`fill`), and a sum that only the ways out
  of a region ask for is made on those ways (`late`).
- Two more: `x + 1` under a condition in an innermost loop is made without a branch (`count`), and a product with the loop's
  counter becomes a sum carried round the loop (`strength`).
- x86-64: a comparison's 0 or 1 is added or subtracted with `adc` or `sbb`; of the two operands of an instruction that
  overwrites one, the one no longer needed is taken, or `lea` when both are.
- Checks go that the order of values decides (`order`): `v < n` and `n <= len`, so `v < len`; a stack that grows only below
  its end; a sum that cannot overflow. `--drops` names them.
- One value held against several constants is asked at once (`sets`): one comparison for a run of numbers, a comparison and
  a table of bits for what lies within 64. The way that only leaves the function, and the one taken when two values are
  equal, are put out of the line of the code.
- What an innermost loop does to rows of integers is done 16 bytes at a time ahead of it, or by `memcpy`, where the rows lie
  apart (`lanes`): `+ - & | ^`, and what is gathered with `| ^ &` or added up. The loop itself does the rest and traps as before.
- A value that has no register of its own is taken from the register it still is in, not read back from the stack; what nobody
  reads is not stored.
- Overflow is told only where something asks for it: `addo`, `subo` and `mulo` whose second result is not used become `add`,
  `sub` and `mul`, and the same one is not made twice on a way. A constant goes into the instruction.
- In an innermost loop one of two values made before is taken by a comparison without a branch (`count`).
- A check of several things asks each by itself (`apart`): a comparison and a jump each, instead of bits joined and asked again.
- The next place in a ring, `(i + 1) % n` with `i < n`, takes a comparison instead of a division (`order`).
- x86-64: an address made before an `if` is folded, scale and all, into what its arms read and write.
- Two optimisations no longer undo each other's work until the rounds run out; 32 rounds at most, not 16.
- `--no-places` (`no_places` in the C API) leaves files, lines and functions out of what is written, for smaller programs.
- An icon, on the home pages, the book and the architecture page.

### Changed
- **Breaking:** the record `__lw_trap` is given has a new form ([the C API](docs/manual/api.md) says it): messages and names are
  stored once and records point to them. A `__lw_trap` of your own that reads the record must be written anew, and
  code made by this version needs this version's runtime. What a trap prints is the same.
- `loads` reuses a value that every way out of a block or a loop has read or written; `skip` follows the answer of a
  comparison that is given as 0 or 1 and asked about at once; `inline` copies a function called from one place up to 150
  operations, and treats the body of a recursive function as a loop. A small function that calls itself two or three times
  is copied into itself, so that most of its calls disappear.
- The repository and the ZIP no longer hold the pages, fonts and PDFs that are made from the source. They are on
  [the site](https://rubidus-api.github.io/lowend/), and the PDFs beside the ZIP of a release.

## [0.1.0] - 2026-12-27

The first public version.

### Added
- **G-IR and its text form `.gir`**: typed values, structured control flow, explicit state tokens, integers up to
  128 bits, floats, 128-bit lanes, atomics, traps, memory classes and facts. A reader that says where and why, one canonical
  spelling, a verifier with a reason for every refusal, and a reference interpreter that checks every memory access.
- **x86-64 Linux code**: assembly text for GNU `as` and `llvm-mc`, from a linear-scan register allocator whose every
  allocation is checked; stack frames with unwind notes; the System V C ABI both ways, with structures, callbacks and
  stack arguments.
- **aarch64 Linux code** (`--target aarch64`, `lowend_options.target`): integers, floats, 128-bit lanes, pointers,
  memory, atomics, traps and calls, the C ABI both ways with structures and callbacks, and instruction selection. Run under qemu only so far.
- **x86-64 Windows code** (`--target x86-64-windows`) for GNU and LLVM tools: the x64 C ABI both ways, unwind information at
  every instruction, and executables with nothing but an assembler and a linker, on the Universal CRT or, with
  `--libc msvcrt.dll`, the old C library. lowend itself runs on Windows too.
- **Optimisation** (`-O1`, the default): simplification and sharing of values, dropping of loop parameters and results that
  are always one value, stack slots into values, reuse of
  loads, removal of checks that cannot fire, division by constants, questions already answered passed over (a chain of `==`, a constant asked about at once), joining of conditions (`||`, `&&`), inlining, instruction selection, block layout,
  and leaving out unused functions. Each can be turned off.
- **The C API** (`include/lowend.h`, `liblowend.a`): `.gir` text in; a verdict, optimised text or assembly text out.
- **The tool `lowend`**: `check`, `fmt`, `run`, `opt`, `asm`, `build`. `build` makes executables with an assembler, a
  linker and glibc or musl, shared or static, and no C compiler; also programs without any libc
  (`--libc none`), which on Linux call the kernel by `@__lw_syscall` and on Windows need only `kernel32.dll`.
- **Tests**: generated modules compared between the interpreter, a simulator, the CPU and executables; a translation validator
  for the optimiser; over 200 deliberately broken copies that the tests must catch; a small front end.
- **Documentation**: the manual (English), and in Korean the architecture document and the book «lowend의 수학».
