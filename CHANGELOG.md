# Changelog

All notable changes to this project will be documented in this file.

This project follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and
[Semantic Versioning](https://semver.org/). Before 1.0.0, a new minor version may change the C API and the text form.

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
