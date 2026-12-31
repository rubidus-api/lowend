#!/usr/bin/env python3
"""lowend 내부 구조·수학적 기반·최적화 아키텍처 도해 문서(HTML/PDF) 자동 생성기.

공개 소스 파일(Makefile, include/, src/, tests/gir_tv.py, tests/mutants.sh)을
직접 파싱하여 지표·모듈 의존성·연산표·검증 규칙·최적화 상태를 실시간 반영한다.
외부 Python 패키지나 네트워크/CDN에 의존하지 않으며, 시각(wall-clock)을 HTML에
넣지 않아 소스가 바뀌지 않으면 출력 HTML이 바이트 단위로 동일하다.

사용법:
  python3 docs/gen_architecture.py                  # HTML + PDF 생성
  python3 docs/gen_architecture.py --if-changed     # 소스 지문 변경 시에만 재생성
  python3 docs/gen_architecture.py --check          # 최신 여부 검사 (stale 시 exit 1)
  python3 docs/gen_architecture.py --html-only      # HTML만 생성
  python3 docs/gen_architecture.py --watch          # 파일 변경 감시 자동 재생성
"""
from __future__ import annotations

import argparse
import glob
import hashlib
import html
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from collections import Counter, defaultdict
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_HTML = ROOT / "docs" / "architecture.html"
DEFAULT_PDF = ROOT / "docs" / "architecture.pdf"

META_RE = re.compile(r'<meta name="lowend-source-hash" content="([0-9a-f]{64})">')


# ---------------------------------------------------------------------------
# 1. 감시 대상 수집 및 결정적 소스 지문(SHA-256)
# ---------------------------------------------------------------------------

def watched_files(root: Path) -> list[Path]:
    files: list[Path] = []
    for rel in ("Makefile", "tests/gir_tv.py", "tests/mutants.sh", "docs/gen_architecture.py",
                "tests/golden/walk.gir", "tests/golden/walk.opt.gir", "tests/golden/walk.s"):
        p = root / rel
        if p.is_file():
            files.append(p)
    for d, exts in ((root / "include", {".h"}), (root / "src", {".c", ".h", ".inc"})):
        if d.is_dir():
            for p in sorted(d.iterdir()):
                if p.is_file() and p.suffix in exts:
                    files.append(p)
    return sorted(set(files), key=lambda p: p.relative_to(root).as_posix())


def compute_source_hash(root: Path, files: list[Path]) -> str:
    h = hashlib.sha256()
    for p in files:
        rel = p.relative_to(root).as_posix().encode("utf-8")
        data = p.read_bytes()
        h.update(rel)
        h.update(b"\0")
        h.update(str(len(data)).encode("ascii"))
        h.update(b"\0")
        h.update(data)
        h.update(b"\0")
    return h.hexdigest()


# ---------------------------------------------------------------------------
# 2. 소스 코드 자동 파싱 (단일 진실원)
# ---------------------------------------------------------------------------

@dataclass
class GOp:
    op_id: str
    name: str
    kind: str
    sig: str
    subk: str
    flags: list[str]
    operands: str
    attrs: str
    results: str


@dataclass
class Rule:
    rule_id: str
    text: str


@dataclass
class TOp:
    op_id: str
    mnemonic: str
    text_kind: str
    srcw: str
    widths: str
    iflags: str
    flagfx: str
    ops: str
    clobber: str


@dataclass
class ModuleInfo:
    rel: str
    lines: int
    role: str
    layer: str
    includes: list[str]


def read_text(p: Path) -> str:
    return p.read_text(encoding="utf-8", errors="replace")


def parse_make_list(makefile_text: str, var: str) -> list[str]:
    m = re.search(rf"^{re.escape(var)}\s*:=\s*(.*?)(?:\n(?!\s)|\Z)", makefile_text, re.M | re.S)
    if not m:
        return []
    raw = m.group(1).replace("\\\n", " ")
    return [tok.strip() for tok in raw.split() if tok.strip()]


def parse_macro_rules(header_text: str, macro_name: str) -> list[Rule]:
    m = re.search(rf"#define\s+{re.escape(macro_name)}\s*\(\s*X\s*\)\s*\\\n(.*?)(?:\n\n|\n#define)", header_text, re.S)
    if not m:
        return []
    body = m.group(1)
    rules: list[Rule] = []
    for rm in re.finditer(r'X\(\s*([A-Z0-9_]+)\s*,\s*"((?:[^"\\]|\\.)*)"\s*\)', body):
        rules.append(Rule(rm.group(1), rm.group(2)))
    return rules


def parse_g_ops(text: str) -> list[GOp]:
    ops: list[GOp] = []
    pat = re.compile(
        r'G_OP\(\s*([A-Z0-9_]+)\s*,\s*"([^"]+)"\s*,\s*([A-Z0-9_]+)\s*,\s*([A-Z0-9_]+)\s*,\s*([A-Z0-9_]+)\s*,\s*([^,]+),\s*'
        r'"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\)',
        re.S,
    )
    for m in pat.finditer(text):
        fl_raw = m.group(6).strip()
        flags = [] if fl_raw == "0" else [f.strip().removeprefix("G_OPF_") for f in fl_raw.split("|") if f.strip()]
        ops.append(
            GOp(
                op_id=m.group(1),
                name=m.group(2),
                kind=m.group(3).removeprefix("G_OPK_"),
                sig=m.group(4).removeprefix("G_SIG_"),
                subk=m.group(5).removeprefix("G_SUBK_"),
                flags=flags,
                operands=m.group(7),
                attrs=m.group(8),
                results=m.group(9),
            )
        )
    return ops


def parse_t_ops(text: str) -> list[TOp]:
    ops: list[TOp] = []
    pat = re.compile(
        r'T_OP\(\s*([A-Z0-9_]+)\s*,\s*"([^"]*)"\s*,\s*([A-Z0-9_]+)\s*,\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^,]+),\s*([^)]+)\)',
    )
    for m in pat.finditer(text):
        ops.append(
            TOp(
                op_id=m.group(1),
                mnemonic=m.group(2),
                text_kind=m.group(3).removeprefix("TX_"),
                srcw=m.group(4).strip(),
                widths=m.group(5).strip(),
                iflags=m.group(6).strip(),
                flagfx=m.group(7).strip(),
                ops=m.group(10).strip(),
                clobber=m.group(11).strip(),
            )
        )
    return ops


def parse_local_includes(text: str) -> list[str]:
    return sorted(set(re.findall(r'^\s*#include\s+"([^"]+)"', text, re.M)))


def classify_module(rel: str) -> tuple[str, str]:
    roles = {
        "include/lowend.h": ("공개 API", "외부 클라이언트가 유일하게 포함하는 공개 헤더: `.gir` 글을 받아 검사 · 최적화 · 어셈블리 글을 돌려준다"),
        "src/g_base.h": ("기반 계층", "아레나·동적 벡터·오류 코드·출력 싱크 인터페이스"),
        "src/g_base.c": ("기반 계층", "32비트 인덱스 안전 벡터·proven 아레나 래퍼"),
        "src/g_ops.inc": ("G-IR 코어", "G-IR 연산 단일 진실원 테이블(의미·플래그·텍스트 문법)"),
        "src/g_ops.h": ("G-IR 코어", "연산 종류·시그니처·부수효과 플래그 열거형"),
        "src/g_ops.c": ("G-IR 코어", "연산 테이블 메타데이터 조회 함수"),
        "src/g_ir.h": ("G-IR 코어", "G-IR 데이터 구조·빌더·텍스트·검증 규칙(G_VRULES)"),
        "src/g_ir.c": ("G-IR 코어", "모듈·함수·타입·구조체·트랩 저장소 관리"),
        "src/g_build.c": ("G-IR 코어", "영역/노드 생성 빌더 API"),
        "src/g_text.h": ("G-IR 입출력", "정본 `.gir` 어휘/표기 규칙 공통 정의"),
        "src/g_text.c": ("G-IR 입출력", "정수·부동·문자열·식별자 직렬화/역직렬화"),
        "src/g_print.c": ("G-IR 입출력", "결정적 정본 `.gir` 프린터"),
        "src/g_parse.c": ("G-IR 입출력", "구문·선언·본문 3단계 `.gir` 파서"),
        "src/g_verify.c": ("G-IR 검증", "선형성·지배·타입·구조체·트랩 정적 검증기"),
        "src/g_pass.h": ("최적화 파이프라인", "불변 패스 테이블·고정점 옵션·통계 인터페이스"),
        "src/g_pass.c": ("최적화 파이프라인", "고정점 반복 루프 및 매 변경 후 `g_verify` 강제"),
        "src/g_run.h": ("참조 인터프리터", "G-IR 의미론 실행 오라클 인터페이스"),
        "src/g_run.c": ("참조 인터프리터", "정수·부동·원자·객체 기반 메모리·트랩 참조 실행기"),
        "src/g_entry.h": ("실행 엔트리", "C `main`→G-IR 함수 브리지 헤더"),
        "src/g_entry.c": ("실행 엔트리", "명령행 인자→`export __lw_entry` 래퍼 생성"),
        "src/rt/start_x86-64.s": ("실행 파일의 바닥", "`build`가 넣는 시작 코드(x86-64)"),
        "src/rt/start-none_x86-64.s": ("실행 파일의 바닥", "libc 없는 프로그램의 시작 코드(`--libc none`)"),
        "src/rt/floor_x86-64.s": ("실행 파일의 바닥", "커널을 부르는 `__lw_syscall`과, libc가 없을 때 우리 코드가 쓰는 쓰기와 끝내기"),
        "src/rt/memcpy_x86-64.s": ("실행 파일의 바닥", "libc 없는 프로그램의 `memcpy`"),
        "src/rt/memset_x86-64.s": ("실행 파일의 바닥", "libc 없는 프로그램의 `memset`"),
        "src/rt/start-none_aarch64.s": ("실행 파일의 바닥", "같은 것의 aarch64판: 시작 코드"),
        "src/rt/floor_aarch64.s": ("실행 파일의 바닥", "같은 것의 aarch64판: 커널을 부르는 `__lw_syscall`, 쓰기와 끝내기"),
        "src/rt/memcpy_aarch64.s": ("실행 파일의 바닥", "같은 것의 aarch64판: `memcpy`"),
        "src/rt/memset_aarch64.s": ("실행 파일의 바닥", "같은 것의 aarch64판: `memset`"),
        "src/rt/start_aarch64.s": ("실행 파일의 바닥", "`build`가 넣는 시작 코드(aarch64)"),
        "src/rt/start_x86-64-windows.s": ("실행 파일의 바닥", "`build`가 넣는 시작 코드(x86-64 윈도우, UCRT)"),
        "src/rt/start-msvcrt_x86-64-windows.s": ("실행 파일의 바닥", "옛 C 라이브러리를 고른 프로그램의 시작 코드(`--libc msvcrt.dll`)"),
        "src/rt/stdio_x86-64-windows.s": ("실행 파일의 바닥", "`printf`와 `scanf` 무리: UCRT의 `__stdio_common_v*`로 잇는다"),
        "src/rt/atexit_x86-64-windows.s": ("실행 파일의 바닥", "UCRT로 지은 C가 시작 코드에 바라는 것(`atexit`)"),
        "src/rt/write_x86-64-windows.s": ("실행 파일의 바닥", "윈도우에서 `write`를 C 라이브러리의 `_write`로 잇는다"),
        "src/rt/main_x86-64-windows.s": ("실행 파일의 바닥", "gcc가 지은 C `main`이 부르는 빈 `__main`"),
        "src/rt/start-none_x86-64-windows.s": ("실행 파일의 바닥", "C 라이브러리 없는 윈도우 프로그램의 시작 코드: 명령줄을 받아 `main`에 준다"),
        "src/rt/floor_x86-64-windows.s": ("실행 파일의 바닥", "같은 프로그램에서 우리 코드가 쓰는 쓰기와 끝내기, `kernel32.dll`로"),
        "src/rt/memcpy_x86-64-windows.s": ("실행 파일의 바닥", "같은 프로그램의 `memcpy`(윈도우의 호출 규약)"),
        "src/rt/memset_x86-64-windows.s": ("실행 파일의 바닥", "같은 프로그램의 `memset`(윈도우의 호출 규약)"),
        "src/rt/args.gir": ("실행 파일의 바닥", "윈도우의 명령줄을 UTF-8 인자로 나누는 `__lw_args`, G-IR로 씀"),
        "src/rt/trap.gir": ("실행 파일의 바닥", "트랩의 글과 종료값(`__lw_trap`), G-IR로 씀"),
        "src/rt/main.gir": ("실행 파일의 바닥", "`@F`의 인자를 읽고 답을 찍는 `main`, G-IR로 씀"),
        "src/m_ir.h": ("M-IR 코어", "타겟 독립 기계어 IR·피연산자 제약·검증 규칙(M_VRULES)"),
        "src/m_ir.c": ("M-IR 코어", "블록·명령·가상 레지스터·메모리 참조·슬롯 빌더"),
        "src/m_print.c": ("M-IR 코어", "사람/골든 파일용 M-IR 텍스트 출력기"),
        "src/m_verify.c": ("M-IR 검증", "SSA·지배·플래그 수명·제약·물리 레지스터 검증기"),
        "src/m_live.h": ("레지스터 배정", "RPO 4-위치 타임라인 및 생존 구간 인터페이스"),
        "src/m_live.c": ("레지스터 배정", "후방향 데이터플로 고정점 및 구멍 포함 구간 구축"),
        "src/m_check.h": ("레지스터 배정", "배정기 독립 검증기 규칙(M_CRULES) 및 인터페이스"),
        "src/m_check.c": ("레지스터 배정", "평탄 격자 전방향 추상 해석 기반 배정 검증기"),
        "src/m_moves.h": ("레지스터 배정", "평행 이동/사이클 해소 인터페이스"),
        "src/m_moves.c": ("레지스터 배정", "함수형 그래프 위상 정렬 + `xchg`/`park` 사이클 분해"),
        "src/m_alloc.h": ("레지스터 배정", "배정기 공통 출력 구조(`spill-all` / `linear-scan`)"),
        "src/m_alloc.c": ("레지스터 배정", "검증 기준선용 전량 스필(spill-everything) 배정기"),
        "src/m_scan.c": ("레지스터 배정", "가중치·힌트·상수 재계산·온디맨드 스크래치 선형 스캔 배정기(정책 헬퍼 분리)"),
        "src/t_x64.h": ("타겟 x86-64", "레지스터·조건 코드·명령 열거형·심볼 검증"),
        "src/t_x64.c": ("타겟 x86-64", "AT&T 출력·SysV/preserve_none 클로버 집합·타겟 기술"),
        "src/t_x64_ops.inc": ("타겟 x86-64", "x86-64 명령 테이블 단일 진실원(`T_OP`)"),
        "src/l_x64.h": ("x86-64 코드생성", "x86-64 하강의 뜻과 인터페이스"),
        "src/l_x64.c": ("x86-64 코드생성", "명령 선택·SysV ABI 격자·규약의 표(System V, 윈도우)"),
        "src/l_x64_frame.h": ("x86-64 코드생성", "스택 프레임 배치 결과 구조 인터페이스"),
        "src/l_x64_frame.c": ("x86-64 코드생성", "슬롯 정렬·클로버 저장·프롤로그/에필로그·4KiB 프로브, 윈도우의 풀기 정보(`.seh_*`)"),
        "src/t_text.h": ("하강 공통", "기호 이름과 이름표의 글: 두 대상이 함께 씀"),
        "src/t_text.c": ("하강 공통", "두 어셈블러가 똑같이 읽는 기호 이름만 받고 따옴표를 붙임"),
        "src/t_a64.h": ("aarch64", "레지스터·조건 부호·즉값의 규칙"),
        "src/t_a64.c": ("aarch64", "명령 표의 꼴과 어셈블리 글"),
        "src/t_a64_ops.inc": ("aarch64", "aarch64 명령 표(정수·메모리·분기·부동·128비트 레인·원자)"),
        "src/l_a64.h": ("aarch64", "aarch64 하강의 뜻과 인터페이스"),
        "src/l_a64.c": ("aarch64", "정수·i128·부동·레인·메모리·트랩·부름의 명령 선택과 원자, 여러 일을 한 번에 하는 명령 고르기(상수·주소·곱하고 더하기·플래그), AAPCS64(C와 주고받는 구조체)"),
        "src/l_a64_frame.h": ("aarch64", "aarch64 스택 프레임 인터페이스"),
        "src/l_a64_frame.c": ("aarch64", "슬롯 정렬·레지스터 저장·닿지 않는 주소·4KiB 프로브·CFI"),
        "src/l_common.h": ("하강 공통", "하강 출력(`l_out`, `pn[]`)·거부 사유·플래그·틀의 결과: 대상과 무관"),
        "src/l_ctx.h": ("하강 공통", "하강 문맥 `l_ctx`와 대상이 채우는 표 `l_lowering`"),
        "src/l_common.c": ("하강 공통", "영역 평탄화·이음 블록·트랩 레코드·안 쓰는 함수·`preserve_none` 전파"),
        "src/l_late.h": ("하강 공통", "틀 없이 도는 블록과 틀을 만드는 자리(`l_late_plan`)의 뜻"),
        "src/l_late.c": ("하강 공통", "틀이 필요한 블록 고르기, 돌려줄 레지스터에 든 값을 틀을 만들 때까지 다른 레지스터에 두기"),
        "src/l_context.c": ("하강 공통", "스택을 만들고 갈아타는 루틴(`newctx` · `swapctx`)의 글, 타깃마다"),
        "src/l_layout.h": ("하강 공통", "블록 배치 결과(`l_layout`) 인터페이스"),
        "src/l_layout.c": ("하강 공통", "빈 블록 건너뛰기·루프 회전을 포함한 블록 순서·조건 분기 뒤집기"),
        "src/l_asm.h": ("하강 공통", "전체 컴파일 파이프라인(`lower→verify→scan→late→check→frame→layout→asm`)과 대상의 표 `l_backend`"),
        "src/l_asm.c": ("하강 공통", "GNU `as`/`llvm-mc` 호환 어셈블리(ELF와 COFF)·CFI·트랩 레코드 방출"),
        "src/o_host.h": ("외부 도구 드라이버", "도구가 도는 운영체제에 매인 것의 인터페이스: 파일 이름·명령줄·프로세스"),
        "src/o_host.c": ("외부 도구 드라이버", "POSIX(`posix_spawn`)와 윈도우(UTF-16, `CreateProcess`)의 몸"),
        "src/o_import.h": ("외부 도구 드라이버", "윈도우 프로그램이 C 라이브러리(UCRT, `msvcrt.dll`)를 찾는 import library 인터페이스"),
        "src/o_import.c": ("외부 도구 드라이버", "import library의 COFF 조각을 직접 만든다: 어셈블러와 링커 말고는 필요 없다"),
        "src/o_tool.h": ("외부 도구 드라이버", "어셈블러/링커 탐색 및 실행 인터페이스"),
        "src/o_tool.c": ("외부 도구 드라이버", "GNU/LLVM 도구 자동 판별·프로세스 실행"),
        "src/api.c": ("공개 API", "공개 함수의 몸: 읽기 · 검증 · 최적화 · 컴파일을 잇고 상태와 까닭을 돌려준다"),
        "src/api.h": ("공개 API", "공개 함수와 명령줄 도구가 함께 쓰는 단계들"),
        "src/lowend_main.c": ("CLI 도구", "`lowend check · fmt · opt · run · asm · build` 진입점"),
    }
    if rel in roles:
        return roles[rel]
    if rel.startswith("src/g_pass_"):
        return ("최적화 패스", "등록형 G-IR 최적화 패스 구현")
    return ("기타", "프로젝트 소스 모듈")


def parse_walk(root: Path) -> dict:
    """도해 12의 예시: 골든 시험이 지키는 lowend의 실제 출력."""
    src = [l for l in read_text(root / "tests/golden/walk.gir").splitlines()[2:]]
    opt = read_text(root / "tests/golden/walk.opt.gir")
    opt = opt[opt.index("func @sum"):].splitlines()
    asm = [l.expandtabs(4) for l in read_text(root / "tests/golden/walk.s").splitlines()
           if re.match(r"\t[a-z]|[a-zA-Z.][\w.]*:$", l)]
    return {"src": src, "opt": opt, "asm": asm}


def parse_pass_table(text: str) -> tuple[list[tuple[str, bool]], int]:
    m_rounds = re.search(r"G_PASS_DEFAULT_ROUNDS\s*=\s*(\d+)", text)
    max_rounds = int(m_rounds.group(1)) if m_rounds else 16
    m_tbl = re.search(r"static\s+const\s+g_pass\s+\w+\s*\[\s*\]\s*=\s*\{(.*?)\};", text, re.S)
    entries: list[tuple[str, bool]] = []
    if m_tbl:
        for em in re.finditer(r'\{\s*"([^"]+)"\s*,\s*(true|false)\s*,', m_tbl.group(1)):
            entries.append((em.group(1), em.group(2) == "true"))
    return entries, max_rounds


def parse_mutants_count(text: str, n_gv: int, n_mv: int) -> tuple[int, int, int]:
    ef = len(re.findall(r'^expect_fail\s+"', text, re.M))
    ebf = len(re.findall(r'^expect_build_fail\s+"', text, re.M))
    return ef, ebf, ef + ebf + n_gv + n_mv


def parse_tv_rules(text: str) -> tuple[list[str], int]:
    m = re.search(r"rules\s*=\s*\[(.*?)\n\s*\]", text, re.S)
    names = re.findall(r'\(\s*"([a-z0-9_]+)"\s*,', m.group(1)) if m else []
    m_bits = re.search(r"ALL_INT_BITS\s*=\s*\(([^)]+)\)", text)
    nbits = len([x for x in m_bits.group(1).split(",") if x.strip()]) if m_bits else 6
    return names, len(names) * nbits


def parse_cli_usage(text: str) -> list[str]:
    m = re.search(r'static int usage\(void\)\s*\{\s*fputs\((.*?),', text, re.S)
    if not m:
        return []
    lines = re.findall(r'"([^"]*\\n)"', m.group(1))
    out: list[str] = []
    for ln in lines:
        s = ln.replace("\\n", "").strip()
        s = re.sub(r"^usage:\s*", "", s)
        out.append(s)
    return out


def parse_project(root: Path, files: list[Path], src_hash: str) -> dict:
    makefile = read_text(root / "Makefile")
    lib_src = parse_make_list(makefile, "LIB_SRC")
    vendor_src = parse_make_list(makefile, "VENDOR_SRC")

    g_ops = parse_g_ops(read_text(root / "src" / "g_ops.inc"))
    g_vrules = parse_macro_rules(read_text(root / "src" / "g_ir.h"), "G_VRULES")
    m_vrules = parse_macro_rules(read_text(root / "src" / "m_ir.h"), "M_VRULES")
    m_crules = parse_macro_rules(read_text(root / "src" / "m_check.h"), "M_CRULES")
    t_ops = parse_t_ops(read_text(root / "src" / "t_x64_ops.inc"))
    registered_passes, max_rounds = parse_pass_table(read_text(root / "src" / "g_pass.c"))
    pass_files = sorted(p.name for p in (root / "src").glob("g_pass_*.c"))

    mut_ef, mut_ebf, mut_total = parse_mutants_count(
        read_text(root / "tests" / "mutants.sh"), len(g_vrules), len(m_vrules)
    )
    tv_rules, tv_proofs = parse_tv_rules(read_text(root / "tests" / "gir_tv.py"))
    cli_lines = parse_cli_usage(read_text(root / "src" / "lowend_main.c"))

    modules: list[ModuleInfo] = []
    total_src_lines = 0
    inc_graph: dict[str, list[str]] = {}
    for p in sorted((root / "include").glob("*.h")) + sorted(
        q for q in (root / "src").iterdir() if q.is_file() and q.suffix in {".c", ".h", ".inc"}
    ) + sorted((root / "src" / "rt").iterdir()):
        rel = p.relative_to(root).as_posix()
        txt = read_text(p)
        nlines = len(txt.splitlines())
        total_src_lines += nlines
        layer, role = classify_module(rel)
        incs = parse_local_includes(txt)
        modules.append(ModuleInfo(rel=rel, lines=nlines, role=role, layer=layer, includes=incs))
        inc_graph[p.name] = incs

    # G-IR op 카테고리/플래그 집계
    kind_counts = Counter(op.kind for op in g_ops)
    flag_counts = Counter(f for op in g_ops for f in op.flags)
    sig_groups = {
        "정수·비트·오버플로": {"CONST", "INT_BIN", "INT_OVF", "INT_UN"},
        "부동소수점(IEEE-754)": {"FLT_BIN", "FLT_UN"},
        "비교·선택": {"ICMP", "FCMP", "SELECT"},
        "형 변환": {"EXT", "TRUNC", "FTOI", "ITOF", "FRESIZE", "BITCAST"},
        "메모리·주소": {"LOAD", "STORE", "MEMCPY", "MEMSET", "SLOT", "SYMADDR", "PTRADD"},
        "원자 연산": {"ARMW", "ACAS", "FENCE"},
        "부름·트랩·영역·종결": {"CALL", "CALLI", "TRAPIF", "FACT", "IF", "SWITCH", "LOOP", "BLOCK", "VALS", "TRAP", "TAILCALL"},
    }
    cat_ops: dict[str, list[GOp]] = defaultdict(list)
    for op in g_ops:
        placed = False
        if op.op_id in {"ALOAD", "ASTORE"}:
            cat_ops["원자 연산"].append(op)
            placed = True
        else:
            for cname, sigs in sig_groups.items():
                if op.sig in sigs:
                    cat_ops[cname].append(op)
                    placed = True
                    break
        if not placed:
            cat_ops["기타"].append(op)

    t_kind_counts = Counter(op.text_kind for op in t_ops)
    t_cat_map = [
        ("이동·확장·주소", {"MOV", "MOVX", "MOVGX"}),
        ("정수 산술·비트·시프트", {"2ADDR", "IMUL3", "ONE", "CXX", "SHIFT", "SHD", "CMP"}),
        ("조건 이동·설정·교환", {"SETCC", "CMOV", "XCHG"}),
        ("원자 연산", {"RMWM"}),
        ("SSE 부동·변환", {"SSE", "SSEP", "CMPS", "CVT", "FCVT"}),
        ("분기·부름·복귀·스택", {"JCC", "JMP", "CALL", "TAILJMP", "CALLR", "BARE"}),
    ]
    t_cat_counts = []
    for label, ks in t_cat_map:
        rows = [op for op in t_ops if op.text_kind in ks]
        t_cat_counts.append((label, len(rows), ", ".join(sorted(set(op.mnemonic or op.op_id.lower() for op in rows))[:8])))

    has_pn = "L_F_PRESERVE_NONE" in read_text(root / "src" / "l_common.h")
    has_g_pass = (root / "src" / "g_pass.c").is_file()
    has_gir_tv = (root / "tests" / "gir_tv.py").is_file()
    has_aegraph = any("aegraph" in n for n in pass_files)
    has_mem_pass = any("mem" in n or "zfill" in n or "dse" in n for n in pass_files)

    # t_x64 CALLER_SAVED / CALLER_SAVED_PN 확인
    t_x64_txt = read_text(root / "src" / "t_x64.c")
    has_pn_clob = "CALLER_SAVED_PN" in t_x64_txt
    n_pregs_m = re.search(r"pregs\[([A-Z0-9_]+)\]", t_x64_txt)
    n_int_regs = 16
    n_xmm_regs = 16

    # x86-64 하강 argregs / argregs_pn 확인
    lx64_txt = read_text(root / "src" / "l_x64.c")
    pn_arg_m = re.search(r"argregs_pn\[(\d+)\]", lx64_txt)
    pn_arg_count = int(pn_arg_m.group(1)) if pn_arg_m else 10

    return {
        "root": root,
        "source_hash": src_hash,
        "source_hash_short": src_hash[:16],
        "watched_count": len(files),
        "lib_src": lib_src,
        "vendor_src": vendor_src,
        "modules": modules,
        "total_src_lines": total_src_lines,
        "inc_graph": inc_graph,
        "g_ops": g_ops,
        "g_kind_counts": kind_counts,
        "g_flag_counts": flag_counts,
        "g_cat_ops": cat_ops,
        "g_vrules": g_vrules,
        "m_vrules": m_vrules,
        "m_crules": m_crules,
        "t_ops": t_ops,
        "t_kind_counts": t_kind_counts,
        "t_cat_counts": t_cat_counts,
        "registered_passes": registered_passes,
        "walk": parse_walk(root),
        "pass_files": pass_files,
        "max_rounds": max_rounds,
        "mut_ef": mut_ef,
        "mut_ebf": mut_ebf,
        "mut_total": mut_total,
        "tv_rules": tv_rules,
        "tv_proofs": tv_proofs,
        "cli_lines": cli_lines,
        "has_pn": has_pn,
        "has_pn_clob": has_pn_clob,
        "pn_arg_count": pn_arg_count,
        "has_g_pass": has_g_pass,
        "has_gir_tv": has_gir_tv,
        "has_aegraph": has_aegraph,
        "has_mem_pass": has_mem_pass,
        "n_int_regs": n_int_regs,
        "n_xmm_regs": n_xmm_regs,
        "pregs_macro": n_pregs_m.group(1) if n_pregs_m else "T_NPREGS",
    }


# ---------------------------------------------------------------------------
# 3. 공통 SVG 도해 빌더 (깔끔한 좌표, 겹침 방지, A4 폭 최적화)
# ---------------------------------------------------------------------------

def esc(s: str) -> str:
    return html.escape(str(s), quote=True)


def fmt_inline_code(s: str) -> str:
    parts = re.split(r"`([^`]+)`", s)
    out = []
    for i, part in enumerate(parts):
        if i % 2 == 1:
            out.append(f"<code>{esc(part)}</code>")
        else:
            out.append(esc(part))
    return "".join(out)


def svg_defs() -> str:
    return """
  <defs>
    <marker id="arr" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#334155"/>
    </marker>
    <marker id="arr-blue" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#1d4ed8"/>
    </marker>
    <marker id="arr-teal" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#0f766e"/>
    </marker>
    <marker id="arr-amber" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#b45309"/>
    </marker>
    <marker id="arr-red" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#b91c1c"/>
    </marker>
    <marker id="arr-purple" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="6.5" markerHeight="6.5" orient="auto-start-reverse">
      <path d="M 0 1 L 10 5 L 0 9 z" fill="#6d28d9"/>
    </marker>
    <filter id="sh" x="-4%" y="-6%" width="108%" height="118%">
      <feDropShadow dx="0" dy="1.5" stdDeviation="2" flood-color="#0f172a" flood-opacity="0.08"/>
    </filter>
  </defs>"""


def box(x: float, y: float, w: float, h: float, title: str, sub: str = "", fill: str = "#ffffff",
        stroke: str = "#334155", title_color: str = "#0f172a", sub_color: str = "#475569",
        rx: float = 7, sw: float = 1.4, dash: str = "", tsize: float = 11.5, ssize: float = 9.3,
        sub2: str = "") -> str:
    da = f' stroke-dasharray="{dash}"' if dash else ""
    if sub2:
        ty, sy, sy2 = y + h * 0.30, y + h * 0.56, y + h * 0.80
        txt = (
            f'<text x="{x+w/2:.1f}" y="{ty:.1f}" text-anchor="middle" font-size="{tsize}" font-weight="700" fill="{title_color}">{esc(title)}</text>'
            f'<text x="{x+w/2:.1f}" y="{sy:.1f}" text-anchor="middle" font-size="{ssize}" fill="{sub_color}">{esc(sub)}</text>'
            f'<text x="{x+w/2:.1f}" y="{sy2:.1f}" text-anchor="middle" font-size="{ssize}" fill="{sub_color}">{esc(sub2)}</text>'
        )
    elif sub:
        ty, sy = y + h * 0.42, y + h * 0.72
        txt = (
            f'<text x="{x+w/2:.1f}" y="{ty:.1f}" text-anchor="middle" font-size="{tsize}" font-weight="700" fill="{title_color}">{esc(title)}</text>'
            f'<text x="{x+w/2:.1f}" y="{sy:.1f}" text-anchor="middle" font-size="{ssize}" fill="{sub_color}">{esc(sub)}</text>'
        )
    else:
        txt = f'<text x="{x+w/2:.1f}" y="{y+h/2+4:.1f}" text-anchor="middle" font-size="{tsize}" font-weight="700" fill="{title_color}">{esc(title)}</text>'
    return f'<g filter="url(#sh)"><rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{rx}" fill="{fill}" stroke="{stroke}" stroke-width="{sw}"{da}/>{txt}</g>'


# 도해 1: 전체 컴파일러 백엔드 파이프라인 & 다중 오라클
def svg_pipeline(d: dict) -> str:
    n_gop = len(d["g_ops"])
    n_gv = len(d["g_vrules"])
    n_mv = len(d["m_vrules"])
    n_mc = len(d["m_crules"])
    n_top = len(d["t_ops"])
    return f'''<svg viewBox="0 0 920 355" width="100%" role="img" aria-label="lowend 전체 파이프라인 도해">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="343" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  <text x="24" y="30" font-size="11" font-weight="700" fill="#475569">주 컴파일 파이프라인 (정본 입력 → G-IR → 최적화 → M-IR → x86-64 → 실행 파일)</text>

  <!-- 검증 띠의 바탕과 점선은 상자보다 먼저 그려 상자 뒤로 지나가게 한다 -->
  <rect x="22" y="252" width="878" height="82" rx="9" fill="#ffffff" stroke="#94a3b8" stroke-width="1.2" stroke-dasharray="5 4"/>
  <!-- Dashed oracle connectors -->
  <line x1="238" y1="114" x2="140" y2="278" stroke="#0f766e" stroke-width="1.2" stroke-dasharray="3 3" marker-end="url(#arr-teal)"/>
  <line x1="564" y1="114" x2="365" y2="278" stroke="#6d28d9" stroke-width="1.2" stroke-dasharray="3 3" marker-end="url(#arr-purple)"/>
  <line x1="560" y1="226" x2="575" y2="278" stroke="#0e7490" stroke-width="1.2" stroke-dasharray="3 3" marker-end="url(#arr-teal)"/>
  <line x1="852" y1="226" x2="800" y2="278" stroke="#be123c" stroke-width="1.2" stroke-dasharray="3 3" marker-end="url(#arr-red)"/>
  <!-- Row 1: Front -> G-IR -> Verify -> Opt -> Lower -->
  {box(22, 48, 122, 66, "입력 (.gir / API)", "언어 독립 프런트엔드", sub2="g_parse · g_build", fill="#eff6ff", stroke="#2563eb", title_color="#1e3a8a")}
  {box(176, 48, 124, 66, "G-IR 모듈", f"연산 {n_gop}종 · RVSDG", sub2="선형 상태 토큰 $s", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a")}
  {box(332, 48, 124, 66, "g_verify", f"규칙 {n_gv}종 강제", sub2="선형·지배·타입·ABI", fill="#fef3c7", stroke="#d97706", title_color="#92400e")}
  {box(488, 48, 152, 66, "g_pass (고정점)", f"상한 {d['max_rounds']}라운드 · -O0/-O1", sub2="매 변경 후 g_verify", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95")}
  {box(672, 48, 132, 66, "l_x64 하강", "영역 평탄화 · 선택", sub2="SysV · preserve_none", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e")}
  {box(822, 48, 78, 66, "m_verify", f"{n_mv}규칙", sub2="SSA/플래그", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=10.5, ssize=8.7)}

  <line x1="144" y1="81" x2="174" y2="81" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="300" y1="81" x2="330" y2="81" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="456" y1="81" x2="486" y2="81" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="640" y1="81" x2="670" y2="81" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="804" y1="81" x2="820" y2="81" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>

  <!-- Fixed point loop arc on g_pass -->
  <path d="M 594 48 C 594 27, 534 27, 534 46" fill="none" stroke="#6d28d9" stroke-width="1.4" stroke-dasharray="4 3" marker-end="url(#arr-purple)"/>
  <text x="564" y="24" text-anchor="middle" font-size="8.6" font-weight="600" fill="#6d28d9">변화 없을 때까지 반복</text>

  <!-- Connector down from m_verify to Row 2 -->
  <path d="M 861 114 L 861 138 L 78 138 L 78 158" fill="none" stroke="#334155" stroke-width="1.6" stroke-linejoin="round" marker-end="url(#arr)"/>

  <!-- Row 2: Live -> Scan/Alloc -> Check -> Frame -> Asm -> o_tool -->
  {box(22, 160, 118, 66, "m_live", "RPO 4-위치 수명", sub2="후방향 고정점·구멍", fill="#ecfeff", stroke="#0891b2", title_color="#155e75")}
  {box(172, 160, 134, 66, "m_scan / m_alloc", "선형 스캔 · 전량 스필", sub2="m_moves 평행 이동", fill="#dcfce7", stroke="#16a34a", title_color="#14532d")}
  {box(338, 160, 126, 66, "m_check (독립)", f"배정 규칙 {n_mc}종", sub2="평탄 격자 추상 해석", fill="#fef3c7", stroke="#d97706", title_color="#92400e")}
  {box(496, 160, 128, 66, "frame · layout", "스택 틀 · 블록 순서", sub2="CFI·프로브·루프 회전", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e")}
  {box(656, 160, 118, 66, "l_asm", f"AT&T 텍스트 ({n_top}행)", sub2="트랩 레코드 · .loc", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e")}
  {box(804, 160, 96, 66, "o_tool", "GNU / LLVM", sub2="4조합 링크", fill="#f1f5f9", stroke="#475569", title_color="#0f172a")}

  <line x1="140" y1="193" x2="170" y2="193" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="306" y1="193" x2="336" y2="193" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="464" y1="193" x2="494" y2="193" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="624" y1="193" x2="654" y2="193" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="774" y1="193" x2="802" y2="193" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>

  <!-- Verification / Oracle band -->
  <text x="38" y="271" font-size="10.2" font-weight="700" fill="#334155">독립 오라클 · 형식 검증 계층 (liblowend.a 외부 분리 / 차등 비교)</text>

  {box(38, 280, 196, 44, "g_run (참조 인터프리터)", "객체 기반 메모리 · 정밀 트랩 오라클", fill="#f0fdf4", stroke="#15803d", title_color="#14532d", tsize=10.2, ssize=8.6)}
  {box(256, 280, 206, 44, "tests/gir_tv.py (Z3 SMT)", f"번역 검증 · 규칙 {d['tv_proofs']}증명 · 증명서", fill="#f5f3ff", stroke="#6d28d9", title_color="#4c1d95", tsize=10.2, ssize=8.6)}
  {box(484, 280, 192, 44, "tests/m_sim.c (M-IR 흉내기)", "미정의 비트 마스크 · x86-64 의미 검증", fill="#ecfeff", stroke="#0e7490", title_color="#155e75", tsize=10.2, ssize=8.6)}
  {box(698, 280, 186, 44, "실제 CPU · 4조합 실행 비교", "as/llvm-mc × ld/ld.lld + 변이 시험", fill="#fff1f2", stroke="#be123c", title_color="#881337", tsize=10.2, ssize=8.6)}

</svg>'''


# 도해 2: 소스 모듈 계층 및 의존성 DAG
def svg_module_layers(d: dict) -> str:
    n_lib = len(d["lib_src"])
    n_ven = len(d["vendor_src"])
    return f'''<svg viewBox="0 0 920 350" width="100%" style="max-height:206px;display:block;margin:0 auto" role="img" aria-label="모듈 계층 및 의존성 DAG">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="338" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>

  <!-- Hard boundary boxes -->
  <rect x="20" y="18" width="880" height="44" rx="7" fill="#fef2f2" stroke="#dc2626" stroke-width="1.2" stroke-dasharray="5 3"/>
  <text x="460" y="37" text-anchor="middle" font-size="10.2" font-weight="700" fill="#991b1b">격리 불변식: check-deps.sh (클라이언트 헤더 차단) · check-globals.sh (가변 전역 변수 0) · check-vendor.sh (proven 원본 보존)</text>
  <text x="460" y="53" text-anchor="middle" font-size="9.2" fill="#b91c1c">라이브러리 liblowend.a ({n_lib}개 소스 + vendor/proven {n_ven}개) · 외부 Z3 / Python / POSIX 도구 의존 없음</text>

  <!-- Layer 0 -->
  <text x="26" y="96" font-size="9.5" font-weight="700" fill="#64748b">L0 CLI</text>
  {box(108, 74, 210, 40, "lowend_main.c", "check · fmt · opt · run · asm · build", fill="#f1f5f9", stroke="#334155", tsize=10.5, ssize=8.8)}
  {box(348, 74, 170, 40, "o_tool · o_host · o_import", "GNU/LLVM 도구 탐색·실행", fill="#f1f5f9", stroke="#475569", tsize=10.5, ssize=8.8)}
  {box(548, 74, 170, 40, "g_entry.{h,c}", "__lw_entry 브리지 생성", fill="#eff6ff", stroke="#2563eb", tsize=10.5, ssize=8.8)}
  {box(748, 74, 150, 40, "include/lowend.h", "유일한 공개 헤더", fill="#dbeafe", stroke="#1d4ed8", tsize=10.5, ssize=8.8)}

  <!-- Layer 1: x86-64 backend -->
  <text x="26" y="156" font-size="9.5" font-weight="700" fill="#0369a1">L1 타겟</text>
  {box(108, 134, 160, 44, "l_asm.{h,c}", "컴파일 드라이버·어셈블리", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10.3, ssize=8.7)}
  {box(288, 134, 150, 44, "l_x64_frame.{h,c}", "프레임·CFI·프로브", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10.3, ssize=8.7)}
  {box(458, 134, 210, 44, "l_x64.{h,c}", "하강 · 규약의 표 · preserve_none", fill="#bae6fd", stroke="#0369a1", title_color="#0c4a6e", tsize=10.3, ssize=8.7)}
  {box(688, 134, 210, 44, "t_x64.{h,c} + t_x64_ops.inc", f"x86-64 테이블 ({len(d['t_ops'])}행) · AT&T", fill="#bae6fd", stroke="#0369a1", title_color="#0c4a6e", tsize=10.3, ssize=8.7)}

  <!-- Layer 2: M-IR target independent -->
  <text x="26" y="218" font-size="9.5" font-weight="700" fill="#15803d">L2 M-IR</text>
  {box(108, 196, 154, 44, "m_scan.c / m_alloc.{h,c}", "선형 스캔 / 전량 스필", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10.2, ssize=8.6)}
  {box(280, 196, 136, 44, "m_moves.{h,c}", "평행 이동 · xchg/park", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10.2, ssize=8.6)}
  {box(434, 196, 146, 44, "m_check.{h,c}", "배정 검증기 (추상 해석)", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=10.2, ssize=8.6)}
  {box(598, 196, 132, 44, "m_live.{h,c}", "RPO 수명 · 고정점", fill="#ecfeff", stroke="#0891b2", title_color="#155e75", tsize=10.2, ssize=8.6)}
  {box(748, 196, 150, 44, "m_ir/print/verify", "타겟 독립 기계어 IR", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10.2, ssize=8.6)}

  <!-- Layer 3: G-IR -->
  <text x="26" y="276" font-size="9.5" font-weight="700" fill="#1d4ed8">L3 G-IR</text>
  {box(108, 256, 178, 42, "g_pass.{h,c}", f"고정점 패스 (상한 {d['max_rounds']})", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10.2, ssize=8.6)}
  {box(304, 256, 146, 42, "g_run.{h,c}", "참조 인터프리터", fill="#f0fdf4", stroke="#15803d", title_color="#14532d", tsize=10.2, ssize=8.6)}
  {box(468, 256, 142, 42, "g_verify.c", f"G-IR 검증 ({len(d['g_vrules'])}규칙)", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=10.2, ssize=8.6)}
  {box(628, 256, 270, 42, "g_ir/build/ops/text/print/parse", f"RVSDG · g_ops.inc ({len(d['g_ops'])}종)", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a", tsize=10.2, ssize=8.6)}

  <!-- Layer 4: Base -->
  <text x="26" y="324" font-size="9.5" font-weight="700" fill="#475569">L4 기반</text>
  {box(108, 308, 440, 26, "g_base.{h,c}  (아레나 · 32비트 안전 벡터 · 오류 · 싱크)", "", fill="#e2e8f0", stroke="#475569", tsize=9.6, rx=5)}
  {box(568, 308, 330, 26, "vendor/proven  (arena · heap · sys_mem, 무수정)", "", fill="#f1f5f9", stroke="#64748b", tsize=9.6, rx=5, dash="4 2")}

  <!-- Dependency arrows (top -> down) -->
  <line x1="188" y1="114" x2="188" y2="132" stroke="#334155" stroke-width="1.2" marker-end="url(#arr)"/>
  <line x1="250" y1="114" x2="390" y2="114" stroke="#64748b" stroke-width="1.0" stroke-dasharray="2 2"/>
  <line x1="188" y1="178" x2="188" y2="194" stroke="#0284c7" stroke-width="1.2" marker-end="url(#arr-blue)"/>
  <line x1="363" y1="178" x2="348" y2="194" stroke="#0284c7" stroke-width="1.2" marker-end="url(#arr-blue)"/>
  <line x1="563" y1="178" x2="795" y2="194" stroke="#0284c7" stroke-width="1.2" marker-end="url(#arr-blue)"/>
  <line x1="793" y1="178" x2="823" y2="194" stroke="#0284c7" stroke-width="1.2" marker-end="url(#arr-blue)"/>
  <line x1="262" y1="218" x2="278" y2="218" stroke="#16a34a" stroke-width="1.2" marker-end="url(#arr-teal)"/>
  <line x1="416" y1="218" x2="432" y2="218" stroke="#16a34a" stroke-width="1.2" marker-end="url(#arr-teal)"/>
  <line x1="563" y1="178" x2="563" y2="254" stroke="#1d4ed8" stroke-width="1.0" stroke-dasharray="3 3" marker-end="url(#arr-blue)"/>
  <line x1="197" y1="298" x2="197" y2="306" stroke="#475569" stroke-width="1.1" marker-end="url(#arr)"/>
  <line x1="760" y1="298" x2="760" y2="306" stroke="#475569" stroke-width="1.1" marker-end="url(#arr)"/>
  <line x1="548" y1="321" x2="566" y2="321" stroke="#475569" stroke-width="1.1" marker-end="url(#arr)"/>
</svg>'''


# 도해 3: RVSDG 영역 트리 & 선형 상태 토큰 사슬
def svg_rvsdg() -> str:
    return f'''<svg viewBox="0 0 920 330" width="100%" role="img" aria-label="G-IR RVSDG 영역 트리 및 선형 상태 토큰">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="318" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>

  <!-- Outer func region -->
  <rect x="22" y="20" width="540" height="290" rx="10" fill="#eff6ff" stroke="#1d4ed8" stroke-width="1.6"/>
  <text x="38" y="42" font-size="11.2" font-weight="700" fill="#1e3a8a">func @sum_checked(%p: ptr, %n: i64, $s0) → (i64, st)</text>

  <!-- Loop region -->
  <rect x="40" y="56" width="504" height="214" rx="9" fill="#ffffff" stroke="#0284c7" stroke-width="1.5"/>
  <text x="56" y="76" font-size="10.4" font-weight="700" fill="#0c4a6e">loop (%i = 0, %acc = 0, $sl = $s0)   ← 진입 파라미터(φ-노드 불필요)</text>

  <!-- Pure DAG inside loop -->
  <rect x="56" y="90" width="188" height="122" rx="7" fill="#f0fdf4" stroke="#16a34a" stroke-width="1.2" stroke-dasharray="4 3"/>
  <text x="150" y="108" text-anchor="middle" font-size="9.6" font-weight="700" fill="#15803d">순수 연산 DAG (자유 이동·GVN 가능)</text>
  {box(70, 118, 160, 32, "%done = icmp.uge %i, %n", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=9.2, rx=5)}
  {box(70, 160, 160, 32, "%addr = ptradd %p, %i*8", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=9.2, rx=5)}

  <!-- Linear State Token chain -->
  <rect x="262" y="90" width="266" height="162" rx="7" fill="#fffbeb" stroke="#d97706" stroke-width="1.2"/>
  <text x="395" y="108" text-anchor="middle" font-size="9.6" font-weight="700" fill="#92400e">선형 상태 토큰 사슬 (순서 고정 · 복제/소실 금지)</text>

  <!-- if inside loop -->
  <rect x="278" y="118" width="234" height="58" rx="6" fill="#ffffff" stroke="#d97706" stroke-width="1.1"/>
  <text x="395" y="133" text-anchor="middle" font-size="9.2" font-weight="700" fill="#92400e">if %done {{ exit 1, %acc, $sl }} else {{ yield }}</text>
  <rect x="292" y="142" width="96" height="24" rx="4" fill="#fef3c7" stroke="#b45309" stroke-width="0.9"/>
  <text x="340" y="158" text-anchor="middle" font-size="8.7" fill="#78350f">then → exit 1</text>
  <rect x="404" y="142" width="94" height="24" rx="4" fill="#fef3c7" stroke="#b45309" stroke-width="0.9"/>
  <text x="451" y="158" text-anchor="middle" font-size="8.7" fill="#78350f">else → yield</text>

  {box(276, 186, 102, 50, "trapif %oob", "state 필수", sub2="$s1 ← $sl", fill="#fee2e2", stroke="#dc2626", title_color="#991b1b", tsize=9.3, ssize=8.1, rx=5)}
  {box(412, 186, 102, 50, "load %addr", "align=8", sub2="$s2 ← $s1", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.3, ssize=8.1, rx=5)}

  <line x1="378" y1="211" x2="410" y2="211" stroke="#b45309" stroke-width="1.6" marker-end="url(#arr-amber)"/>
  <text x="395" y="203" text-anchor="middle" font-size="8.4" font-weight="700" fill="#b45309">$s1</text>

  <!-- Loop back edge -->
  <text x="292" y="246" text-anchor="middle" font-size="9.0" font-weight="700" fill="#0369a1">next %i+1, %acc+%v, $s2</text>
  <path d="M 190 242 C 130 264, 70 250, 70 218" fill="none" stroke="#0284c7" stroke-width="1.4" marker-end="url(#arr-blue)"/>
  <line x1="230" y1="134" x2="276" y2="134" stroke="#16a34a" stroke-width="1.3" marker-end="url(#arr-teal)"/>
  <line x1="230" y1="176" x2="276" y2="196" stroke="#16a34a" stroke-width="1.1" stroke-dasharray="3 2" marker-end="url(#arr-teal)"/>
  <text x="292" y="294" text-anchor="middle" font-size="10.2" font-weight="700" fill="#1e3a8a">return %res, $sr   ← 외부 토큰 $sr은 단 한 번 소비</text>

  <!-- Right side: Tree Dominance diagram -->
  <rect x="582" y="20" width="316" height="290" rx="10" fill="#ffffff" stroke="#94a3b8" stroke-width="1.3"/>
  <text x="740" y="42" text-anchor="middle" font-size="11" font-weight="700" fill="#0f172a">구문 지배 트리 (rgn(d) ⪯ rgn(u))</text>
  <text x="740" y="58" text-anchor="middle" font-size="8.9" fill="#64748b">지배자 트리 계산(Cooper et al.) 없이 영역 조상만으로 검사</text>

  {box(682, 74, 116, 36, "func (depth 0)", "", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a", tsize=10, rx=6)}
  {box(682, 134, 116, 36, "loop (depth 1)", "", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10, rx=6)}
  {box(602, 198, 122, 36, "if-then (d=2)", "", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.8, rx=6)}
  {box(756, 198, 122, 36, "if-else (d=2)", "", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.8, rx=6)}

  <line x1="740" y1="110" x2="740" y2="132" stroke="#334155" stroke-width="1.4" marker-end="url(#arr)"/>
  <line x1="716" y1="170" x2="665" y2="196" stroke="#334155" stroke-width="1.4" marker-end="url(#arr)"/>
  <line x1="764" y1="170" x2="815" y2="196" stroke="#334155" stroke-width="1.4" marker-end="url(#arr)"/>

  <!-- Forbidden cross-branch edge -->
  <path d="M 692 234 C 720 258, 760 258, 788 234" fill="none" stroke="#dc2626" stroke-width="1.5" stroke-dasharray="4 3" marker-end="url(#arr-red)"/>
  <text x="740" y="264" text-anchor="middle" font-size="9.0" font-weight="700" fill="#dc2626">금지: 형제 영역 간 참조 (DOM 위반)</text>

  <rect x="600" y="274" width="280" height="26" rx="5" fill="#f1f5f9" stroke="#cbd5e1"/>
  <text x="740" y="291" text-anchor="middle" font-size="8.8" fill="#334155">선형 규칙: 각 경로에서 사용 ≤1 (LINEAR), 미사용 금지 (DROP)</text>
</svg>'''


# 도해 4: src/g_ops.inc 실시간 연산 분포 차트
def svg_g_ops_chart(d: dict) -> str:
    total = len(d["g_ops"])
    fc = d["g_flag_counts"]
    kc = d["g_kind_counts"]
    bars = [
        ("PURE (순수·자유이동)", fc.get("PURE", 0), "#16a34a"),
        ("STATE (상태 토큰)", fc.get("STATE", 0), "#d97706"),
        ("MEM (메모리·원자)", fc.get("MEM", 0), "#0284c7"),
        ("TRAPS (트랩 가능)", fc.get("TRAPS", 0), "#dc2626"),
        ("NT (.nt 증명 가능)", fc.get("NT", 0), "#7c3aed"),
        ("REGION (영역 마디)", kc.get("REGION", 0), "#0f766e"),
        ("TERM (종결자)", kc.get("TERM", 0), "#475569"),
    ]
    max_v = max((v for _, v, _ in bars), default=1)
    y0 = 46
    rh = 31
    items = []
    for idx, (lbl, val, col) in enumerate(bars):
        y = y0 + idx * rh
        bw = (val / max_v) * 430 if max_v else 0
        pct = (val / total * 100) if total else 0
        items.append(
            f'<text x="196" y="{y+16}" text-anchor="end" font-size="10.0" font-weight="600" fill="#1e293b">{esc(lbl)}</text>'
            f'<rect x="208" y="{y+3}" width="430" height="19" rx="4" fill="#e2e8f0"/>'
            f'<rect x="208" y="{y+3}" width="{bw:.1f}" height="19" rx="4" fill="{col}"/>'
            f'<text x="{208 + bw + 9:.1f}" y="{y+16.5}" font-size="9.6" font-weight="700" fill="#0f172a">{val}개 ({pct:.0f}%)</text>'
        )
    # Also draw category mini summary on right
    cats = list(d["g_cat_ops"].items())
    cat_lines = []
    for idx, (cname, ops) in enumerate(cats):
        cy = 58 + idx * 30
        cat_lines.append(
            f'<text x="772" y="{cy}" font-size="9.4" font-weight="600" fill="#334155">{esc(cname)}</text>'
            f'<text x="890" y="{cy}" text-anchor="end" font-size="9.6" font-weight="700" fill="#1d4ed8">{len(ops)}</text>'
            f'<line x1="772" y1="{cy+6}" x2="890" y2="{cy+6}" stroke="#e2e8f0" stroke-width="1"/>'
        )
    return f'''<svg viewBox="0 0 920 278" width="100%" role="img" aria-label="G-IR 연산 부수효과 및 범주 분포">
  <rect x="6" y="6" width="908" height="266" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  <text x="24" y="29" font-size="11" font-weight="700" fill="#0f172a">src/g_ops.inc 실시간 집계: 총 {total}개 연산 (중복 플래그 포함)</text>
  {"".join(items)}
  <rect x="756" y="26" width="146" height="232" rx="8" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="829" y="42" text-anchor="middle" font-size="9.8" font-weight="700" fill="#0f172a">범주별 연산 수</text>
  {"".join(cat_lines)}
</svg>'''


# 도해 5: M-IR 평탄화, Critical Edge 제거, 피연산자 제약 & 플래그
def svg_mir_lowering() -> str:
    return f'''<svg viewBox="0 0 920 290" width="100%" style="max-height:179px;display:block;margin:0 auto" role="img" aria-label="M-IR 평탄화 및 피연산자 제약">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="278" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>

  <!-- Left: Flattened CFG without critical edge param ambiguity -->
  <text x="24" y="29" font-size="11" font-weight="700" fill="#0f172a">1) 영역 → 기본 블록 평탄화 (무조건 점프만 인자 전달)</text>
  {box(128, 44, 170, 50, "b0 (entry, args)", "jcc %fl, b1  ; 인자 없음", sub2="jmp b2       ; 인자 없음", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a", tsize=10.0, ssize=8.6)}
  {box(34, 130, 152, 48, "b1 (then)", "mov %v1, 10", sub2="jmp b3(%v1)", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10.0, ssize=8.6)}
  {box(238, 130, 152, 48, "b2 (else)", "mov %v2, 20", sub2="jmp b3(%v2)", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10.0, ssize=8.6)}
  {box(118, 214, 190, 48, "b3(%p0) (join)", "블록 b1·b2 끝에 평행 이동", sub2="critical edge 이동 충돌 0", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10.0, ssize=8.6)}
  <line x1="170" y1="94" x2="112" y2="128" stroke="#334155" stroke-width="1.4" marker-end="url(#arr)"/>
  <line x1="256" y1="94" x2="312" y2="128" stroke="#334155" stroke-width="1.4" marker-end="url(#arr)"/>
  <line x1="112" y1="178" x2="176" y2="212" stroke="#16a34a" stroke-width="1.4" marker-end="url(#arr-teal)"/>
  <line x1="312" y1="178" x2="250" y2="212" stroke="#16a34a" stroke-width="1.4" marker-end="url(#arr-teal)"/>

  <!-- Divider -->
  <line x1="422" y1="22" x2="422" y2="268" stroke="#cbd5e1" stroke-width="1.2" stroke-dasharray="4 3"/>

  <!-- Right Top: Operand Constraints -->
  <text x="444" y="29" font-size="11" font-weight="700" fill="#0f172a">2) 피연산자 제약 모델 (m_cons)</text>
  {box(444, 44, 84, 52, "M_C_ANY", "레지스터", sub2="또는 스택", fill="#f1f5f9", stroke="#475569", tsize=9.5, ssize=8.3)}
  {box(536, 44, 84, 52, "M_C_REG", "임의의", sub2="물리 레지스터", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a", tsize=9.5, ssize=8.3)}
  {box(628, 44, 84, 52, "M_C_FIXED", "지정 레지스터", sub2="rax/rcx/rdi", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.5, ssize=8.3)}
  {box(720, 44, 86, 52, "M_C_REUSE", "2-주소 공유", sub2="def == use[k]", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=9.5, ssize=8.3)}
  {box(814, 44, 84, 52, "M_C_STACK", "스택 슬롯", sub2="전용 배치", fill="#fee2e2", stroke="#dc2626", title_color="#991b1b", tsize=9.5, ssize=8.3)}

  <!-- Right Bottom: Flags vreg lifetime -->
  <text x="444" y="130" font-size="11" font-weight="700" fill="#0f172a">3) 플래그 가상 레지스터 (M_RC_FLAGS) 수명 불변식</text>
  <rect x="444" y="144" width="454" height="118" rx="8" fill="#ffffff" stroke="#94a3b8"/>
  {box(462, 162, 120, 44, "cmp %a, %b", "def %fl (fdefs)", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=9.8, ssize=8.4)}
  {box(614, 162, 118, 44, "add %x, %y", "FL_WRITES", fill="#fee2e2", stroke="#dc2626", title_color="#991b1b", tsize=9.8, ssize=8.4, dash="4 2")}
  {box(764, 162, 116, 44, "jcc.lt b1", "use %fl (freads)", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=9.8, ssize=8.4)}
  <line x1="582" y1="184" x2="612" y2="184" stroke="#dc2626" stroke-width="1.3" stroke-dasharray="3 2" marker-end="url(#arr-red)"/>
  <line x1="732" y1="184" x2="762" y2="184" stroke="#dc2626" stroke-width="1.3" stroke-dasharray="3 2" marker-end="url(#arr-red)"/>
  <text x="671" y="232" text-anchor="middle" font-size="9.4" font-weight="700" fill="#991b1b">사이 명령이 플래그를 쓰거나 깨면 m_verify(FLAGS) 및 m_check(FLAGS)가 즉시 거부</text>
  <text x="671" y="249" text-anchor="middle" font-size="8.8" fill="#475569">예외: M_FL_NONE(mov·lea·push/pop·xchg) 명령만 플래그 수명 구간 내부 통과 허용</text>
</svg>'''


# 도해 6: SysV AMD64 분류 반격자 + x86-64 스택 프레임 배치
def svg_abi_and_frame() -> str:
    return f'''<svg viewBox="0 0 920 352" width="100%" style="max-height:216px;display:block;margin:0 auto" role="img" aria-label="SysV AMD64 분류 격자 및 x86-64 스택 프레임">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="340" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>

  <!-- Left: SysV Semilattice -->
  <text x="220" y="29" text-anchor="middle" font-size="11" font-weight="700" fill="#0f172a">SysV AMD64 8바이트 분류 반격자 (l_x64.c)</text>
  {box(148, 46, 144, 38, "SYSV_MEM (⊤)", "메모리/스택 전달 · sret", fill="#fee2e2", stroke="#dc2626", title_color="#991b1b", tsize=10.0, ssize=8.4)}
  {box(148, 114, 144, 38, "SYSV_INT", "GPR (rdi..r9 / rax, rdx)", fill="#dbeafe", stroke="#1d4ed8", title_color="#1e3a8a", tsize=10.0, ssize=8.4)}
  {box(148, 182, 144, 38, "SYSV_SSE", "XMM (xmm0..xmm7)", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10.0, ssize=8.4)}
  {box(148, 250, 144, 38, "SYSV_NO_CLASS (⊥)", "초기값 / 빈 패딩", fill="#f1f5f9", stroke="#64748b", title_color="#334155", tsize=10.0, ssize=8.4)}
  <line x1="220" y1="250" x2="220" y2="222" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="220" y1="182" x2="220" y2="154" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="220" y1="114" x2="220" y2="86" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>

  <rect x="26" y="302" width="388" height="32" rx="6" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="220" y="322" text-anchor="middle" font-size="8.9" fill="#334155">규칙: 크기 &gt; 16 B 또는 미정렬 필드 → MEM · 결합(⊔)은 교환/결합/멱등</text>

  <text x="58" y="138" font-size="8.8" fill="#475569">merge_class(a, b):</text>
  <text x="58" y="153" font-size="8.5" fill="#1d4ed8">INT ⊔ SSE = INT</text>
  <text x="58" y="168" font-size="8.5" fill="#dc2626">x ⊔ MEM = MEM</text>
  <text x="58" y="183" font-size="8.5" fill="#475569">x ⊔ ⊥ = x</text>

  <!-- Right annotations for register reversion -->
  <rect x="304" y="96" width="114" height="90" rx="6" fill="#f0fdf4" stroke="#16a34a" stroke-width="1.0"/>
  <text x="361" y="114" text-anchor="middle" font-size="9.0" font-weight="700" fill="#15803d">레지스터 환원</text>
  <text x="361" y="131" text-anchor="middle" font-size="8.2" fill="#334155">인자 분류 도중</text>
  <text x="361" y="144" text-anchor="middle" font-size="8.2" fill="#334155">GPR/XMM 부족 시</text>
  <text x="361" y="157" text-anchor="middle" font-size="8.2" fill="#334155">전부 메모리 배치 후</text>
  <text x="361" y="170" text-anchor="middle" font-size="8.2" fill="#15803d">다음 인자는 레지스터 재사용</text>

  <!-- Divider -->
  <line x1="440" y1="22" x2="440" y2="336" stroke="#cbd5e1" stroke-width="1.2" stroke-dasharray="4 3"/>

  <!-- Right: Stack frame layout -->
  <text x="678" y="29" text-anchor="middle" font-size="11" font-weight="700" fill="#0f172a">x86-64 스택 프레임 배치 (l_x64_frame.c, 높은 주소 ↑)</text>

  <!-- Stack blocks -->
  <rect x="520" y="44" width="290" height="32" rx="4" fill="#f1f5f9" stroke="#64748b"/>
  <text x="665" y="64" text-anchor="middle" font-size="9.6" font-weight="700" fill="#334155">M_SLOT_ARGS_IN (호출자 전달 스택 인자)</text>
  <text x="512" y="64" text-anchor="end" font-size="8.7" font-family="monospace" fill="#475569">rbp+16</text>

  <rect x="520" y="78" width="290" height="28" rx="4" fill="#fef3c7" stroke="#d97706"/>
  <text x="665" y="96" text-anchor="middle" font-size="9.5" font-weight="700" fill="#92400e">복귀 주소 (call push rip)</text>
  <text x="512" y="96" text-anchor="end" font-size="8.7" font-family="monospace" fill="#475569">rbp+8</text>

  <rect x="520" y="108" width="290" height="28" rx="4" fill="#dbeafe" stroke="#1d4ed8"/>
  <text x="665" y="126" text-anchor="middle" font-size="9.5" font-weight="700" fill="#1e3a8a">저장된 호출자 rbp (CFI: def_cfa rbp, 16)</text>
  <text x="512" y="126" text-anchor="end" font-size="8.7" font-family="monospace" fill="#1d4ed8">rbp →</text>

  <rect x="520" y="138" width="290" height="36" rx="4" fill="#ede9fe" stroke="#7c3aed"/>
  <text x="665" y="155" text-anchor="middle" font-size="9.4" font-weight="700" fill="#4c1d95">callee-saved 저장 영역 (save_area, 16B 정렬)</text>
  <text x="665" y="168" text-anchor="middle" font-size="8.2" fill="#5b21b6">preserve_none 내부 함수는 r12..r15 생략</text>
  <text x="512" y="158" text-anchor="end" font-size="8.5" font-family="monospace" fill="#475569">-save</text>

  <rect x="520" y="176" width="290" height="40" rx="4" fill="#dcfce7" stroke="#16a34a"/>
  <text x="665" y="194" text-anchor="middle" font-size="9.4" font-weight="700" fill="#14532d">로컬 슬롯 · 스필 슬롯 (align ≤ 16)</text>
  <text x="665" y="208" text-anchor="middle" font-size="8.2" fill="#166534">정렬 내림차순 배치 · rbp 음수 오프셋</text>
  <text x="512" y="198" text-anchor="end" font-size="8.5" font-family="monospace" fill="#475569">-below</text>

  <rect x="520" y="218" width="290" height="42" rx="4" fill="#e0f2fe" stroke="#0284c7" stroke-dasharray="4 2"/>
  <text x="665" y="236" text-anchor="middle" font-size="9.4" font-weight="700" fill="#0c4a6e">초과 정렬 슬롯 (align &gt; 16, 최대 4096)</text>
  <text x="665" y="250" text-anchor="middle" font-size="8.2" fill="#0369a1">rsp &amp; -amax 정렬 후 rbx 기준 오프셋 접근</text>
  <text x="512" y="241" text-anchor="end" font-size="8.5" font-family="monospace" fill="#0284c7">rbx →</text>

  <rect x="520" y="262" width="290" height="36" rx="4" fill="#f1f5f9" stroke="#475569"/>
  <text x="665" y="279" text-anchor="middle" font-size="9.4" font-weight="700" fill="#0f172a">M_SLOT_ARGS_OUT (나가는 스택 인자, 16B 정렬)</text>
  <text x="665" y="292" text-anchor="middle" font-size="8.2" fill="#475569">프레임 ≤ 256 KiB · &gt; 4 KiB 시 페이지 프로브</text>
  <text x="512" y="282" text-anchor="end" font-size="8.7" font-family="monospace" fill="#0f172a">rsp →</text>

  <!-- Right side growth arrow -->
  <line x1="830" y1="54" x2="830" y2="288" stroke="#334155" stroke-width="1.5" marker-end="url(#arr)"/>
  <text x="840" y="168" font-size="8.6" fill="#475569">스택 성장</text>
  <text x="840" y="182" font-size="8.6" fill="#475569">(-방향)</text>

  <rect x="460" y="306" width="440" height="28" rx="6" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="680" y="324" text-anchor="middle" font-size="8.8" fill="#334155">호출 직전 불변식: rsp ≡ 0 (mod 16) · 진입 직후 rsp ≡ 8 (mod 16) · 상한 MAX_FRAME = 256 KiB</text>
</svg>'''


# 도해 7: m_live 4-위치 타임라인 & m_scan 차단 창
def svg_liveness_scan() -> str:
    return f'''<svg viewBox="0 0 920 296" width="100%" role="img" aria-label="4-위치 생존 구간 및 선형 스캔 차단 창">
  <rect x="6" y="6" width="908" height="284" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  <text x="24" y="29" font-size="11" font-weight="700" fill="#0f172a">m_live.c 4-위치 모델과 m_scan.c 선형 스캔 차단 창 (슬롯 s당 4개 위치)</text>

  <!-- Slot columns -->
  <rect x="130" y="48" width="144" height="32" rx="4" fill="#dbeafe" stroke="#1d4ed8"/>
  <text x="202" y="68" text-anchor="middle" font-size="9.5" font-weight="700" fill="#1e3a8a">slot 0: args (%a, %b)</text>
  <rect x="278" y="48" width="144" height="32" rx="4" fill="#e0f2fe" stroke="#0284c7"/>
  <text x="350" y="68" text-anchor="middle" font-size="9.5" font-weight="700" fill="#0c4a6e">slot 1: add %c, %a, %b</text>
  <rect x="426" y="48" width="144" height="32" rx="4" fill="#fee2e2" stroke="#dc2626"/>
  <text x="498" y="68" text-anchor="middle" font-size="9.5" font-weight="700" fill="#991b1b">slot 2: call @foo</text>
  <rect x="574" y="48" width="144" height="32" rx="4" fill="#dcfce7" stroke="#16a34a"/>
  <text x="646" y="68" text-anchor="middle" font-size="9.5" font-weight="700" fill="#14532d">slot 3: use %a</text>
  <rect x="722" y="48" width="174" height="32" rx="4" fill="#f1f5f9" stroke="#64748b"/>
  <text x="809" y="68" text-anchor="middle" font-size="9.5" font-weight="700" fill="#334155">slot 4: ret %c</text>

  <!-- Sub-positions labels for slot 2 -->
  <text x="444" y="96" text-anchor="middle" font-size="7.6" fill="#475569">4s+0</text>
  <text x="480" y="96" text-anchor="middle" font-size="7.6" fill="#b91c1c">4s+1</text>
  <text x="516" y="96" text-anchor="middle" font-size="7.6" fill="#b91c1c">4s+2</text>
  <text x="552" y="96" text-anchor="middle" font-size="7.6" fill="#475569">4s+3</text>
  <text x="444" y="106" text-anchor="middle" font-size="7.1" fill="#64748b">EU</text>
  <text x="480" y="106" text-anchor="middle" font-size="7.1" fill="#b91c1c">ED</text>
  <text x="516" y="106" text-anchor="middle" font-size="7.1" fill="#b91c1c">LU</text>
  <text x="552" y="106" text-anchor="middle" font-size="7.1" fill="#64748b">LD</text>

  <!-- Background grid -->
  <rect x="130" y="114" width="766" height="126" fill="#ffffff" stroke="#cbd5e1" rx="5"/>
  <line x1="276" y1="114" x2="276" y2="240" stroke="#e2e8f0" stroke-width="1"/>
  <line x1="424" y1="114" x2="424" y2="240" stroke="#e2e8f0" stroke-width="1"/>
  <line x1="572" y1="114" x2="572" y2="240" stroke="#e2e8f0" stroke-width="1"/>
  <line x1="720" y1="114" x2="720" y2="240" stroke="#e2e8f0" stroke-width="1"/>

  <!-- Clobber window on slot 2 [4s+1, 4s+3) -->
  <rect x="462" y="114" width="74" height="126" fill="#fee2e2" fill-opacity="0.72"/>
  <text x="499" y="128" text-anchor="middle" font-size="8.0" font-weight="700" fill="#991b1b">clobber 창</text>

  <!-- Interval rows -->
  <text x="120" y="152" text-anchor="end" font-size="9.8" font-weight="700" fill="#1e3a8a">%a (crosses call)</text>
  <rect x="236" y="140" width="380" height="17" rx="4" fill="#2563eb"/>
  <text x="426" y="152" text-anchor="middle" font-size="8.2" font-weight="700" fill="#ffffff">callee-saved (rbx/r12..) 또는 스필</text>

  <text x="120" y="182" text-anchor="end" font-size="9.8" font-weight="700" fill="#0f766e">%b (short)</text>
  <rect x="236" y="170" width="74" height="17" rx="4" fill="#0d9488"/>
  <text x="322" y="182" font-size="8.2" fill="#0f766e">caller-saved (rax/rcx..) 가능</text>

  <text x="120" y="212" text-anchor="end" font-size="9.8" font-weight="700" fill="#6d28d9">%c (구멍 포함)</text>
  <rect x="386" y="200" width="38" height="17" rx="4" fill="#7c3aed"/>
  <rect x="460" y="200" width="78" height="17" rx="4" fill="#f3e8ff" stroke="#a855f7" stroke-dasharray="3 2"/>
  <text x="499" y="212" text-anchor="middle" font-size="7.6" font-weight="600" fill="#6b21a8">hole (재사용)</text>
  <rect x="574" y="200" width="186" height="17" rx="4" fill="#7c3aed"/>
  <text x="667" y="212" text-anchor="middle" font-size="8.0" font-weight="700" fill="#ffffff">반열린 구간 합집합 ⋃ [s_i, e_i)</text>

  <!-- Legend / Rules -->
  <rect x="26" y="250" width="870" height="30" rx="6" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="461" y="269" text-anchor="middle" font-size="8.9" fill="#334155">차단 구간: 고정 use [4s, p+1) · 고정 def [p, 4s+4) · clobber [4s+1, 4s+3) · scratch [4s, 4s+4)  |  EU=early use, ED=early def, LU=late use, LD=late def</text>
</svg>'''


# 도해 8: m_moves.c 평행 이동 함수형 그래프 분해
def svg_parallel_moves() -> str:
    return f'''<svg viewBox="0 0 920 264" width="100%" role="img" aria-label="평행 이동 함수형 그래프 분해 및 사이클 해소">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="252" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  <text x="24" y="29" font-size="11" font-weight="700" fill="#0f172a">m_moves.c 평행 이동: 각 dst의 진입 차수가 1인 함수형 그래프 → 트리 + 서로소 사이클 분해</text>

  <!-- Case 1: Acyclic chain -->
  <rect x="22" y="46" width="278" height="196" rx="9" fill="#ffffff" stroke="#16a34a" stroke-width="1.3"/>
  <text x="161" y="68" text-anchor="middle" font-size="10.2" font-weight="700" fill="#15803d">① 비순환 경로 (위상 역순 방출)</text>
  <text x="161" y="84" text-anchor="middle" font-size="8.6" fill="#475569">의존자 없는 dst부터 순서대로 mov</text>
  <circle cx="72" cy="128" r="22" fill="#dcfce7" stroke="#16a34a" stroke-width="1.6"/>
  <text x="72" y="132" text-anchor="middle" font-size="10" font-weight="700" fill="#14532d">r8</text>
  <circle cx="161" cy="128" r="22" fill="#dcfce7" stroke="#16a34a" stroke-width="1.6"/>
  <text x="161" y="132" text-anchor="middle" font-size="10" font-weight="700" fill="#14532d">r9</text>
  <circle cx="250" cy="128" r="22" fill="#dcfce7" stroke="#16a34a" stroke-width="1.6"/>
  <text x="250" y="132" text-anchor="middle" font-size="10" font-weight="700" fill="#14532d">r10</text>
  <line x1="94" y1="128" x2="137" y2="128" stroke="#15803d" stroke-width="1.5" marker-end="url(#arr-teal)"/>
  <line x1="183" y1="128" x2="226" y2="128" stroke="#15803d" stroke-width="1.5" marker-end="url(#arr-teal)"/>
  <rect x="44" y="174" width="234" height="50" rx="6" fill="#f0fdf4" stroke="#86efac"/>
  <text x="161" y="194" text-anchor="middle" font-size="9.0" font-family="monospace" fill="#14532d">1) mov %r9, %r10</text>
  <text x="161" y="211" text-anchor="middle" font-size="9.0" font-family="monospace" fill="#14532d">2) mov %r8, %r9   (원본 보존)</text>

  <!-- Case 2: GPR cycle -> xchg -->
  <rect x="320" y="46" width="280" height="196" rx="9" fill="#ffffff" stroke="#1d4ed8" stroke-width="1.3"/>
  <text x="460" y="68" text-anchor="middle" font-size="10.2" font-weight="700" fill="#1e3a8a">② 정수 레지스터 사이클 (xchg 분해)</text>
  <text x="460" y="84" text-anchor="middle" font-size="8.6" fill="#475569">순환 치환 = k-1개 호환(transposition) 곱</text>
  <circle cx="460" cy="116" r="20" fill="#dbeafe" stroke="#1d4ed8" stroke-width="1.6"/>
  <text x="460" y="120" text-anchor="middle" font-size="9.8" font-weight="700" fill="#1e3a8a">rax</text>
  <circle cx="394" cy="156" r="20" fill="#dbeafe" stroke="#1d4ed8" stroke-width="1.6"/>
  <text x="394" y="160" text-anchor="middle" font-size="9.8" font-weight="700" fill="#1e3a8a">rbx</text>
  <circle cx="526" cy="156" r="20" fill="#dbeafe" stroke="#1d4ed8" stroke-width="1.6"/>
  <text x="526" y="160" text-anchor="middle" font-size="9.8" font-weight="700" fill="#1e3a8a">rcx</text>
  <line x1="442" y1="126" x2="412" y2="145" stroke="#1d4ed8" stroke-width="1.4" marker-end="url(#arr-blue)"/>
  <line x1="414" y1="156" x2="504" y2="156" stroke="#1d4ed8" stroke-width="1.4" marker-end="url(#arr-blue)"/>
  <line x1="508" y1="145" x2="478" y2="126" stroke="#1d4ed8" stroke-width="1.4" marker-end="url(#arr-blue)"/>
  <rect x="342" y="182" width="236" height="44" rx="6" fill="#eff6ff" stroke="#93c5fd"/>
  <text x="460" y="200" text-anchor="middle" font-size="8.9" font-family="monospace" fill="#1e3a8a">xchg %rax, %rbx; xchg %rbx, %rcx</text>
  <text x="460" y="216" text-anchor="middle" font-size="8.3" fill="#3b82f6">임시 슬롯 불필요 · 플래그 보존</text>

  <!-- Case 3: Float/Mem cycle -> park -->
  <rect x="620" y="46" width="278" height="196" rx="9" fill="#ffffff" stroke="#b45309" stroke-width="1.3"/>
  <text x="759" y="68" text-anchor="middle" font-size="10.2" font-weight="700" fill="#92400e">③ 부동·메모리 사이클 (park 절단)</text>
  <text x="759" y="84" text-anchor="middle" font-size="8.6" fill="#475569">슬롯↔슬롯은 scratch(%r11) 경유</text>
  <circle cx="696" cy="130" r="22" fill="#fef3c7" stroke="#d97706" stroke-width="1.6"/>
  <text x="696" y="134" text-anchor="middle" font-size="9.4" font-weight="700" fill="#92400e">xmm0</text>
  <circle cx="822" cy="130" r="22" fill="#fef3c7" stroke="#d97706" stroke-width="1.6"/>
  <text x="822" y="134" text-anchor="middle" font-size="9.4" font-weight="700" fill="#92400e">slot</text>
  <path d="M 716 118 Q 759 94 802 118" fill="none" stroke="#b45309" stroke-width="1.4" marker-end="url(#arr-amber)"/>
  <path d="M 802 142 Q 759 166 716 142" fill="none" stroke="#b45309" stroke-width="1.4" marker-end="url(#arr-amber)"/>
  <rect x="642" y="176" width="234" height="50" rx="6" fill="#fffbeb" stroke="#fcd34d"/>
  <text x="759" y="195" text-anchor="middle" font-size="8.6" font-family="monospace" fill="#78350f">1) park ← xmm0   2) xmm0 ← slot</text>
  <text x="759" y="212" text-anchor="middle" font-size="8.6" font-family="monospace" fill="#78350f">3) slot ← park   (사이클 완전 해소)</text>
</svg>'''


# 도해 9: 최적화 파이프라인, aegraph + 고정점, preserve_none 전파
def svg_opt_architecture(d: dict) -> str:
    n_reg = len(d["registered_passes"])
    ae_col = "#dcfce7" if d["has_aegraph"] else "#f3e8ff"
    ae_str = "#16a34a" if d["has_aegraph"] else "#7c3aed"
    ae_lbl = "구현됨" if d["has_aegraph"] else "설계 확정 (S3 예정)"
    mem_col = "#dcfce7" if d["has_mem_pass"] else "#f3e8ff"
    mem_str = "#16a34a" if d["has_mem_pass"] else "#7c3aed"
    mem_lbl = "구현됨" if d["has_mem_pass"] else "설계 확정 (S3 예정)"
    return f'''<svg viewBox="0 0 920 342" width="100%" role="img" aria-label="최적화 파이프라인 및 aegraph 고정점 구조">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="330" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>

  <!-- Left: g_pass fixed-point engine -->
  <rect x="20" y="20" width="548" height="232" rx="10" fill="#ffffff" stroke="#7c3aed" stroke-width="1.5"/>
  <text x="38" y="42" font-size="11.0" font-weight="700" fill="#4c1d95">g_pass 고정점 파이프라인 (구현됨 · 등록 패스 {n_reg}개 · max_rounds={d['max_rounds']})</text>
  <text x="38" y="57" font-size="8.8" fill="#64748b">패스 순서에 따른 누락(Phase-Ordering)을 고정점 반복 + 매 변경 후 g_verify로 차단</text>

  {box(38, 76, 152, 82, "aegraph 통합 코어", f"상태: {ae_lbl}", sub2="해시 동치·규칙·범위 정교화", fill=ae_col, stroke=ae_str, title_color="#3b0764", tsize=10.0, ssize=8.4, dash=("" if d["has_aegraph"] else "5 3"))}
  {box(232, 76, 158, 82, "메모리 · 슬롯 정리", f"상태: {mem_lbl}", sub2="mem2reg · DSE · 읽기 줄이기", fill=mem_col, stroke=mem_str, title_color="#3b0764", tsize=10.0, ssize=8.4, dash=("" if d["has_mem_pass"] else "5 3"))}
  {box(428, 76, 122, 40, "inline", "위 둘이 멈춘 판에만", fill="#dcfce7", stroke="#16a34a", title_color="#3b0764", tsize=9.6, ssize=8.0)}
  {box(428, 122, 122, 36, "g_verify", "바꿀 때마다", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.6, ssize=8.0)}

  <line x1="190" y1="106" x2="230" y2="106" stroke="#6d28d9" stroke-width="1.5" marker-end="url(#arr-purple)"/>
  <line x1="230" y1="132" x2="192" y2="132" stroke="#6d28d9" stroke-width="1.5" marker-end="url(#arr-purple)"/>
  <line x1="390" y1="140" x2="426" y2="140" stroke="#d97706" stroke-width="1.5" marker-end="url(#arr-amber)"/>

  <!-- Fixed point loop feedback -->
  <path d="M 489 158 L 489 194 L 114 194 L 114 160" fill="none" stroke="#6d28d9" stroke-width="1.5" stroke-dasharray="5 3" marker-end="url(#arr-purple)"/>
  <rect x="200" y="182" width="212" height="24" rx="12" fill="#f5f3ff" stroke="#7c3aed"/>
  <text x="306" y="198" text-anchor="middle" font-size="8.7" font-weight="700" fill="#4c1d95">changed == true → 다음 라운드 재진입</text>

  <rect x="38" y="216" width="512" height="26" rx="5" fill="#f8fafc" stroke="#cbd5e1"/>
  <text x="294" y="233" text-anchor="middle" font-size="8.6" fill="#334155">멱등성 계약: opt(opt(M)) == opt(M)  |  CLI: -O1(기본) · -O0 · --no-pass NAME · lowend opt</text>

  <!-- Right: preserve_none calling convention -->
  <rect x="584" y="20" width="316" height="232" rx="10" fill="#ffffff" stroke="#0284c7" stroke-width="1.5"/>
  <text x="742" y="42" text-anchor="middle" font-size="10.8" font-weight="700" fill="#0c4a6e">preserve_none 내부 규약 (구현됨)</text>
  <text x="742" y="57" text-anchor="middle" font-size="8.6" fill="#475569">선택 플래그: --preserve-none (꼬리 부름용)</text>

  {box(602, 74, 134, 52, "export / cabi", "SysV 경계 보호", sub2="r12..r15 저장 유지", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=9.6, ssize=8.2)}
  {box(752, 74, 132, 52, "symaddr 대상", "간접 부름(calli)", sub2="PN 자동 제외", fill="#fee2e2", stroke="#dc2626", title_color="#991b1b", tsize=9.6, ssize=8.2)}
  {box(602, 146, 282, 56, "내부 함수 (l_out.pn[s] == true)", f"정수 인자 {d['pn_arg_count']}개 레지스터 (rdi..r9, r12..r15)", sub2="CALL_PN clobbers로 경계 호출자 자동 저장", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=9.6, ssize=8.1)}

  <line x1="669" y1="126" x2="669" y2="144" stroke="#d97706" stroke-width="1.4" marker-end="url(#arr-amber)"/>
  <text x="698" y="139" font-size="7.7" font-weight="700" fill="#b45309">tailcall→PN 금지</text>

  <rect x="602" y="216" width="282" height="26" rx="5" fill="#f0f9ff" stroke="#7dd3fc"/>
  <text x="743" y="233" text-anchor="middle" font-size="8.4" fill="#0c4a6e">단일 진실원 l_out.pn[]을 lower · frame · test 공유</text>

  <!-- Bottom: roadmap bar -->
  <rect x="20" y="268" width="880" height="54" rx="8" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="38" y="286" font-size="9.5" font-weight="700" fill="#334155">최적화 도입 로드맵 (단계별 검증: g_run 동일 + Z3 UNSAT + 멱등성 + 변이 3종 이상 + 벤치마크)</text>
  {box(38, 294, 152, 22, "S1 벤치·Z3 TV (완료)", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=8.6, rx=4)}
  {box(200, 294, 168, 22, "S2 g_pass·CLI·PN (완료)", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=8.6, rx=4)}
  {box(378, 294, 178, 22, "S3 aegraph+mem (완료)", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=8.6, rx=4)}
  {box(566, 294, 156, 22, "S4 선형스캔 품질 (완료)", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=8.6, rx=4)}
  {box(732, 294, 154, 22, "S5 선택·배치·인라인 (완료)", "", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=8.6, rx=4)}
</svg>'''


# 도해 10: 4중 독립 신뢰 사슬
def svg_verification_chain(d: dict) -> str:
    return f'''<svg viewBox="0 0 920 264" width="100%" role="img" aria-label="4중 독립 신뢰 사슬">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="252" rx="12" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>
  <text x="24" y="29" font-size="11" font-weight="700" fill="#0f172a">4중 독립 검증·신뢰 사슬 (내부 버그가 자기 검사를 통과하지 못하도록 계층 분리)</text>

  {box(24, 54, 198, 128, "① 내장 구조 검증기", "컴파일 경로 상시 강제", sub2=f"g_verify ({len(d['g_vrules'])}) · m_verify ({len(d['m_vrules'])})", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=10.5, ssize=8.8)}
  <text x="123" y="169" text-anchor="middle" font-size="8.4" font-weight="700" fill="#b45309">+ m_check ({len(d['m_crules'])}규칙 독립 추상해석)</text>

  {box(248, 54, 204, 128, "② Z3 SMT 번역 검증", "tests/gir_tv.py (외부 분리)", sub2=f"규칙 {d['tv_proofs']}증명 (i1..i128 전 폭)", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10.5, ssize=8.8)}
  <text x="350" y="169" text-anchor="middle" font-size="8.4" font-weight="700" fill="#5b21b6">UNSAT = 증명 / SAT = 반례</text>

  {box(478, 54, 204, 128, "③ 3-way 차등 오라클", "g_run ≡ m_sim ≡ x86-64 CPU", sub2="GNU/LLVM 어셈블러·링커 4조합", fill="#ecfeff", stroke="#0891b2", title_color="#155e75", tsize=10.5, ssize=8.8)}
  <text x="580" y="169" text-anchor="middle" font-size="8.4" font-weight="700" fill="#0e7490">퍼저 g_gen + mini 40개 프로그램</text>

  {box(708, 54, 188, 128, "④ 변이 시험 (Mutants)", "tests/mutants.sh", sub2=f"총 {d['mut_total']}개 의도적 결함", fill="#fff1f2", stroke="#be123c", title_color="#881337", tsize=10.5, ssize=8.8)}
  <text x="802" y="169" text-anchor="middle" font-size="8.4" font-weight="700" fill="#9f1239">검사가 실제로 실패하는지 검증</text>

  <line x1="222" y1="118" x2="246" y2="118" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="452" y1="118" x2="476" y2="118" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>
  <line x1="682" y1="118" x2="706" y2="118" stroke="#334155" stroke-width="1.6" marker-end="url(#arr)"/>

  <!-- Guarantee footer -->
  <rect x="24" y="200" width="872" height="44" rx="7" fill="#ffffff" stroke="#cbd5e1"/>
  <text x="460" y="218" text-anchor="middle" font-size="9.3" font-weight="700" fill="#0f172a">신뢰 경계 원칙</text>
  <text x="460" y="234" text-anchor="middle" font-size="8.6" fill="#475569">Z3 검증기는 liblowend.a에 절대 링크하지 않음 · drop: 증명서 없이 트랩 검사 제거 금지 · 모든 신규 패스는 4개 계층을 통과해야 통합</text>
</svg>'''


# ---------------------------------------------------------------------------
# 4. HTML 문서 조립
# ---------------------------------------------------------------------------

def halo(t: str) -> str:
    return f'<g style="paint-order:stroke" stroke="#f3f8ff" stroke-width="3" stroke-linejoin="round">{t}</g>'


def arrow(x1, y1, x2, y2, col="#334155", mk="arr", w=1.5, dash="") -> str:
    da = f' stroke-dasharray="{dash}"' if dash else ""
    return f'<line x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}" stroke="{col}" stroke-width="{w}"{da} marker-end="url(#{mk})"/>'


def label(x, y, s, size=8.8, col="#475569", anchor="middle", weight="400") -> str:
    return f'<text x="{x}" y="{y}" text-anchor="{anchor}" font-size="{size}" font-weight="{weight}" fill="{col}">{esc(s)}</text>'


def code_lines(x, y, lines, size=7.6, step=10.4, col="#0f172a", hot=()) -> str:
    """한 줄씩 찍은 코드. hot에 든 줄 번호는 굵게 강조한다."""
    out = []
    for i, ln in enumerate(lines):
        st = ' font-weight="700" fill="#b91c1c"' if i in hot else f' fill="{col}"'
        out.append(f'<text x="{x}" y="{y + i * step:.1f}" font-size="{size}" xml:space="preserve" '
                   f'style="font-family:\'D2Coding\',\'DejaVu Sans Mono\',monospace;white-space:pre"{st}>{esc(ln)}</text>')
    return "".join(out)


# 도해 11: 번역 절차 (검문소와 거부 경로)
def svg_translation_steps(d: dict) -> str:
    blue, green, amber, sky, gray = (("#dbeafe", "#1d4ed8", "#1e3a8a"), ("#dcfce7", "#16a34a", "#14532d"),
        ("#fef3c7", "#d97706", "#92400e"), ("#e0f2fe", "#0284c7", "#0c4a6e"), ("#f1f5f9", "#475569", "#0f172a"))
    def b(x, y, w, t, s, s2, c, h=52):
        return box(x, y, w, h, t, s, fill=c[0], stroke=c[1], title_color=c[2], tsize=10.2, ssize=8.2, sub2=s2)
    n = lambda x, y, k: (f'<circle cx="{x}" cy="{y}" r="8" fill="#1e3a8a"/>' + label(x, y + 3.2, str(k), 8.8, "#ffffff", weight="700"))
    passes = " → ".join(p for p, _ in d["registered_passes"])
    return f"""<svg viewBox="0 0 920 486" width="100%" role="img" aria-label="lowend build의 번역 절차">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="474" rx="12" fill="#f8fafc" stroke="#cbd5e1"/>

  <rect x="18" y="18" width="884" height="98" rx="9" fill="#ffffff" stroke="#93c5fd"/>
  {label(32, 35, "모듈 전체에 한 번 — G-IR", 9.6, "#1e3a8a", "start", "700")}
  {b(38, 48, 150, "읽기 g_parse", "글 → 모듈", "오류는 줄:칸으로 모두 보고", blue)}
  {b(226, 48, 150, "검사 g_verify", f"규칙 {len(d['g_vrules'])}개", "하나라도 어기면 멈춤", amber)}
  {b(414, 48, 250, "최적화 g_pass", passes, "바뀐 것이 없을 때까지 · 바꿀 때마다 g_verify", blue)}
  {b(702, 48, 184, "진입 함수 g_entry", "build만: 인자를 읽어 @F를 부름", "더한 뒤 다시 g_verify", blue)}
  {arrow(188, 74, 224, 74)}{arrow(376, 74, 412, 74)}{arrow(664, 74, 700, 74)}
  {n(38, 48, 1)}{n(226, 48, 2)}{n(414, 48, 3)}{n(702, 48, 4)}

  <path d="M 794 100 L 794 128 L 113 128 L 113 158" fill="none" stroke="#334155" stroke-width="1.5" marker-end="url(#arr)"/>
  {label(460, 124, "쓰이지 않는 함수는 여기서 빠진다 (export와 진입 함수에서 닿는 것만)", 8.4, "#475569")}

  <rect x="18" y="136" width="884" height="184" rx="9" fill="#ffffff" stroke="#7dd3fc"/>
  {label(886, 152, "함수마다 되풀이 — M-IR", 9.6, "#0c4a6e", "end", "700")}
  {b(38, 160, 150, "하강 l_x64", "영역 → 블록 · 명령 고르기", "가상 레지스터를 씀", sky)}
  {b(226, 160, 150, "검사 m_verify", f"규칙 {len(d['m_vrules'])}개", "내린 코드의 꼴", amber)}
  {b(414, 160, 150, "수명 m_live", "값이 살아 있는 구간", "고정점 계산", green)}
  {b(602, 160, 150, "배정 m_scan", "가상 → 실제 레지스터", "모자라면 스택 칸", green)}
  {b(602, 252, 150, "검사 m_check", f"규칙 {len(d['m_crules'])}개 · 배정기와 별개", "값이 제자리에 있는가", amber)}
  {b(414, 252, 150, "틀 l_x64_frame", "스택 칸의 실제 주소", "진입 · 정리 코드", sky)}
  {b(226, 252, 150, "배치 l_layout", "블록 순서 · 분기 뒤집기", "-O1에서만", sky)}
  {b(38, 252, 150, "글 l_asm", "AT&T 문법의 .s", "같은 입력 → 같은 바이트", sky)}
  {arrow(188, 186, 224, 186)}{arrow(376, 186, 412, 186)}{arrow(564, 186, 600, 186)}
  {arrow(677, 212, 677, 250)}{arrow(602, 278, 566, 278)}{arrow(414, 278, 378, 278)}{arrow(226, 278, 190, 278)}
  {n(38, 160, 5)}{n(226, 160, 6)}{n(414, 160, 7)}{n(602, 160, 8)}{n(602, 252, 9)}{n(414, 252, 10)}{n(226, 252, 11)}{n(38, 252, 12)}
  {label(768, 270, "배정이 틀리면", 8.6, "#92400e", "start", "700")}
  {label(768, 283, "글을 내지 않고 멈춘다.", 8.4, "#92400e", "start")}
  {label(768, 296, "검사 없이는 어떤 배정도", 8.4, "#92400e", "start")}
  {label(768, 309, "글이 되지 못한다.", 8.4, "#92400e", "start")}

  {arrow(113, 304, 113, 348)}
  <rect x="18" y="330" width="884" height="84" rx="9" fill="none" stroke="#94a3b8"/>
  {label(886, 346, "바깥 도구 (build만)", 9.6, "#0f172a", "end", "700")}
  {b(38, 350, 150, "어셈블러", "as 또는 llvm-mc", ".s → .o", gray)}
  {b(226, 350, 150, "링커", "ld 또는 ld.lld", ".o + 바닥(src/rt) + libc", gray)}
  {b(414, 350, 150, "실행 파일", "위치 독립(PIE)", "답은 lowend run과 같다", green)}
  {arrow(188, 376, 224, 376)}{arrow(376, 376, 412, 376)}
  {n(38, 350, 13)}{n(226, 350, 14)}
  {label(584, 372, "lowend asm은 12에서 끝나고,", 8.6, "#475569", "start")}
  {label(584, 385, "lowend opt는 3에서, lowend check는 2에서 끝난다.", 8.6, "#475569", "start")}

  <rect x="18" y="424" width="884" height="46" rx="8" fill="#fef2f2" stroke="#dc2626" stroke-dasharray="5 3"/>
  {label(34, 442, "멈추는 법", 9.4, "#991b1b", "start", "700")}
  {label(96, 442, "입력의 잘못과 아직 못 내리는 꼴은 «파일: @함수: 까닭»을 적고 1로 끝난다. 쓰는 법이 틀리면 2, 바깥 도구가 없거나 실패하면 4.", 8.6, "#7f1d1d", "start")}
  {label(96, 457, "2번 검사를 지난 모듈이 뒤의 검사(3 · 6 · 9)에서 걸리면 lowend의 결함이다. 그때도 틀린 코드를 내지 않고 그렇게 말하며 멈춘다.", 8.6, "#7f1d1d", "start")}
</svg>"""


# 도해 12: 함수 하나가 실제로 바뀌는 모습 (tests/golden/walk.*)
def svg_walk(d: dict) -> str:
    w = d["walk"]
    def panel(x, y, wd, h, t, s, c):
        return (f'<rect x="{x}" y="{y}" width="{wd}" height="{h}" rx="8" fill="#ffffff" stroke="{c}" stroke-width="1.4"/>'
                f'{label(x + 12, y + 17, t, 10, c, "start", "700")}{label(x + 12, y + 30, s, 8.2, "#64748b", "start")}')
    hot = lambda ls, keys: {i for i, l in enumerate(ls) if any(k in l for k in keys)}
    a, o, s = w["src"], w["opt"], w["asm"]
    return f"""<svg viewBox="0 0 920 372" width="100%" role="img" aria-label="제곱의 합 함수가 거치는 모습">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="360" rx="12" fill="#f8fafc" stroke="#cbd5e1"/>
  {panel(18, 18, 312, 338, "① 앞단이 준 G-IR", "작은 함수 @square를 반복문에서 부른다", "#1d4ed8")}
  {code_lines(30, 62, a, hot=hot(a, ("mul ", "call @")))}
  {panel(352, 18, 306, 338, "② -O1 최적화 뒤의 G-IR", "부름이 사라지고, 8 곱하기는 왼쪽으로 3칸 밀기가 된다", "#6d28d9")}
  {code_lines(364, 62, o, hot=hot(o, ("shl ", "mul ")))}
  {panel(680, 18, 222, 338, "③ x86-64 어셈블리", "지시어를 뺀 명령만", "#0f766e")}
  {code_lines(692, 62, s, size=8.2, step=10.9, hot=hot(s, ("(%rdi", "imul", "jl ")))}
  {arrow(331, 190, 350, 190)}{arrow(659, 190, 678, 190)}
  {label(692, 304, "주소 계산(밀기 · 더하기)은", 8.4, "#475569", "start")}
  {label(692, 316, "(%rdi,%rax,8) 하나로 접혔고,", 8.4, "#475569", "start")}
  {label(692, 328, "검사가 몸 뒤로 가서", 8.4, "#475569", "start")}
  {label(692, 340, "한 바퀴에 분기가 하나다.", 8.4, "#475569", "start")}
</svg>"""


# 도해 13: 앞단(Lowent)과 lowend의 경계
def svg_frontend_boundary(d: dict) -> str:
    return f"""<svg viewBox="0 0 920 424" width="100%" role="img" aria-label="Lowent와 lowend의 상호작용">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="412" rx="12" fill="#f8fafc" stroke="#cbd5e1"/>

  <rect x="18" y="18" width="270" height="312" rx="9" fill="#ffffff" stroke="#7c3aed" stroke-width="1.5"/>
  {label(153, 37, "앞단: Lowent 컴파일러", 11, "#4c1d95", weight="700")}
  {label(153, 51, "언어를 아는 쪽", 8.8, "#64748b")}
  {box(34, 62, 238, 40, "언어의 뜻", "문법 · 타입 · 소유권 · 오류 메시지", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10, ssize=8.4)}
  {box(34, 114, 238, 40, "언어의 값을 G-IR 값으로", "슬라이스 = 주소 + 길이, 레코드 = slot", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10, ssize=8.4)}
  {box(34, 166, 238, 40, "언어의 검사를 trapif로", "경계 · 넘침 · 부름 깊이 · 스택 예산", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10, ssize=8.4)}
  {box(34, 218, 238, 40, "트랩 표", "부호 · 글 · 종료 값을 앞단이 정한다", fill="#ede9fe", stroke="#7c3aed", title_color="#4c1d95", tsize=10, ssize=8.4)}
  {box(34, 276, 238, 40, "Lowent 런타임", "_start · __lw_trap · 언어의 도우미 함수", fill="#fce7f3", stroke="#be185d", title_color="#831843", tsize=10, ssize=8.4)}

  <line x1="460" y1="18" x2="460" y2="330" stroke="#dc2626" stroke-width="1.6" stroke-dasharray="7 4"/>
  <rect x="380" y="14" width="160" height="20" rx="10" fill="#fef2f2" stroke="#dc2626"/>
  {label(460, 28, "경계: 오른쪽은 언어를 모른다", 8.6, "#991b1b", weight="700")}

  <rect x="632" y="18" width="270" height="312" rx="9" fill="#ffffff" stroke="#0284c7" stroke-width="1.5"/>
  {label(767, 37, "뒤끝: lowend", 11, "#0c4a6e", weight="700")}
  {label(767, 51, "기계를 아는 쪽", 8.8, "#64748b")}
  {box(648, 62, 238, 40, "g_parse · g_verify", "받은 것을 믿지 않고 모두 검사", fill="#fef3c7", stroke="#d97706", title_color="#92400e", tsize=10, ssize=8.4)}
  {box(648, 114, 238, 40, "g_run", "같은 모듈을 해석해 기준 답을 낸다", fill="#dcfce7", stroke="#16a34a", title_color="#14532d", tsize=10, ssize=8.4)}
  {box(648, 166, 238, 40, "g_pass · l_x64 · m_scan", "최적화 · 명령 고르기 · 배정", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10, ssize=8.4)}
  {box(648, 218, 238, 40, "l_asm", "트랩 기록을 읽기 전용 자료로 적는다", fill="#e0f2fe", stroke="#0284c7", title_color="#0c4a6e", tsize=10, ssize=8.4)}
  {box(648, 276, 238, 40, "o_tool", "런타임의 .o를 함께 링크한다", fill="#f1f5f9", stroke="#475569", tsize=10, ssize=8.4)}

  {arrow(290, 82, 630, 82, "#1d4ed8", "arr-blue")}{label(374, 76, "G-IR 모듈: .gir 글", 9, "#1d4ed8", weight="700")}
  {arrow(630, 108, 290, 108, "#b91c1c", "arr-red")}{label(550, 102, "거절: 줄:칸과 까닭", 9, "#b91c1c", weight="700")}
  {arrow(630, 134, 290, 134, "#0f766e", "arr-teal")}{label(550, 128, "기준 답 (lowend run)", 9, "#0f766e", weight="700")}
  {arrow(290, 186, 630, 186, "#1d4ed8", "arr-blue")}{label(374, 180, "export · cabi · byval · sret", 9, "#1d4ed8", weight="700")}
  {arrow(630, 212, 290, 212, "#0f766e", "arr-teal")}{label(550, 206, ".s 글 또는 실행 파일", 9, "#0f766e", weight="700")}
  {arrow(630, 246, 290, 246, "#b45309", "arr-amber", dash="5 3")}{label(550, 240, "실행 중: __lw_trap(기록)", 9, "#b45309", weight="700")}
  {arrow(290, 296, 630, 296, "#1d4ed8", "arr-blue")}{label(374, 290, "런타임 .o", 9, "#1d4ed8", weight="700")}

  <rect x="18" y="342" width="884" height="66" rx="8" fill="#ffffff" stroke="#94a3b8"/>
  {label(34, 359, "지금", 9.4, "#166534", "start", "700")}
  {label(76, 359, "오가는 것은 .gir 글과 lowend 명령이다. 이 경계는 Lowent가 아닌 시험용 앞단(tests/mini/)과 무작위 생성기가 늘 지나다니며 지킨다.", 8.7, "#334155", "start")}
  {label(34, 378, "예정", 9.4, "#5b21b6", "start", "700")}
  {label(76, 378, "Lowent의 실제 연결, Lowent의 다른 실행 방식들과 답을 맞대는 시험.", 8.7, "#334155", "start")}
  {label(34, 397, "약속", 9.4, "#92400e", "start", "700")}
  {label(76, 397, "검사를 넣는 것은 앞단의 몫이고, 넣은 검사를 근거 없이 지우지 않는 것은 뒤끝의 몫이다.", 8.7, "#334155", "start")}
</svg>"""


# 도해 14: 어셈블러 · 링커 · 로더 · 런타임과의 순서도
def svg_toolchain_sequence(d: dict) -> str:
    xs = {"lw": 90, "as": 262, "ld": 420, "os": 578, "rt": 720, "fn": 850}
    heads = [("lw", "lowend (o_tool)", "#e0f2fe", "#0284c7", 132), ("as", "어셈블러", "#f1f5f9", "#475569", 124), ("ld", "링커", "#f1f5f9", "#475569", 124),
             ("os", "커널 · ld.so · libc", "#fef3c7", "#d97706", 132), ("rt", "런타임 .o", "#fce7f3", "#be185d", 112), ("fn", "lowend의 코드", "#dcfce7", "#16a34a", 100)]
    top = "".join(box(xs[k] - w / 2, 18, w, 30, t, fill=f, stroke=st, tsize=10) +
                  f'<line x1="{xs[k]}" y1="48" x2="{xs[k]}" y2="{252 if k in ('lw', 'as', 'ld') else 428}" stroke="{st}" stroke-width="1" stroke-dasharray="3 4"/>' for k, t, f, st, w in heads)
    def msg(y, a, b, s, s2="", col="#334155", mk="arr", dash=""):
        x1, x2 = xs[a], xs[b]
        mid = (x1 + x2) / 2
        t = label(mid, y - 5, s, 8.7, "#0f172a", weight="700") + (label(mid, y + 11, s2, 7.9, "#475569") if s2 else "")
        return arrow(x1 + (4 if x2 > x1 else -4), y, x2 + (-4 if x2 > x1 else 4), y, col, mk, dash=dash) + halo(t)
    def note(k, y, s, w):
        return (f'<rect x="{xs[k] - w / 2}" y="{y}" width="{w}" height="17" rx="4" fill="#ffffff" stroke="#94a3b8"/>' + label(xs[k], y + 11.8, s, 7.9, "#334155"))
    return f"""<svg viewBox="0 0 920 498" width="100%" role="img" aria-label="lowend와 어셈블러, 링커, 로더, 런타임의 상호작용">
  {svg_defs()}
  <rect x="6" y="6" width="908" height="486" rx="12" fill="#f8fafc" stroke="#cbd5e1"/>
  <rect x="14" y="54" width="892" height="200" rx="8" fill="#eff6ff" opacity="0.55"/>
  <rect x="14" y="260" width="892" height="168" rx="8" fill="#f0fdf4" opacity="0.6"/>
  {top}
  {label(898, 69, "만들 때", 9.4, "#1e3a8a", "end", "700")}{label(898, 271, "돌릴 때", 9.4, "#14532d", "end", "700")}

  {msg(80, "lw", "as", "--version", "이름이 아니라 답으로 종류를 안다")}
  {msg(108, "lw", "ld", "--version")}
  {note("lw", 118, "EXE.lw.s를 쓴다", 104)}
  {msg(154, "lw", "as", "EXE.lw.s", "--64  또는  -triple=x86_64-linux-gnu")}
  {msg(184, "as", "lw", "EXE.lw.o (기호 · 재배치)", col="#0f766e", mk="arr-teal")}
  {msg(211, "lw", "ld", "EXE.lw.o + 런타임 .o + libc.so.6", "-pie  -z noexecstack  --dynamic-linker")}
  {msg(243, "ld", "lw", "실행 파일 EXE (임시 .s · .o는 지운다)", col="#0f766e", mk="arr-teal")}

  {msg(286, "os", "rt", "_start", "주소를 정하고 이어 줌")}
  {msg(316, "rt", "os", "__libc_start_main")}
  {msg(340, "os", "rt", "main")}
  {msg(364, "rt", "fn", "__lw_entry(in, out)", "인자를 16바이트씩")}
  {msg(392, "fn", "rt", "결과", col="#0f766e", mk="arr-teal")}
  {msg(418, "fn", "rt", "__lw_trap(기록)", col="#b91c1c", mk="arr-red", dash="5 3")}
  {label(562, 414, "글을 stderr에 쓰고 종료 값으로 끝난다", 8.2, "#991b1b", "end")}
  {label(300, 292, "돌릴 때 lowend는 없다. 남은 것은", 8.6, "#475569")}
  {label(300, 305, "실행 파일 속의 코드와 약속뿐이다.", 8.6, "#475569")}
  {label(300, 334, "memcpy · memset도 libc가 준다:", 8.6, "#475569")}
  {label(300, 347, "코드는 이름만 부르고 링커가 잇는다.", 8.6, "#475569")}
  {label(300, 369, "--libc none이면 libc도 ld.so도 없다. _start가 곧장", 8.6, "#92400e")}
  {label(300, 382, "main을 부르고, __lw_syscall이 커널을 부른다", 8.6, "#92400e")}
  {label(300, 395, "(윈도우에서는 kernel32.dll의 이름들을).", 8.6, "#92400e")}

  {label(28, 448, "약속 네 가지", 9.4, "#334155", "start", "700")}
  {label(112, 448, "① 두 어셈블러가 똑같이 읽는 글만 쓴다.  ② 도구는 셸 없이, 환경 변수는 LC_ALL=C 하나만 주고 부른다.", 8.5, "#334155", "start")}
  {label(112, 463, "③ 도구의 판을 실행 파일과 함께 알린다.  ④ 실패하면 도구가 한 말을 그대로 보이고 4로 끝나며, 임시 파일을 남겨 살펴보게 한다.", 8.5, "#334155", "start")}
  {label(112, 478, "어셈블러 둘 × 링커 둘, 네 짝 모두에서 같은 답이 나오는지 시험한다.", 8.5, "#334155", "start")}
</svg>"""


def render_html(d: dict) -> str:
    n_gop = len(d["g_ops"])
    n_gv = len(d["g_vrules"])
    n_mv = len(d["m_vrules"])
    n_mc = len(d["m_crules"])
    n_rules_all = n_gv + n_mv + n_mc
    n_top = len(d["t_ops"])
    n_mod = len(d["modules"])
    n_reg = len(d["registered_passes"])

    # Module inventory table rows
    mod_rows = []
    for m in d["modules"]:
        mod_rows.append(
            f"<tr><td><code>{esc(m.rel)}</code></td>"
            f"<td><span class='badge'>{esc(m.layer)}</span></td>"
            f"<td class='num'>{m.lines:,}</td>"
            f"<td>{fmt_inline_code(m.role)}</td></tr>"
        )

    # G-IR op category rows
    g_cat_rows = []
    for cname, ops in d["g_cat_ops"].items():
        names = ", ".join(f"<code>{esc(o.name)}</code>" for o in ops)
        g_cat_rows.append(
            f"<tr><td><strong>{esc(cname)}</strong></td><td class='num'>{len(ops)}</td><td>{names}</td></tr>"
        )

    # x86-64 op category rows
    t_cat_rows = []
    for label, cnt, sample in d["t_cat_counts"]:
        t_cat_rows.append(
            f"<tr><td><strong>{esc(label)}</strong></td><td class='num'>{cnt}</td><td><code>{esc(sample)}</code></td></tr>"
        )

    # Optimization component status table
    opt_items = [
        ("g_pass 고정점 파이프라인", d["has_g_pass"], f"`src/g_pass.{{h,c}}` — 상한 {d['max_rounds']}라운드, 매 변경 후 `g_verify`, `--no-pass` 지원"),
        ("lowend 최적화 CLI", "-O0" in " ".join(d["cli_lines"]), "`opt`, `asm`/`build`의 `-O1`(기본)/`-O0`/`--no-pass`/`--drops`"),
        ("preserve_none 내부 규약", d["has_pn"] and d["has_pn_clob"], f"정수 인자 {d['pn_arg_count']}개 레지스터, `l_out.pn` 단일 진실원, `symaddr`·꼬리부름 전파"),
        ("Z3 SMT 번역·증명서 검증기", d["has_gir_tv"], f"`tests/gir_tv.py` — 규칙 증명 {d['tv_proofs']}건(`i1..i128`), `verify`/`check-certs`"),
        ("aegraph 통합 순수 최적화", d["has_aegraph"], "RVSDG 영역 뼈대 + 순수 마디 합동 폐포·탐욕적 규칙·범위 정교화"),
        ("한 값만 받는 인자·결과 치우기(merge)", "g_pass_merge" in read_text(ROOT / "src/g_pass.c"), "바뀌지 않는 되풀이 인자, 모든 길이 같은 값을 내는 영역의 결과, 아무도 쓰지 않는 것을 지움. 상태 토큰은 건드리지 않음"),
        ("메모리/슬롯 정리(mem2reg·zfill·DSE)", d["has_mem_pass"], "`aegraph`와 고정점 반복 + 모양 회귀 시험(`opt(opt(M))=opt(M)`)"),
        ("아는 값 다시 읽지 않기(loads)", "g_pass_loads" in read_text(ROOT / "src/g_pass.c"), "이미 읽거나 쓴 자리의 읽기를 그 값으로 — 사이의 쓰기가 닿을 수 있는지는 `2^64` 바퀴 위의 거리와 슬롯의 노출로 판정, 갈래의 뒤와 반복의 앞에서 지움. `disjoint A B`로 서로 닿지 않는다고 적힌 `class`의 쓰기는 지우지 않음(거짓이면 `g_run`이 멈춤)"),
        ("상수로 나누기(divc)", "g_pass_div" in read_text(ROOT / "src/g_pass.c"), "나누는 수가 상수(0과 `-1` 제외)인 `div`·`rem`을 곱셈의 윗자리와 밀기로. `i128`은 2의 거듭제곱만. 멈출 수 없으므로 두 검사도 함께 사라짐"),
        ("답을 아는 물음 건너뛰기(skip)", "g_pass_skip" in read_text(ROOT / "src/g_pass.c"), "영역을 나가는 길마다 지나온 `if`의 답과 내주는 상수를 모아, 다음 `if`의 답이 정해지면 그 뒤로 바로 감. 부호 있는 견줌과 없는 견줌을 구간으로 함께 셈. 트랩·읽기·쓰기·부름은 건너뛰지 않음"),
        ("정해진 갈래 잇기(short)", "g_pass_short" in read_text(ROOT / "src/g_pass.c"), "`a || b`, `a && b`: 앞 `if`의 한 팔이 상수를 주어 뒤 `if`가 정해지면 참거짓을 만들지 않고 그 자리로 바로 감. 코드를 베끼지 않음. 다른 패스가 멈춘 뒤에만 실행"),
        ("채우는 되풀이를 memset 으로(fill)", "g_pass_fill" in read_text(ROOT / "src/g_pass.c"), "0부터 `n`까지 한 바이트로 된 상수만 쓰는 되풀이를 `memset` 하나로. 도는 길과 나가는 길을 따로 걸어 그 밖의 일이 없음을 봄. `memset`을 스스로 만드는 모듈은 그대로 둠"),
        ("갈래 없이 세기(count)", "g_pass_count" in read_text(ROOT / "src/g_pass.c"), "가장 안쪽 되풀이에서 `if c { x + 1 } else { x }`를 `x + zext c`로. x86-64는 견줌의 답을 자리올림에 두고 `adc`·`sbb` 하나로 더하거나 뺌. 자리올림에 둘 수 있는 견줌만. 이미 셈한 두 값 가운데 하나를 고르는 갈래는 `select`로"),
        ("곱을 더하기로 나르기(strength)", "g_pass_strength" in read_text(ROOT / "src/g_pass.c"), "가장 안쪽 되풀이의 수 `i`와 바뀌지 않는 `n`의 곱을 바퀴마다 `n`씩 느는 인자로. 되풀이마다 둘까지. 넘침을 묻는 `mulo`는 그대로"),
        ("행을 16바이트씩(lanes)", "g_pass_lanes" in read_text(ROOT / "src/g_pass.c"), "가장 안쪽 되풀이가 정수의 행에 하는 일을 그 앞에서 16바이트씩 함. 모든 물음이 지나갈 것이 확실한 바퀴만, 행이 겹치지 않을 때만. 나머지와 트랩은 그대로 남은 되풀이가 함. 복사는 `memcpy` 하나로. `gir_tv.py`가 앞의 토막이 되풀이의 `m` 바퀴와 같음을 Z3로 따로 증명"),
        ("읽어도 되는 바이트(readable)", "g_pass_seek" in read_text(ROOT / "src/g_pass.c"), "앞단이 `readable %p, %n`으로 읽어도 되는 바이트를 적으면, 상수와의 바이트 견줌을 8·4·2바이트씩(`words`), 한 바이트나 두 행이 달라지는 자리 찾기를 16바이트씩(`seek`) 함. C에 닿을 수 있는 호출까지만 유효. 원래 되풀이는 그대로 남아 찾은 자리에서 이어 감. 거짓이면 `g_run`이 멈춤. `gir_tv.py`가 늘어난 읽기가 모두 그 안임을 따로 증명"),
        ("글자 상수 미리 읽기(literal)", "g_pass_literal" in read_text(ROOT / "src/g_pass.c"), "주소가 읽기에만 쓰이는 `data`를 모듈 전체에서 찾아(되풀이와 호출을 건너서도) 아는 자리의 읽기를 상수로. 그런 바이트를 바퀴마다 읽고 상수만으로 열여섯 바퀴 안에 끝남이 정해진 되풀이는 펼침. `gir_tv.py`는 그런 되풀이를 양쪽 다 한 바퀴씩 돌려 견줌"),
        ("주소를 포인터로 나르기(walk)", "g_pass_walk" in read_text(ROOT / "src/g_pass.c"), "가장 안쪽 되풀이가 바퀴마다 새로 만드는 주소 `p + ((row + i) << c)`를 바퀴마다 `d << c`씩 느는 포인터 인자로. 모든 바퀴가 지나는 곳, 그 합을 달리 쓰지 않는 곳만. 그러면 쓰이지 않게 된 세는 수는 `merge`가 지움"),
        ("부르기 전에 먼저 묻기(ask)", "g_pass_ask" in read_text(ROOT / "src/g_pass.c"), "자기를 두 번 이상 부르는 함수가 맨 앞에서 묻고 바로 끝나는 물음을 부르는 자리에서 먼저 물어, 바로 끝날 부름은 하지 않음. 물음 앞이 셈·읽기·검사 여덟 개까지일 때만(두 번 해도 같음). 불린 함수는 그대로 다시 물음. 한 번의 실행에 한 번만 돎"),
        ("틀은 필요한 길에서만(l_late)", (ROOT / "src/l_late.c").exists(), "부르지도, 스택 칸을 쓰지도 않고 끝나는 길은 레지스터를 저장하지 않고 돌아감. 배정과 `m_check` 사이에서 하므로 옮긴 값도 검사됨. 리눅스 x86-64와 aarch64만(윈도우의 풀기 정보는 틀을 맨 앞에 바람)"),
        ("덮어쓸 피연산자 고르기", (ROOT / "src/l_x64_two.c").exists(), "x86-64의 두 주소 명령에서 여기서 끝나는 값을 덮어쓰고, 둘 다 더 쓰이면 `lea`로. 수명은 `m_live`로 정확히 봄"),
        ("나가는 길에서 셈하기(late)", "g_pass_late" in read_text(ROOT / "src/g_pass.c"), "`exit`와 `next`만 쓰는 `i + 1` 같은 셈을 그 자리로 옮김. 되풀이 안으로는 옮기지 않음. 맨 끝에 한 번"),
        ("작은 함수 펼치기(inline)", any("inline" in n for n in d["pass_files"]), "다른 패스가 멈춘 뒤에만 실행 — 크기 판단이 패스 순서와 무관, 되부름 고리마다 하나는 남김, `return`은 `block`의 `exit`로"),
        ("명령 고르기 · 블록 배치 · 안 쓰는 함수 빼기", "L_F_UNUSED" in read_text(ROOT / "src/l_common.h"), "`-O1`의 뒤끝 최적화: `--no-pass isel`/`layout`/`unused`로 끔"),
        ("선형 스캔 배정기 품질 개선", (ROOT / "src/m_scan.c").exists() and "policy_spill_weight" in read_text(ROOT / "src/m_scan.c"), "루프 가중치·코얼레싱 힌트·상수 재계산·온디맨드 스크래치·레지스터에 아직 있는 값은 되읽지 않음·아무도 읽지 않는 저장 빼기·정책 함수 분리 및 `m_check` 다중 위치 추적"),
        ("걸리지 않는 검사 빼기(checks)", "g_pass_checks" in read_text(ROOT / "src/g_pass.c"), "조건이 상수 0이거나, 같은 조건을 이미 통과한 `trapif`가 지배하거나, 그 조건의 `if`에서 0인 쪽으로 온 자리의 `trapif`를 뺌. 뺀 것은 근거와 함께 `--drops FILE`에 `drop:` 줄로 적고, `gir_tv.py check-certs --drops`가 사라진 수와 견줌"),
        ("값의 차례로 검사 빼기(order)", "g_pass_order" in read_text(ROOT / "src/g_pass.c"), "`a <= b + w`의 모음을 들고 영역을 걸으며, 가장 짧은 길로 답이 나는 검사를 뺌: `v < n`이고 `n <= len`이면 `v < len`. `x <= n`이면 `x rem n`은 나눗셈 없이 견줌으로. 되풀이가 나르는 값은 짐작을 세워 들어올 때와 바퀴마다 참인 것만 씀. `gir_tv.py check-gone`이 빠진 검사를 하나씩 Z3로 따로 증명"),
        ("검사를 하나씩 묻기(apart)", "g_pass_apart" in read_text(ROOT / "src/g_pass.c"), "`trapif a or b`를 `trapif a`, `trapif b`로. 트랩도 자리도 같아 밖에서 구별되지 않음. 비트를 만들어 합치는 대신 견주고 바로 뛰며, 한쪽만 걸릴 수 없어도 그것만 뺄 수 있음"),
        ("한 값에 대한 물음을 집합으로(sets)", "g_pass_sets" in read_text(ROOT / "src/g_pass.c"), "한 값을 여러 상수와 견주는 순수한 블록과 `if`를 걸으며 답이 1인 값의 집합(토막 8개까지)을 셈하고, 더 싸면 다시 물음: 토막 하나는 `c - 48 <= 9`, 이어진 64개 안이면 `c <= 32`와 비트 표. 할 일이 없어진 블록도 걷음"),
        ("사실로 검사 빼기(fact)", "g_pass_facts" in read_text(ROOT / "src/g_pass.c"), "앞단이 증명서 번호와 함께 적은 구간(`2^w` 바퀴 위의 호)으로 비교가 늘 거짓인 `trapif`를 뺌. 쓴 증명서 번호를 `drop:` 줄에 적고, 다 쓴 사실은 `facts` 패스가 걷어냄(거짓이면 `g_run`이 멈춤)"),
    ]
    opt_rows = []
    for name, done, desc in opt_items:
        st_cls = "st-done" if done else "st-plan"
        st_txt = "구현됨" if done else "설계/예정"
        opt_rows.append(
            f"<tr><td><strong>{esc(name)}</strong></td>"
            f"<td><span class='status {st_cls}'>{st_txt}</span></td>"
            f"<td>{fmt_inline_code(desc)}</td></tr>"
        )

    cli_block = "\n".join(esc(ln) for ln in d["cli_lines"]) if d["cli_lines"] else "lowend check · fmt · opt · run · asm · build"

    # Rule appendix rows
    def rules_table(title: str, rules: list[Rule]) -> str:
        rs = "".join(
            f"<tr><td><code>{esc(r.rule_id)}</code></td><td>{esc(r.text)}</td></tr>" for r in rules
        )
        return (
            f"<h3>{esc(title)} ({len(rules)}개)</h3>"
            f"<table class='compact'><thead><tr><th style='width:18%'>규칙 ID</th><th>원문 검증 불변식</th></tr></thead>"
            f"<tbody>{rs}</tbody></table>"
        )

    css = """
:root {
  --ink: #0f172a;
  --muted: #475569;
  --line: #cbd5e1;
  --soft: #f8fafc;
  --accent: #1d4ed8;
  --accent-soft: #eff6ff;
  --teal: #0f766e;
  --purple: #6d28d9;
  --amber: #b45309;
  --red: #b91c1c;
}
* { box-sizing: border-box; }
html, body {
  margin: 0;
  padding: 0;
  background: #f1f5f9;
  color: var(--ink);
  font-family: "Noto Sans CJK KR", "Noto Sans", system-ui, -apple-system, sans-serif;
  font-size: 8.55pt;
  line-height: 1.44;
  -webkit-print-color-adjust: exact;
  print-color-adjust: exact;
}
.page {
  max-width: 210mm;
  margin: 18px auto;
  padding: 14mm 12mm;
  background: #ffffff;
  box-shadow: 0 8px 30px rgba(15, 23, 42, 0.08);
  border-radius: 6px;
}
@page {
  size: A4;
  margin: 9.5mm 9.5mm 11mm 9.5mm;
  @bottom-left {
    content: "lowend 아키텍처·수학적 기반·최적화 백서";
    font-family: "Noto Sans CJK KR", sans-serif;
    font-size: 7.2pt;
    color: #64748b;
  }
  @bottom-right {
    content: counter(page) " / " counter(pages);
    font-family: "Noto Sans CJK KR", sans-serif;
    font-size: 7.2pt;
    color: #64748b;
  }
}
@media print {
  body { background: #ffffff; }
  .page { max-width: none; margin: 0; padding: 0; box-shadow: none; border-radius: 0; }
  .page-break { break-before: page; page-break-before: always; }
}
.hero {
  border-bottom: 3px solid var(--accent);
  padding-bottom: 12px;
  margin-bottom: 16px;
}
.hero .kicker {
  font-size: 8.2pt;
  font-weight: 700;
  letter-spacing: 0.08em;
  text-transform: uppercase;
  color: var(--accent);
}
.hero h1 {
  margin: 4px 0 6px;
  font-family: "Noto Serif CJK KR", "Noto Sans CJK KR", serif;
  font-size: 20pt;
  line-height: 1.25;
  color: #0f172a;
}
.hero .subtitle {
  margin: 0;
  color: var(--muted);
  font-size: 9.8pt;
}
.meta-strip {
  display: flex;
  flex-wrap: wrap;
  gap: 8px 18px;
  margin-top: 10px;
  font-size: 8.2pt;
  color: #334155;
}
.meta-strip code {
  background: #e2e8f0;
  padding: 1px 5px;
  border-radius: 3px;
  font-family: "Noto Sans Mono CJK KR", monospace;
  font-size: 7.9pt;
}
.kpi-grid {
  display: grid;
  grid-template-columns: repeat(4, 1fr);
  gap: 8px;
  margin: 12px 0 16px;
}
.kpi {
  background: var(--soft);
  border: 1px solid var(--line);
  border-top: 3px solid var(--accent);
  border-radius: 6px;
  padding: 8px 10px;
}
.kpi .val {
  font-size: 14.5pt;
  font-weight: 800;
  color: #0f172a;
  line-height: 1.15;
}
.kpi .lbl {
  font-size: 7.8pt;
  color: var(--muted);
  margin-top: 2px;
}
.kpi.teal { border-top-color: var(--teal); }
.kpi.purple { border-top-color: var(--purple); }
.kpi.amber { border-top-color: var(--amber); }
h2 {
  margin: 10px 0 6px;
  padding-bottom: 3px;
  border-bottom: 1.6px solid #cbd5e1;
  font-size: 11.8pt;
  color: #0f172a;
  break-after: avoid;
}
h2 .sec-no {
  display: inline-block;
  background: var(--accent);
  color: #fff;
  font-size: 8.4pt;
  font-weight: 700;
  padding: 1px 6px;
  border-radius: 4px;
  margin-right: 6px;
  vertical-align: 1px;
}
h3 {
  margin: 8px 0 4px;
  font-size: 9.4pt;
  color: #1e3a8a;
  break-after: avoid;
}
p { margin: 3px 0 5px; }
ul { margin: 3px 0 6px 16px; padding: 0; }
li { margin-bottom: 2px; }
code {
  font-family: "Noto Sans Mono CJK KR", monospace;
  font-size: 7.7pt;
  background: #f1f5f9;
  padding: 0.4px 3px;
  border-radius: 3px;
  color: #0f172a;
}
pre {
  background: #0f172a;
  color: #e2e8f0;
  padding: 7px 10px;
  border-radius: 6px;
  font-family: "Noto Sans Mono CJK KR", monospace;
  font-size: 7.0pt;
  line-height: 1.42;
  overflow-x: auto;
  margin: 4px 0 6px;
  break-inside: avoid;
}
.diagram-card {
  margin: 6px 0 8px;
  padding: 5px;
  border: 1px solid #cbd5e1;
  border-radius: 8px;
  background: #ffffff;
  break-inside: avoid;
}
.diagram-card figcaption {
  margin-top: 3px;
  font-size: 7.6pt;
  color: var(--muted);
  text-align: center;
}
.math-box {
  margin: 5px 0 7px;
  padding: 6px 10px;
  background: #f8fafc;
  border-left: 3.5px solid var(--purple);
  border-top: 1px solid #e2e8f0;
  border-right: 1px solid #e2e8f0;
  border-bottom: 1px solid #e2e8f0;
  border-radius: 0 6px 6px 0;
  font-size: 8.2pt;
  break-inside: avoid;
}
.math-box .mt {
  font-size: 8.2pt;
  font-weight: 700;
  color: var(--purple);
  margin-bottom: 2px;
}
.eq {
  font-family: "Noto Serif CJK KR", "Noto Serif", Georgia, serif;
  font-size: 9.0pt;
  color: #0f172a;
  background: #ffffff;
  border: 1px solid #e2e8f0;
  border-radius: 4px;
  padding: 3px 8px;
  margin: 3px 0;
  text-align: center;
}
.callout {
  margin: 6px 0 7px;
  padding: 6px 10px;
  background: var(--accent-soft);
  border-left: 3.5px solid var(--accent);
  border-radius: 0 6px 6px 0;
  font-size: 8.1pt;
  break-inside: avoid;
}
.callout.warn {
  background: #fffbeb;
  border-left-color: #d97706;
}
.two-col {
  display: grid;
  grid-template-columns: 1fr 1fr;
  gap: 8px;
  break-inside: avoid;
}
table {
  width: 100%;
  border-collapse: collapse;
  margin: 4px 0 6px;
  font-size: 7.7pt;
}
thead { display: table-header-group; }
tr { break-inside: avoid; }
th, td {
  border: 1px solid #cbd5e1;
  padding: 3px 5.5px;
  vertical-align: top;
  text-align: left;
}
th {
  background: #e2e8f0;
  font-weight: 700;
  color: #0f172a;
}
tbody tr:nth-child(even) { background: #f8fafc; }
td.num { text-align: right; font-variant-numeric: tabular-nums; white-space: nowrap; }
table.compact { font-size: 6.95pt; line-height: 1.32; }
table.compact th, table.compact td { padding: 1.8px 4px; }
.two-col .eq { font-size: 7.9pt; padding: 3px 5px; }
table.ultra { font-size: 6.0pt; line-height: 1.16; }
table.ultra th, table.ultra td { padding: 0.9px 3.0px; }
table.ultra code { font-size: 6.0pt; padding: 0 2px; }
.badge {
  display: inline-block;
  font-size: 6.3pt;
  font-weight: 600;
  background: #e0e7ff;
  color: #1e3a8a;
  padding: 0 4px;
  border-radius: 3px;
  white-space: nowrap;
}
.status {
  display: inline-block;
  font-size: 7.4pt;
  font-weight: 700;
  padding: 1px 6px;
  border-radius: 10px;
  white-space: nowrap;
}
.st-done { background: #dcfce7; color: #166534; }
.st-plan { background: #ede9fe; color: #5b21b6; }
.toc {
  background: var(--soft);
  border: 1px solid var(--line);
  border-radius: 6px;
  padding: 8px 14px;
  margin: 10px 0 14px;
  columns: 2;
  column-gap: 20px;
  font-size: 8.4pt;
}
.toc div { break-inside: avoid; margin: 2px 0; }
.toc a { color: #1e3a8a; text-decoration: none; }
"""

    return f"""<!doctype html>
<html lang="ko">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <meta name="lowend-source-hash" content="{d['source_hash']}">
  <title>lowend 내부 구조·수학적 기반·최적화 아키텍처</title>
  <link rel="icon" href="assets/favicon.svg" type="image/svg+xml">
  <style>{css}</style>
</head>
<body>
<main class="page">

  <header class="hero">
    <div class="kicker">Compiler Backend Architecture &amp; Formal Foundations</div>
    <h1>lowend 내부 구조 · 수학적 기반 · 최적화 백서</h1>
    <p class="subtitle">언어 독립 컴파일러 백엔드(G-IR → M-IR → x86-64)의 전체 설계, 핵심 수학 이론 및 코드 매핑, 최적화·검증 파이프라인 자동 생성 도해</p>
    <div class="meta-strip">
      <span>소스 지문: <code>{d['source_hash_short']}</code></span>
      <span>감시 파일: <code>{d['watched_count']}개</code></span>
      <span>생성기: <code>docs/gen_architecture.py</code></span>
      <span>자동 갱신: <code>make docs</code> / Git <code>pre-commit</code></span>
    </div>
  </header>

  <nav class="toc" aria-label="목차">
    <div><a href="#s1"><strong>1.</strong> 전체 개요 및 실시간 지표 대시보드</a></div>
    <div><a href="#s2"><strong>2.</strong> 소스 모듈 계층 및 의존성 구조</a></div>
    <div><a href="#s3"><strong>3.</strong> G-IR: RVSDG와 수학적 의미론</a></div>
    <div><a href="#s4"><strong>4.</strong> M-IR, SysV ABI 격자, 스택 프레임</a></div>
    <div><a href="#s5"><strong>5.</strong> 생존성·선형 스캔·평행 이동·배정 검증</a></div>
    <div><a href="#s6"><strong>6.</strong> 최적화 아키텍처 및 패스 순서 불변성</a></div>
    <div><a href="#s7"><strong>7.</strong> 형식 검증(Z3 SMT)과 4중 신뢰 사슬</a></div>
    <div><a href="#s8"><strong>8.</strong> 전체 번역 절차와 바깥과의 상호작용</a></div>
    <div><a href="#s9"><strong>9.</strong> 자동 갱신 체계 및 검증 규칙 전체 부록</a></div>
  </nav>

  <!-- 1장 -->
  <section id="s1">
    <h2><span class="sec-no">01</span>전체 개요 및 실시간 지표 대시보드</h2>
    <p><code>lowend</code>는 C23으로 작성된 재사용 가능한 컴파일러 백엔드 라이브러리(<code>liblowend.a</code>) 및 명령행 도구(<code>lowend</code>)입니다. 프런트엔드가 특정 언어에 종속되지 않은 <strong>G-IR</strong>(계층적 영역 + 명시적 선형 상태 토큰 SSA)을 생성하면, 구조 검증기·최적화 파이프라인·타겟 독립 기계어 IR(<strong>M-IR</strong>)·x86-64 코드 생성기를 거쳐 외부 어셈블러/링커(GNU <code>as</code>/<code>ld</code> 및 LLVM <code>llvm-mc</code>/<code>ld.lld</code> 4조합)로 네이티브 실행 파일을 만듭니다.</p>

    <div class="kpi-grid">
      <div class="kpi"><div class="val">{n_mod}개</div><div class="lbl">공개 헤더 + src 모듈 ({d['total_src_lines']:,}줄)</div></div>
      <div class="kpi teal"><div class="val">{n_gop}종</div><div class="lbl">G-IR 연산 (g_ops.inc)</div></div>
      <div class="kpi amber"><div class="val">{n_rules_all}개</div><div class="lbl">내장 검증 규칙 (G {n_gv} + M {n_mv} + 배정 {n_mc})</div></div>
      <div class="kpi purple"><div class="val">{n_top}행</div><div class="lbl">x86-64 명령 테이블 (t_x64_ops.inc)</div></div>
      <div class="kpi"><div class="val">{n_reg}개</div><div class="lbl">g_pass 등록 패스 (상한 {d['max_rounds']}라운드)</div></div>
      <div class="kpi teal"><div class="val">{d['tv_proofs']}건</div><div class="lbl">Z3 규칙 증명 (i1..i128 전 폭)</div></div>
      <div class="kpi amber"><div class="val">{d['mut_total']}종</div><div class="lbl">변이 시험 (mutants.sh 자동 집계)</div></div>
      <div class="kpi purple"><div class="val">{d['pn_arg_count']}개</div><div class="lbl">preserve_none 정수 인자 레지스터</div></div>
    </div>

    <figure class="diagram-card">
      {svg_pipeline(d)}
      <figcaption>도해 1. lowend 전체 컴파일 파이프라인(상·중단)과 4중 독립 오라클·형식 검증 계층(하단).</figcaption>
    </figure>

    <div class="callout">
      <strong>핵심 설계 철학:</strong> ① <em>단일 진실원</em> — 연산/명령/검증 규칙은 테이블(<code>g_ops.inc</code>, <code>t_x64_ops.inc</code>, <code>G_VRULES</code>, <code>M_VRULES</code>, <code>M_CRULES</code>) 한 곳에만 정의합니다. ② <em>조기 실패와 정밀 거부</em> — 현재 버전이 내리지 못하는 입력은 조용히 잘못 번역하지 않고 이유와 위치를 보고합니다. ③ <em>검증자 분리</em> — 배정기(<code>m_scan</code>)와 배정 검증기(<code>m_check</code>), 최적화 패스(<code>g_pass</code>)와 번역 검증기(<code>tests/gir_tv.py</code>)가 서로 독립된 알고리즘을 사용합니다.
    </div>
  </section>

  <!-- 2장 -->
  <section id="s2" class="page-break">
    <h2><span class="sec-no">02</span>소스 모듈 계층 및 의존성 구조</h2>
    <p>라이브러리는 엄격한 단방향 계층 구조를 유지합니다. 클라이언트는 <code>include/lowend.h</code>만 보며, M-IR 계층(<code>m_*</code>)은 특정 CPU 헤더(<code>t_x64.h</code>)를 절대 포함하지 않습니다. 또한 라이브러리 전체에서 가변 전역 변수를 금지하여 재진입성·결정성·테스트 격리를 보장합니다.</p>

    <figure class="diagram-card">
      {svg_module_layers(d)}
      <figcaption>도해 2. 모듈 계층 DAG 및 의존성·가변 전역 변수·벤더 원본 격리 불변식.</figcaption>
    </figure>

    <h3>실시간 모듈 인벤토리 (총 {n_mod}개 파일, {d['total_src_lines']:,}줄)</h3>
    <table class="ultra">
      <thead><tr><th style="width:23%">파일 경로</th><th style="width:15%">계층</th><th style="width:8%;text-align:right">줄 수</th><th>핵심 역할</th></tr></thead>
      <tbody>
        {"".join(mod_rows)}
      </tbody>
    </table>
  </section>

  <!-- 3장 -->
  <section id="s3" class="page-break">
    <h2><span class="sec-no">03</span>G-IR: 계층적 영역 그래프(RVSDG)와 수학적 의미론</h2>
    <p>G-IR은 임의의 비정형 CFG 대신 <strong>RVSDG</strong>(Regionalized Value State Dependence Graph) 계열의 계층적 영역(<code>func</code>, <code>block</code>, <code>if</code>, <code>switch</code>, <code>loop</code>)을 사용합니다. 제어 흐름이 구조화되어 있으므로 복잡한 φ-노드 배치나 기약 불가능 루프 문제가 원천적으로 사라지며, 부수효과는 명시적인 <strong>상태 토큰</strong>(<code>$s</code>)의 데이터 의존성으로 표현합니다.</p>

    <figure class="diagram-card">
      {svg_rvsdg()}
      <figcaption>도해 3. G-IR RVSDG 영역 트리, 순수 연산 DAG와 선형 상태 토큰 사슬의 분리, 구문 지배 규칙.</figcaption>
    </figure>

    <div class="two-col">
      <div class="math-box">
        <div class="mt">수학적 이론 ① · 구문 지배 &amp; 선형 논리 상태 모나드</div>
        <p>값의 정의 <code>d</code>가 사용 <code>u</code>에 가시적이려면 <code>d</code>가 속한 영역이 영역 트리에서 <code>u</code>의 영역의 조상이어야 합니다.</p>
        <div class="eq">valid(d, u) ⟺ rgn(d) ⪯<sub>tree</sub> rgn(u) ∧ (rgn(d)=rgn(u) ⇒ d ≺ u)</div>
        <p>상태 토큰 <code>st</code>는 선형 논리(Linear Logic, Girard)의 자원 타입으로, 복사(Weakening/Contraction)와 망각이 금지됩니다. 이는 <code>g_verify.c</code>의 <code>LINEAR</code>(경로당 최대 1회 사용) 및 <code>DROP</code>(영역 이탈 전 소비 필수) 규칙으로 구현되어 메모리 쓰기 순서와 정밀 트랩(precise trap)을 보존합니다.</p>
      </div>
      <div class="math-box">
        <div class="mt">수학적 이론 ② · 유한 환 ℤ/2<sup>w</sup>ℤ &amp; IEEE-754 의미론</div>
        <p>정수 타입 <code>i1..i128</code>의 기본 산술은 모듈러 환 <strong>ℤ/2<sup>w</sup>ℤ</strong>에서 정의되어 래핑됩니다. 오버플로 연산(<code>addo/subo/mulo</code>)은 래핑된 값과 정확한 수학적 결과의 범위 이탈 술어를 쌍으로 반환합니다.</p>
        <div class="eq">trap<sub>div.s</sub>(x,y) ⟺ (y = 0) ∨ (x = −2<sup>w−1</sup> ∧ y = −1)</div>
        <p>부동소수점(<code>f32</code>, <code>f64</code>)은 IEEE-754 round-to-nearest ties-to-even이며 융합 곱셈-덧셈(FMA)을 허용하지 않습니다. <code>fcvt.s/u</code>는 NaN·±∞·범위 이탈 시 트랩하며, <code>.nt</code> 형태는 해당 술어가 거짓임을 증명할 때만 순수(<code>PURE</code>) 연산으로 승격됩니다.</p>
        <p>128비트 레인(<code>v16xi8</code>부터 <code>v2xf64</code>까지 여섯 타입)은 같은 환 여럿의 곱입니다. 칸마다 한 칸짜리 연산과 같은 뜻이고 올림은 옆 칸으로 넘어가지 않습니다. 앞단이 적은 레인만 SSE2 레지스터로 내립니다.</p>
      </div>
    </div>

    <figure class="diagram-card">
      {svg_g_ops_chart(d)}
      <figcaption>도해 4. src/g_ops.inc에서 실시간 추출한 G-IR 연산의 부수효과 플래그 및 범주 분포.</figcaption>
    </figure>

    <table class="compact">
      <thead><tr><th style="width:21%">연산 범주</th><th style="width:7%;text-align:right">개수</th><th>연산 목록 (g_ops.inc 정본 표기)</th></tr></thead>
      <tbody>{"".join(g_cat_rows)}</tbody>
    </table>
  </section>

  <!-- 4장 -->
  <section id="s4" class="page-break">
    <h2><span class="sec-no">04</span>M-IR, x86-64 하강, SysV ABI 격자 및 스택 프레임</h2>
    <p><code>l_common.c</code>는 구조화된 G-IR 영역을 평탄한 기본 블록 그래프(<strong>M-IR</strong>)로 펴고, 대상마다의 하강(<code>l_x64.c</code>)이 명령을 고릅니다. M-IR은 타겟 테이블(<code>m_target</code>)을 데이터로 주입받아 동작하며, 명령 선택·레지스터 제약·플래그 수명을 타겟 독립적으로 검증합니다.</p>

    <figure class="diagram-card">
      {svg_mir_lowering()}
      <figcaption>도해 5. 영역 평탄화(critical edge 제거로 무조건 점프만 인자 전달), 피연산자 제약 모델, 플래그 가상 레지스터 수명 규칙.</figcaption>
    </figure>

    <div class="math-box">
      <div class="mt">수학적 이론 ③ · SysV AMD64 결합 반격자(Join-Semilattice) &amp; 정렬 격자 산술</div>
      <p>C 구조체/공용체(<code>byval</code>/<code>sret</code>)의 8바이트 조각(eightbyte) 분류는 전순서 유한 반격자 <strong>(L, ⊔, ⊥)</strong> 위의 필드에 대한 유한 결합으로 계산됩니다(<code>l_x64.c:merge_class</code>). <code>⊥ = NO_CLASS ⊑ SSE ⊑ INT ⊑ MEM = ⊤</code>이며 교환·결합·멱등 법칙을 만족하므로 필드 순회 순서에 무관하게 유일한 분류 결과를 얻습니다.</p>
      <div class="eq">class(eb) = ⊔<sub>f ∈ eb</sub> class(f) &nbsp;&nbsp;&nbsp;|&nbsp;&nbsp;&nbsp; up(x, a) = ⌈x / a⌉ · a = (x + a − 1) &amp; ~(a − 1)</div>
      <p>스택 슬롯 배치는 2의 거듭제곱 정렬값 <code>a</code>에 대해 내림차순으로 <code>up(x, a)</code>를 적용해 내부 단편화를 최소화하며, 16바이트 초과 정렬(최대 4,096B)은 <code>rsp</code> 정렬 후 <code>rbx</code> 기준 오프셋으로 접근합니다.</p>
    </div>

    <figure class="diagram-card">
      {svg_abi_and_frame()}
      <figcaption>도해 6. SysV AMD64 8바이트 분류 반격자 및 레지스터 환원(좌), l_x64_frame.c 스택 프레임 배치 및 CFI/프로브 불변식(우).</figcaption>
    </figure>

    <div class="two-col">
      <div>
        <h3>x86-64 명령 테이블 집계 ({len(d['t_ops'])}행)</h3>
        <table class="compact">
          <thead><tr><th>범주</th><th style="text-align:right">행 수</th><th>대표 니모닉</th></tr></thead>
          <tbody>{"".join(t_cat_rows)}</tbody>
        </table>
      </div>
      <div>
        <h3>내부 호출 규약 비교 (SysV vs preserve_none)</h3>
        <table class="compact">
          <thead><tr><th>항목</th><th>기본 (v0 / SysV)</th><th>--preserve-none</th></tr></thead>
          <tbody>
            <tr><td>정수 인자 레지스터</td><td>6개 (<code>rdi..r9</code>)</td><td>{d['pn_arg_count']}개 (+<code>r12..r15</code>)</td></tr>
            <tr><td>callee-saved</td><td><code>rbx,rbp,r12..r15</code></td><td>내부: <code>rbx,rbp</code>만</td></tr>
            <tr><td>C/export/cabi 경계</td><td>SysV 준수</td><td>SysV 유지(자동 보호)</td></tr>
            <tr><td><code>symaddr</code> 대상</td><td>SysV/v0</td><td><code>l_out.pn</code> 자동 제외</td></tr>
          </tbody>
        </table>
      </div>
    </div>

    <h3>세 대상의 호출 규약 (C와 만나는 곳)</h3>
    <table class="compact">
      <thead><tr><th>항목</th><th><code>x86-64</code> (System V)</th><th><code>aarch64</code> (AAPCS64)</th><th><code>x86-64-windows</code></th></tr></thead>
      <tbody>
        <tr><td>정수 / 부동 인자</td><td>6 / 8개, 따로 센다</td><td>8 / 8개, 따로 센다</td><td>합쳐 4개, 자리 번호를 함께 센다</td></tr>
        <tr><td>구조체를 값으로</td><td>16바이트까지 8바이트씩 분류</td><td>16바이트까지, 같은 부동 넷까지</td><td>1·2·4·8바이트만, 나머지는 사본의 주소</td></tr>
        <tr><td><code>i128</code></td><td>정수 레지스터 둘</td><td>정수 레지스터 둘(짝수부터)</td><td>주소로 받고 <code>xmm0</code>으로 돌려준다</td></tr>
        <tr><td>부르기 전에 비우는 칸</td><td>없음</td><td>없음</td><td>32바이트</td></tr>
        <tr><td>풀기 정보</td><td>DWARF CFI</td><td>DWARF CFI</td><td><code>.pdata</code>/<code>.xdata</code>, 정해진 끝머리 꼴</td></tr>
        <tr><td>바깥 기호</td><td>GOT · PLT</td><td>GOT · PLT</td><td><code>.rdata</code>의 주소 칸, import library</td></tr>
      </tbody>
    </table>
    <p>x86-64의 두 대상은 하강(<code>l_x64.c</code>)이 하나이고 규약의 표(<code>conv</code>)만 다릅니다. lowend의 함수끼리는 저마다의 규약을 넓힌 것(결과 여섯까지)을 씁니다.</p>
  </section>

  <!-- 5장 -->
  <section id="s5" class="page-break">
    <h2><span class="sec-no">05</span>생존성 분석, 선형 스캔 레지스터 배정, 평행 이동, 독립 검증기</h2>
    <p>레지스터 배정 단계는 <strong>분석(<code>m_live</code>)</strong> → <strong>배정(<code>m_scan</code> 또는 기준선 <code>m_alloc</code>)</strong> → <strong>평행 이동 배치(<code>m_moves</code>)</strong> → <strong>독립 검증(<code>m_check</code>)</strong>의 4단계로 분리되어 있습니다. 특히 <code>m_check</code>는 <code>m_live</code>를 재사용하지 않고 자체 데이터플로 해석기를 돌려 배정기의 버그가 검증을 통과하지 못하게 막습니다.</p>

    <figure class="diagram-card">
      {svg_liveness_scan()}
      <figcaption>도해 7. m_live.c의 RPO 4-위치 타임라인(EU/ED/LU/LD), 구멍(hole)이 포함된 생존 구간, m_scan.c 차단 창.</figcaption>
    </figure>

    <div class="two-col">
      <div class="math-box">
        <div class="mt">수학적 이론 ④-A · 후방향 생존성 최소 고정점 (Tarski/Kleene)</div>
        <p>유한 멱집합 격자 <strong>(2<sup>V</sup>, ⊆)</strong> 위에서 블록별 생존 집합 방정식은 단조(monotone) 사상이므로, 공집합에서 반복하면 유한 단계 안에 유일한 최소 고정점 <code>lfp(F)</code>에 수렴합니다.</p>
        <div class="eq">in[b] = use[b] ∪ (out[b] ∖ def[b])</div>
        <div class="eq">out[b] = ⋃<sub>s ∈ succ(b)</sub> ( (in[s] ∖ params[s]) ∪ args(b → s) )</div>
        <p>슬롯 <code>s</code>를 4개 위치(<code>4s+0..3</code>)로 세분화하여 호출(call)의 <em>late use</em>와 <em>early def</em>가 정확히 클로버 창 <code>[4s+1, 4s+3)</code>과 구분되도록 합니다.</p>
      </div>
      <div class="math-box">
        <div class="mt">수학적 이론 ④-B · 평탄 격자 추상 해석 (m_check)</div>
        <p>배정 검증기 <code>m_check.c</code>는 각 물리 위치(레지스터·스필 슬롯)가 어떤 가상 레지스터 <code>v</code>를 담는지 높이 2인 평탄 격자 <strong>(L<sub>flat</sub>, ⊑)</strong> 위에서 전방향으로 추적합니다.</p>
        <div class="eq">⊤ (미도달) ⊒ v<sub>i</sub> (유일 값) ⊒ UNK (충돌/불명)</div>
        <div class="eq">v<sub>1</sub> ⊓ v<sub>2</sub> = v<sub>1</sub> (if v<sub>1</sub>=v<sub>2</sub>), else UNK</div>
        <p>복잡한 간섭 그래프나 생존 구간 대신 상태 전이를 직접 모사하므로, <code>SHAPE</code>·<code>LOC</code>·<code>CONS</code>·<code>VALUE</code>·<code>FLAGS</code>·<code>PARAM</code> 6개 규칙 위반을 독립적으로 잡아냅니다.</p>
      </div>
    </div>

    <figure class="diagram-card">
      {svg_parallel_moves()}
      <figcaption>도해 8. m_moves.c 평행 이동의 함수형 그래프 분해: 비순환 경로 위상 정렬, 정수 사이클 xchg 호환 곱, 부동/메모리 park 절단.</figcaption>
    </figure>

    <p>블록 경계에서 블록 인자를 전달하는 동시 대입 <code>{{dst<sub>i</sub> ← src<sub>i</sub>}}</code>은 각 목적지 정점의 진입 차수가 1 이하인 <strong>함수형 그래프</strong>입니다. 모든 유한 함수형 그래프는 <em>비순환 트리</em>와 <em>서로소 순환 사이클</em>로 유일하게 분해됩니다. 순수 정수 레지스터 사이클은 대칭군 <code>S<sub>n</sub></code>의 성질 <code>(a<sub>1</sub> a<sub>2</sub> … a<sub>k</sub>) = (a<sub>1</sub> a<sub>2</sub>)∘(a<sub>2</sub> a<sub>3</sub>)∘…∘(a<sub>k−1</sub> a<sub>k</sub>)</code>에 따라 임시 슬롯 없이 <code>k−1</code>개의 <code>xchg</code>로 해소하며, 부동소수점·메모리 포함 사이클은 <code>park</code> 슬롯으로 1회 절단합니다.</p>
  </section>

  <!-- 6장 -->
  <section id="s6" class="page-break">
    <h2><span class="sec-no">06</span>최적화 아키텍처, 패스 순서 불변성 및 로드맵</h2>
    <p><code>lowend</code>의 최적화는 <strong>“패스 순서에 따라 최적화가 되었다가 안 되었다가 하지 않는다”</strong>는 불변 원칙을 중심으로 설계되었습니다. 개별 최적화는 <code>src/g_pass.c</code>의 불변 패스 테이블에 등록되며, <code>g_pass_run_list</code>가 어떤 패스도 더 이상 모듈을 변경하지 않을 때(고정점)까지 반복 실행하고, 변경이 일어난 모든 패스 직후 <code>g_verify</code>를 자동 호출합니다.</p>

    <figure class="diagram-card">
      {svg_opt_architecture(d)}
      <figcaption>도해 9. g_pass 고정점 파이프라인, aegraph + 메모리 정리 상호작용 설계, preserve_none 안전 전파 및 도입 로드맵.</figcaption>
    </figure>

    <div class="math-box">
      <div class="mt">수학적 이론 ⑤ · 합동 폐포(Congruence Closure), 고정점 멱등성 &amp; 호출 규약 전파</div>
      <p><strong>합동 폐포(aegraph):</strong> RVSDG 영역 뼈대 위에서 순수 마디(<code>G_OPF_PURE</code>)를 해시 동치(hash-consing)로 관리합니다. 다음 합동 규칙과 생성 시 탐욕적 대수 단순화·범위 정교화를 통합하여 GVN·상수 폴딩·루프 불변식 이동·죽은 순수 마디 제거를 단일 패스 틀에서 수행합니다.</p>
      <div class="eq">∀i.&nbsp; x<sub>i</sub> ≡ y<sub>i</sub> ⟹ f(x<sub>1</sub>,…,x<sub>k</sub>) ≡ f(y<sub>1</sub>,…,y<sub>k</sub>)</div>
      <p><strong>패스 순서 불변성(Phase-Ordering) 및 멱등성:</strong> 메모리/슬롯 정리(<code>mem2reg</code>·<code>zfill</code> 제거·DSE)가 값 단순화를 열고, 값 단순화가 다시 죽은 저장 제거를 여는 상호 의존성은 고정점 반복으로 해소합니다. 모든 패스 묶음은 아래 멱등성 계약을 만족해야 합니다.</p>
      <div class="eq">opt(opt(M)) = opt(M) &nbsp;&nbsp;&nbsp;|&nbsp;&nbsp;&nbsp; PN(f) = Internal(f) ∧ ¬AddrTaken(f) ∧ ∀g.(g →<sub>tail</sub> f ⇒ PN(g))</div>
    </div>

    <h3>최적화 구성 요소 실시간 현황</h3>
    <table class="compact">
      <thead><tr><th style="width:27%">구성 요소</th><th style="width:12%">상태</th><th>구현·설계 핵심</th></tr></thead>
      <tbody>{"".join(opt_rows)}</tbody>
    </table>

    <div class="two-col">
      <div>
        <h3>lowend 최적화 CLI 표면 (실시간 추출)</h3>
        <pre>{cli_block}</pre>
      </div>
      <div>
        <div class="callout warn" style="margin-top:20px">
          <strong>패스 안전 규율:</strong>
          <ul style="margin-bottom:0">
            <li>C 컴파일러 대비 속도는 참고 지표이며 통과 기준이 아닙니다.</li>
            <li>증명서(<code>drop:</code>) 없이 <code>trapif</code>/<code>div</code>/<code>fcvt</code> 검사를 제거하지 않습니다.</li>
            <li>종료하지 않을 수 있는 <code>loop</code>는 결과가 미사용이어도 제거하지 않습니다.</li>
            <li>상태 토큰(<code>st</code>)을 통과하는 마디는 순수 연산처럼 합치거나 이동하지 않습니다.</li>
          </ul>
        </div>
      </div>
    </div>
  </section>

  <!-- 7장 -->
  <section id="s7" class="page-break">
    <h2><span class="sec-no">07</span>형식 검증(Z3 SMT)과 4중 독립 신뢰 사슬</h2>
    <p>최적화 컴파일러에서 가장 위험한 결함은 “틀린 변환을 했는데 우연히 테스트를 통과하는 오최적화(miscompilation)”입니다. <code>lowend</code>는 이를 막기 위해 내장 구조 검증기, 외부 독립 Z3 SMT 번역 검증기, 3-way 실행 차등 오라클, 변이 시험의 4중 신뢰 사슬을 구축했습니다.</p>

    <figure class="diagram-card">
      {svg_verification_chain(d)}
      <figcaption>도해 10. lowend 4중 독립 신뢰 사슬 — 구조 불변식, SMT 수학 증명, 실제 실행 동치, 검사 유효성 변이 검증.</figcaption>
    </figure>

    <div class="math-box">
      <div class="mt">수학적 이론 ⑥ · QF_ABV SMT 동치 검증식 &amp; 증명 휴대 코드(Proof-Carrying Removal)</div>
      <p><code>tests/gir_tv.py</code>는 최적화 전 모듈 <code>M<sub>1</sub></code>과 후 모듈 <code>M<sub>2</sub></code>를 비트벡터·배열 이론(<strong>QF_ABV</strong>)의 기호 상태로 인코딩합니다. 임의의 입력 <strong>x</strong> = (x<sub>1</sub>,…,x<sub>n</sub>)와 초기 메모리 <code>μ<sub>0</sub></code>에 대해 두 함수의 관측 가능한 동작(트랩 발생 여부, 반환값, 호출자 가시 메모리)이 <em>다를 수 있는지</em> 질의합니다.</p>
      <div class="eq">Φ ≡ (trap<sub>1</sub> ↔ trap<sub>2</sub>) ∧ (¬trap<sub>1</sub> → (ret<sub>1</sub> = ret<sub>2</sub> ∧ μ<sub>1</sub> = μ<sub>2</sub>))</div>
      <div class="eq">Solver.check(¬Φ) = UNSAT ⟹ 전 입력에 대한 수학적 동치 증명 (SAT ⟹ 구체 반례 모델 추출)</div>
      <p>대수 규칙 증명(<code>check-rules</code>)은 <code>i1, i8, i16, i32, i64, i128</code> 전 폭에서 <code>lhs ≠ rhs</code>의 UNSAT을 증명합니다(예: 현재 <code>{len(d['tv_rules'])}</code>개 규칙 × 6폭 = <strong>{d['tv_proofs']}건</strong>). 거짓 규칙(예: <code>sdiv(x, 2) = ashr(x, 1)</code>)은 음수 홀수 반례로 즉시 반박됩니다.</p>
    </div>

    <div class="two-col">
      <div>
        <h3>Z3 전 폭 증명 대상 규칙 ({len(d['tv_rules'])}종)</h3>
        <p>{", ".join(f"<code>{esc(r)}</code>" for r in d["tv_rules"]) or "자동 감지 대기"}</p>
      </div>
      <div>
        <h3>변이 시험 집계 (tests/mutants.sh)</h3>
        <ul>
          <li>개별 기능 변이 (<code>expect_fail</code>): <strong>{d['mut_ef']}종</strong></li>
          <li>컴파일 오류 포착 (<code>expect_build_fail</code>): <strong>{d['mut_ebf']}종</strong></li>
          <li><code>G_VRULES</code> 규칙 끄기 변이: <strong>{n_gv}종</strong></li>
          <li><code>M_VRULES</code> 규칙 끄기 변이: <strong>{n_mv}종</strong></li>
          <li><strong>합계: {d['mut_total']}종</strong> (매 변이가 실제 실패로 포착되어야 통과)</li>
        </ul>
      </div>
    </div>
  </section>

  <!-- 8장 -->
  <section id="s8" class="page-break">
    <h2><span class="sec-no">08</span>전체 번역 절차와 바깥과의 상호작용</h2>
    <p>앞 장들은 부품을 하나씩 보았습니다. 이 장은 그 부품이 <strong>어떤 차례로</strong> 이어지는지, 그리고 lowend의 앞(앞단)과 뒤(어셈블러 · 링커 · 런타임)에서 무엇이 오가는지를 봅니다.</p>
    <h3>번역 절차</h3>
    <figure class="diagram-card">
      {svg_translation_steps(d)}
      <figcaption>도해 11. <code>lowend build</code>의 열네 단계. 노란 상자는 검문소로, 앞 단계의 결과를 따로 검사한다.</figcaption>
    </figure>
    <h3>함수 하나를 따라가기</h3>
    <p>배열의 원소를 제곱해 더하는 함수입니다. 세 칸 모두 도구의 실제 출력이며, 시험이 이 출력을 지킵니다(<code>tests/golden/walk.*</code>).</p>
    <figure class="diagram-card">
      {svg_walk(d)}
      <figcaption>도해 12. 앞단이 준 G-IR, 최적화 뒤의 G-IR, x86-64 명령. 붉은 줄이 서로 이어지는 곳이다.</figcaption>
    </figure>
    <h3>앞단과의 경계: Lowent와 lowend</h3>
    <p>lowend의 첫 손님은 Lowent 컴파일러입니다. 둘은 한 줄의 경계를 두고 일을 나눕니다. Lowent는 언어를 알고 기계를 모르며, lowend는 기계를 알고 언어를 모릅니다.</p>
    <figure class="diagram-card">
      {svg_frontend_boundary(d)}
      <figcaption>도해 13. 경계를 건너는 것들. 파랑은 앞단이 주는 것, 초록은 lowend가 돌려주는 것, 빨강은 거절, 주황 점선은 실행 중의 부름이다.</figcaption>
    </figure>
    <h3>어셈블러 · 링커 · 로더 · 런타임</h3>
    <p>lowend는 기계어 바이트를 직접 쓰지 않습니다. 어셈블리 글까지가 lowend의 일이고, 목적 파일은 어셈블러가, 실행 파일은 링커가 만듭니다. C 컴파일러는 부르지 않습니다.</p>
    <figure class="diagram-card">
      {svg_toolchain_sequence(d)}
      <figcaption>도해 14. 위에서 아래로 시간이 흐른다. 위쪽은 실행 파일을 만들 때, 아래쪽은 그것을 돌릴 때다.</figcaption>
    </figure>
  </section>

  <!-- 9장 -->
  <section id="s9" class="page-break">
    <h2><span class="sec-no">09</span>자동 갱신 체계 및 검증 규칙 전체 부록</h2>
    <p>이 문서는 손으로 관리하는 정적 사본이 아니라 공개 소스 트리에서 직접 생성되는 파생 문서입니다. 감시 대상 파일(<code>Makefile</code>, <code>include/*.h</code>, <code>src/*</code>, <code>tests/gir_tv.py</code>, <code>tests/mutants.sh</code>, <code>docs/gen_architecture.py</code>)의 바이트 단위 SHA-256 지문을 HTML 메타 태그(<code>lowend-source-hash</code>)에 기록하므로 변경 여부를 정확히 판별합니다.</p>

    <table class="compact">
      <thead><tr><th style="width:28%">자동화 진입점</th><th>동작 설명</th></tr></thead>
      <tbody>
        <tr><td><code>make docs</code></td><td>소스 지문이 달라졌을 때만 HTML·PDF를 재생성 (<code>DOCS_FORCE=1</code>로 강제)</td></tr>
        <tr><td><code>make docs-check</code></td><td>현재 HTML·PDF가 소스 지문과 일치하는지 검사(불일치 시 종료 코드 1)</td></tr>
        <tr><td><code>make docs-watch</code></td><td>파일 변경을 감시하여 저장 즉시 HTML·PDF를 자동 갱신</td></tr>
        <tr><td><code>make install-hooks</code></td><td><code>docs/hooks/pre-commit</code>을 <code>.git/hooks/pre-commit</code>에 설치하여 커밋 시 자동 갱신 및 스테이징</td></tr>
      </tbody>
    </table>

    {rules_table("부록 A · G-IR 검증 규칙 (G_VRULES)", d["g_vrules"])}
    {rules_table("부록 B · M-IR 검증 규칙 (M_VRULES)", d["m_vrules"])}
    {rules_table("부록 C · 레지스터 배정 독립 검증 규칙 (M_CRULES)", d["m_crules"])}
  </section>

</main>
</body>
</html>
"""


# ---------------------------------------------------------------------------
# 5. Headless Chrome 탐색 및 PDF 렌더링
# ---------------------------------------------------------------------------

def find_chrome() -> str | None:
    env = os.environ.get("LOWEND_CHROME")
    if env and Path(env).is_file() and os.access(env, os.X_OK):
        return env
    for name in ("chromium", "chromium-browser", "google-chrome", "chrome", "chrome-headless-shell"):
        found = shutil.which(name)
        if found:
            return found
    home = Path.home()
    patterns = [
        str(home / ".cache/puppeteer/chrome-headless-shell/*/chrome-headless-shell-linux64/chrome-headless-shell"),
        str(home / ".cache/puppeteer/chrome/*/chrome-linux64/chrome"),
        str(home / ".cache/ms-playwright/chromium-*/chrome-linux64/chrome"),
    ]
    for pat in patterns:
        for cand in sorted(glob.glob(pat), reverse=True):
            if os.path.isfile(cand) and os.access(cand, os.X_OK):
                return cand
    return None


def render_pdf(html_path: Path, pdf_path: Path) -> tuple[bool, str]:
    chrome = find_chrome()
    if not chrome:
        return False, "headless Chrome/Chromium 실행 파일을 찾지 못했습니다 (LOWEND_CHROME 환경 변수로 지정 가능)."
    pdf_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_pdf = pdf_path.with_suffix(".pdf.tmp")
    if tmp_pdf.exists():
        tmp_pdf.unlink()
    cmd = [
        chrome,
        "--headless",
        "--disable-gpu",
        "--no-sandbox",
        "--no-pdf-header-footer",
        f"--print-to-pdf={tmp_pdf}",
        html_path.resolve().as_uri(),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
    if proc.returncode != 0 or not tmp_pdf.is_file() or tmp_pdf.stat().st_size == 0:
        if tmp_pdf.exists():
            tmp_pdf.unlink()
        msg = (proc.stderr or proc.stdout).strip().splitlines()
        return False, f"PDF 생성 실패 (exit={proc.returncode}): {msg[-1] if msg else 'unknown'}"
    tmp_pdf.replace(pdf_path)
    return True, f"PDF 생성 완료: {pdf_path.relative_to(ROOT) if pdf_path.is_relative_to(ROOT) else pdf_path.name} ({pdf_path.stat().st_size:,} bytes)"


def read_existing_hash(html_path: Path) -> str | None:
    if not html_path.is_file():
        return None
    txt = html_path.read_text(encoding="utf-8", errors="ignore")[:4096]
    m = META_RE.search(txt)
    return m.group(1) if m else None


def build_once(args: argparse.Namespace) -> int:
    files = watched_files(ROOT)
    src_hash = compute_source_hash(ROOT, files)
    html_path = Path(args.html).resolve()
    pdf_path = Path(args.pdf).resolve()
    existing_hash = read_existing_hash(html_path)
    pdf_ok = args.html_only or (pdf_path.is_file() and pdf_path.stat().st_size > 0)

    if args.check:
        if not html_path.exists() and not pdf_path.exists():
            print("docs-check: ok (not made here; `make docs` makes them)")
            return 0
        if existing_hash == src_hash and pdf_ok:
            print(f"docs-check: ok (hash={src_hash[:16]})")
            return 0
        why = "PDF 누락" if not pdf_ok else f"소스 지문 불일치 (doc={existing_hash[:16] if existing_hash else 'none'} != src={src_hash[:16]})"
        print(f"docs-check: stale ({why})", file=sys.stderr)
        return 1

    if args.if_changed and not args.force and existing_hash == src_hash and pdf_ok:
        print(f"docs: 변경 없음 — 재생성 건너뜀 (hash={src_hash[:16]})")
        return 0

    data = parse_project(ROOT, files, src_hash)
    content = render_html(data)
    html_path.parent.mkdir(parents=True, exist_ok=True)
    content = re.sub(r"[ \t]+$", "", content, flags=re.M)
    # PDF를 먼저 만든다: 도중에 끊기면 HTML의 지문이 옛것으로 남아 다음 번에 다시 만든다
    failed = None
    if not args.html_only:
        with tempfile.TemporaryDirectory() as tmp:
            page = Path(tmp, html_path.name)
            page.write_text(content, encoding="utf-8")
            ok, msg = render_pdf(page, pdf_path)
        print(f"docs: {msg}", file=sys.stdout if ok else sys.stderr)
        failed = not ok
    html_path.write_text(content, encoding="utf-8")
    rel_h = html_path.relative_to(ROOT) if html_path.is_relative_to(ROOT) else html_path.name
    print(f"docs: HTML 생성 완료: {rel_h} ({len(content.encode('utf-8')):,} bytes, hash={src_hash[:16]})")
    if failed:
        return 2
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="lowend 내부 구조·수학적 기반·최적화 도해 HTML/PDF 생성기")
    ap.add_argument("--html", default=str(DEFAULT_HTML), help="출력 HTML 경로")
    ap.add_argument("--pdf", default=str(DEFAULT_PDF), help="출력 PDF 경로")
    ap.add_argument("--if-changed", action="store_true", help="소스 지문이 바뀐 경우에만 재생성")
    ap.add_argument("--force", action="store_true", help="--if-changed 무시하고 강제 재생성")
    ap.add_argument("--check", action="store_true", help="문서가 최신 상태인지 검사 (stale 시 exit 1)")
    ap.add_argument("--html-only", action="store_true", help="PDF 없이 HTML만 생성")
    ap.add_argument("--watch", action="store_true", help="감시 파일 변경 시 자동 재생성")
    ap.add_argument("--interval", type=float, default=1.5, help="--watch 폴링 간격(초)")
    args = ap.parse_args()
    if os.environ.get("DOCS_FORCE") == "1":
        args.force = True

    if args.watch:
        print(f"docs-watch: {ROOT.name} 소스 변경 감시 시작 (Ctrl+C로 종료)...")
        args.if_changed = True
        last = ""
        try:
            while True:
                files = watched_files(ROOT)
                cur = compute_source_hash(ROOT, files)
                if cur != last:
                    rc = build_once(args)
                    if rc == 0:
                        last = cur
                time.sleep(max(0.5, args.interval))
        except KeyboardInterrupt:
            print("\ndocs-watch: 종료")
            return 0

    return build_once(args)


if __name__ == "__main__":
    raise SystemExit(main())
