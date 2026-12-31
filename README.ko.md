**한국어** | [English](README.md) — **lowend v0.4.0** — [Pages](https://rubidus-api.github.io/lowend/) — [ZIP](https://github.com/rubidus-api/lowend/releases/download/v0.4.0/lowend-v0.4.0.zip) · [PDF(구조, ko)](https://github.com/rubidus-api/lowend/releases/download/v0.4.0/lowend-architecture-v0.4.0-ko.pdf) · [PDF(수학, ko)](https://github.com/rubidus-api/lowend/releases/download/v0.4.0/lowend-math-v0.4.0-ko.pdf)

# lowend

<img src="docs/assets/icon.svg" alt="lowend 아이콘" width="128" height="128" align="right"> [Lowent](https://github.com/rubidus-api/lowent_lang) 언어를 위해 만든 컴파일러 뒷단이고, 순수 C로 썼습니다.
앞단이 모듈을 글로 써서 주면, lowend가 검사하고 최적화해서 x86-64나 aarch64 리눅스 또는 x86-64 윈도우의
어셈블리로, 또는 실행 파일로 돌려줍니다.

Lowent의 컴파일러에서는 `--backend lowend`로 씁니다. lowend 자체는 Lowent를 알지 못합니다. 둘 사이에 오가는 것은
글 형식 하나이므로 다른 앞단도 쓸 수 있습니다.

```gir
; run: @add 40 2 => 42
gir 1 ptrbits=64

func @add(%a: i64, %b: i64) -> (i64) export {
  %sum: i64 = add %a, %b
  return %sum
}
```

> **상태:** 0.4.0입니다. x86-64 리눅스에서 잘 돌고 시험도 많이 거쳤습니다. aarch64 코드는
> 아직 qemu에서만 돌려 보았습니다. C API와 글 형식은 앞으로 바뀔 수 있습니다.

## lowend의 특징

- **순수 C.** 라이브러리와 도구는 C23뿐입니다. C++도, 어셈블리도, LLVM도 쓰지 않습니다. 하나뿐인
  의존성도 C이고 함께 들어 있습니다. `src/rt/`의 어셈블리 파일은 lowend가 만드는 프로그램에 넣는 시작 코드입니다.
- **헤더 하나, 함수 다섯.** [`include/lowend.h`](include/lowend.h)는 글을 받아 글을 돌려줍니다. 파일을 읽지 않고,
  프로세스를 띄우지 않고, 상태를 남기지 않습니다.
- **기준이 되는 해석기.** `lowend run`은 모듈을 컴파일하지 않고 실행하며, 잘못된 메모리 접근이나 거짓 약속을
  만나면 멈춥니다. 컴파일한 코드는 늘 이 해석기와 답을 맞춰 봅니다.
- **일하면서 검사합니다.** 레지스터 배정은 글로 나가기 전에 매번 검사하고, 모듈은 최적화가 바꿀 때마다
  다시 검증합니다.
- **앞단의 증명을 씁니다.** 값의 범위나 두 메모리가 겹치지 않는다는 것을 앞단이 증명했다면 글에 적을 수 있고,
  그 덕에 필요 없어진 실행 중 검사와 읽기는 사라집니다.
- **C와 서로 부릅니다.** 구조체, 콜백, 스택 인자까지 플랫폼의 ABI에 맞춰 C에서 부르고 C를 부를 수 있습니다.

LLVM이나 GCC를 대신하려는 것은 아닙니다. 지금은 대상이 셋이고, 최적화가 더 적으며, 디버거 정보도 줄 번호와
스택 프레임까지만 냅니다.

## 빌드

`make`, C23 컴파일러(gcc 14와 clang 19로 시험), binutils가 필요합니다. 시험에는 Python 3도 필요합니다.

```sh
make                  # build/liblowend.a and the tool build/lowend
make install          # into /usr/local; PREFIX and DESTDIR are honoured
```

## 써 보기

```sh
build/lowend run docs/manual/add.gir @add 40 2      # 42, in the interpreter
build/lowend asm docs/manual/add.gir -o add.s       # assembly, for as or cc
build/lowend build docs/manual/add.gir @add -o add  # an executable that calls @add: ./add 40 2
build/lowend build docs/manual/hello.gir -o hello   # one with a main; no C compiler needed
./hello                                             # hello from lowend
```

C에서는 `liblowend.a`를 링크하고 `lowend_assemble`을 부릅니다. [`docs/manual/example.c`](docs/manual/example.c)가 온전한 예제입니다.

## 문서

- [G-IR](docs/manual/gir.md): lowend가 읽는 언어(영어)
- [C API](docs/manual/api.md)(영어)
- [명령줄 도구](docs/manual/tool.md)(영어)
- 한국어: [그림으로 보는 lowend의 구조](https://rubidus-api.github.io/lowend/architecture.html), 책 [«lowend의 수학»](https://rubidus-api.github.io/lowend/book/index.html)

## 대상

| 대상 | |
|---|---|
| x86-64 리눅스 | 됩니다 |
| aarch64 리눅스 | 모두 됨, 아직 qemu에서만 돌려 봄 (`--target aarch64`) |
| x86-64 윈도우 | GNU 또는 LLVM 도구로 됨 (`--target x86-64-windows`). lowend 자신도 윈도우에서 돔 |

## 시험

```sh
make test-core        # unit tests, proofs and the library as a client meets it
make test-native      # executables against the interpreter, under GNU and LLVM tools
make test-mini        # a small language compiled through lowend
make asan             # test-core under the address and undefined-behaviour sanitizers
make test             # everything, with about 600 deliberately broken copies that must be caught: long
```

없는 도구(`llvm-mc`, `lld`, `z3`, `gdb`)로 할 검사는 건너뛰고, 건너뛰었다고 알려 줍니다.

| 경로 | 담긴 것 |
|---|---|
| `include/`, `src/` | 헤더, 라이브러리와 도구 |
| `tests/` | 시험과 작은 앞단 `tests/mini/` |
| `docs/` | 매뉴얼과, 구조 문서를 만드는 스크립트 |
| `vendor/proven/` | proven_c_lib의 일부를 고치지 않고 담은 것, [`VENDORED-proven.md`](vendor/VENDORED-proven.md) |

## 라이선스

Copyright (c) 2026 rubidus-api. [MIT License](LICENSE). `vendor/proven/`에는 따로
[MIT License](vendor/proven/LICENSE)와 [고지](vendor/proven/THIRD_PARTY_NOTICES.md)가 있습니다.
