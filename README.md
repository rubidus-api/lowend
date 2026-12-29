[한국어](README.ko.md) | **English** — **lowend v0.2.0** — [Pages](https://rubidus-api.github.io/lowend/) — [ZIP](https://github.com/rubidus-api/lowend/releases/download/v0.2.0/lowend-v0.2.0.zip) · [PDF(architecture, ko)](https://github.com/rubidus-api/lowend/releases/download/v0.2.0/lowend-architecture-v0.2.0-ko.pdf) · [PDF(mathematics, ko)](https://github.com/rubidus-api/lowend/releases/download/v0.2.0/lowend-math-v0.2.0-ko.pdf)

# lowend

<img src="docs/assets/icon.svg" alt="lowend icon" width="128" height="128" align="right"> The compiler back end made for the [Lowent](https://github.com/rubidus-api/lowent_lang) language, written in pure C.
A front end writes a module as text; lowend checks it, optimises it and gives assembly for x86-64 or aarch64 Linux or
x86-64 Windows back, or an executable.

Lowent's compiler uses it with `--backend lowend`. lowend itself knows nothing of Lowent: the border is one text format,
so any other front end can use it too.

```gir
; run: @add 40 2 => 42
gir 1 ptrbits=64

func @add(%a: i64, %b: i64) -> (i64) export {
  %sum: i64 = add %a, %b
  return %sum
}
```

> **Status:** 0.2.0. It works and is tested hard on x86-64 Linux; its aarch64 code has
> run under qemu only. The C API and the text form may still change.

## Why lowend

- **Pure C.** The library and the tool are C23 and nothing else: no C++, no assembly, no LLVM. The one
  dependency is C too and comes with it. The assembly files in `src/rt/` are start-up code for the programs lowend makes.
- **One header, five functions.** [`include/lowend.h`](include/lowend.h) takes text and gives text. It reads no file,
  starts no process and keeps no state.
- **A reference interpreter.** `lowend run` runs a module without compiling it and stops at a bad memory
  access or a false promise. Compiled code is compared with it all the time.
- **Checked while it works.** Every register allocation is checked before it becomes text, and the module is
  verified after every optimisation that changes it.
- **Your proofs count.** A front end that has proved a bound or that two pieces of memory never meet can say so,
  and the run-time checks and reads this makes needless go away.
- **C on both sides.** Functions can be called from C and call C, with structures, callbacks and
  stack arguments, under the platform's ABI.

It is not a replacement for LLVM or GCC: it has three targets, fewer optimisations, and no debugger
information beyond lines and stack frames.

## Build

You need `make`, a C23 compiler (tested with gcc 14 and clang 19) and binutils. Python 3 is needed for the tests.

```sh
make                  # build/liblowend.a and the tool build/lowend
make install          # into /usr/local; PREFIX and DESTDIR are honoured
```

## Try it

```sh
build/lowend run docs/manual/add.gir @add 40 2      # 42, in the interpreter
build/lowend asm docs/manual/add.gir -o add.s       # assembly, for as or cc
build/lowend build docs/manual/add.gir @add -o add  # an executable that calls @add: ./add 40 2
build/lowend build docs/manual/hello.gir -o hello   # one with a main; no C compiler needed
./hello                                             # hello from lowend
```

From C, link `liblowend.a` and call `lowend_assemble`; [`docs/manual/example.c`](docs/manual/example.c) is a whole program.

## Documentation

- [G-IR](docs/manual/gir.md), the language lowend reads
- [The C API](docs/manual/api.md)
- [The tool](docs/manual/tool.md)
- In Korean: [how lowend works, in diagrams](https://rubidus-api.github.io/lowend/architecture.html), and [the mathematics behind it](https://rubidus-api.github.io/lowend/book/index.html), a book

## Targets

| Target | |
|---|---|
| x86-64 Linux | works |
| aarch64 Linux | complete, run under qemu only so far (`--target aarch64`) |
| x86-64 Windows | works with GNU or LLVM tools (`--target x86-64-windows`); lowend itself runs there too |

## Tests

```sh
make test-core        # unit tests, proofs and the library as a client meets it
make test-native      # executables against the interpreter, under GNU and LLVM tools
make test-mini        # a small language compiled through lowend
make asan             # test-core under the address and undefined-behaviour sanitizers
make test             # everything, with about 600 deliberately broken copies that must be caught: long
```

What a missing tool (`llvm-mc`, `lld`, `z3`, `gdb`) would check is skipped, and the test says so.

| Path | Holds |
|---|---|
| `include/`, `src/` | the header; the library and the tool |
| `tests/` | the tests, and the small front end `tests/mini/` |
| `docs/` | the manual, and the script that makes the architecture document |
| `vendor/proven/` | an unmodified part of proven_c_lib, see [`VENDORED-proven.md`](vendor/VENDORED-proven.md) |

## License

Copyright (c) 2026 rubidus-api. [MIT License](LICENSE). `vendor/proven/` has its own
[MIT License](vendor/proven/LICENSE) and [notices](vendor/proven/THIRD_PARTY_NOTICES.md).
