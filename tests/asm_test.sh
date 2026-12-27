#!/bin/sh
# asm_test.sh - whole modules written as x86-64 assembly text, taken by both assemblers.
# Usage: sh tests/asm_test.sh <asm_test> <work dir> [asm_test arguments...]
# Runs asm_test, which writes each module twice (the texts must be equal) into <work dir>,
# then for every NAME.s:
#   - GNU as and llvm-mc both take it, and their .text bytes are equal;
#   - .data and .rodata hold exactly the bytes asm_test expects (NAME.data, NAME.rodata):
#     the G-IR data and the trap records;
#   - the code links into a PIE: .text has no absolute relocation, an extern is reached only
#     through the PLT (calls) or the GOT (addresses), and the GOT only for an extern.
# For asm.s, the frame notes of @"addr of" are decoded and held to the rows written below:
# the assembler must turn register names into the DWARF numbers the unwinder reads.
# A missing tool is counted as skipped, never as passed.
set -u
gen=${1:?usage: asm_test.sh <asm_test> <work dir> [args...]}
dir=${2:?usage: asm_test.sh <asm_test> <work dir> [args...]}
shift 2
mkdir -p "$dir"
# only what this script and asm_test write there
rm -f "$dir"/*.s "$dir"/*.o "$dir"/*.data "$dir"/*.rodata "$dir"/*.text "$dir"/*.rel "$dir"/*.relbad "$dir"/*.und \
    "$dir"/*.err "$dir"/frame.*
# shellcheck disable=SC2086 # ASM_TEST_FLAGS: --isel or nothing
"$gen" ${ASM_TEST_FLAGS:-} "$dir" "$@" || exit 1
if [ "$(uname -m)" != x86_64 ] || ! command -v as >/dev/null 2>&1 || ! command -v llvm-mc >/dev/null 2>&1 ||
    ! command -v objcopy >/dev/null 2>&1 || ! command -v readelf >/dev/null 2>&1; then
    printf 'asm_test: skipped assembling (needs an x86-64 host with as, llvm-mc, objcopy, readelf)\n'
    exit 0
fi
same_code_or_xchg() { # <gnu.o> <llvm.o> <gnu.text> <llvm.text>
    if ! command -v python3 >/dev/null 2>&1 || ! command -v objdump >/dev/null 2>&1; then
        printf 'asm_test: missing python3 or objdump to verify xchg encoding difference\n' >&2
        return 1
    fi
    python3 - "$1" "$2" "$3" "$4" <<'PY'
import re
import subprocess
import sys

gnu_o, llvm_o, gnu_t, llvm_t = sys.argv[1:5]
gt = open(gnu_t, "rb").read()
lt = open(llvm_t, "rb").read()
if len(gt) != len(lt):
    print(f"text length differs: {len(gt)} vs {len(lt)}", file=sys.stderr)
    sys.exit(1)

INST_RE = re.compile(r"^\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*\t(.*)$")
CONT_RE = re.compile(r"^\s*([0-9a-f]+):\t([0-9a-f ]+?)\s*$")
XCHG_MN = {"xchgb", "xchgw", "xchgl", "xchgq"}

def disasm(obj):
    out = subprocess.check_output(
        ["objdump", "-d", "-j", ".text", "-M", "suffix", obj],
        text=True,
    )
    ins = {}
    last = None
    for line in out.splitlines():
        m = INST_RE.match(line)
        if m:
            addr = int(m.group(1), 16)
            nbytes = len(m.group(2).split())
            text = re.sub(r"<[^>]*>", "", m.group(3)).split("#")[0].strip()
            mn, _, rest = text.partition(" ")
            ops = [p.strip() for p in rest.split(",") if p.strip()]
            ins[addr] = [nbytes, mn, ops]
            last = addr
            continue
        m = CONT_RE.match(line)
        if m and last is not None:
            ins[last][0] += len(m.group(2).split())
    return ins

gi = disasm(gnu_o)
li = disasm(llvm_o)
allowed = bytearray(len(gt))
for addr, (n1, mn1, ops1) in gi.items():
    other = li.get(addr)
    if other is None:
        continue
    n2, mn2, ops2 = other
    if (
        n1 == n2
        and mn1 == mn2
        and mn1 in XCHG_MN
        and len(ops1) == 2
        and len(ops2) == 2
        and ops1[0].startswith("%")
        and ops1[1].startswith("%")
        and ops1 == ops2[::-1]
        and addr + n1 <= len(gt)
    ):
        for i in range(addr, addr + n1):
            allowed[i] = 1

for i in range(len(gt)):
    if gt[i] != lt[i] and not allowed[i]:
        print(f"non-xchg byte diff at offset 0x{i:x}: 0x{gt[i]:02x} vs 0x{lt[i]:02x}", file=sys.stderr)
        sys.exit(1)
PY
}
fail=0; n=0
for s in "$dir"/*.s; do
    b=${s%.s}
    n=$((n + 1))
    if ! as -o "$b.gnu.o" "$s" 2>"$b.err"; then
        printf 'asm_test: FAIL GNU as refuses %s:\n' "$s"; head -5 "$b.err"; fail=1; continue
    fi
    if ! llvm-mc -triple=x86_64-linux-gnu -filetype=obj -o "$b.llvm.o" "$s" 2>"$b.err"; then
        printf 'asm_test: FAIL llvm-mc refuses %s:\n' "$s"; head -5 "$b.err"; fail=1; continue
    fi
    for o in gnu llvm; do
        for sec in text data rodata; do
            objcopy -O binary --only-section=".$sec" "$b.$o.o" "$b.$o.$sec" 2>/dev/null || : >"$b.$o.$sec"
        done
        for sec in data rodata; do
            if ! cmp -s "$b.$o.$sec" "$b.$sec"; then
                printf 'asm_test: FAIL %s (%s): .%s is not the bytes it should hold\n' "$s" "$o" "$sec"; fail=1
            fi
        done
        # relocations of .text: type, a tab, the whole symbol name (it may hold spaces); the
        # symbols the object does not define, one whole name a line
        readelf -rW "$b.$o.o" | awk '/^Relocation section .\.rela\.text/{t=1; next} /^Relocation section/{t=0}
            t && $3 ~ /^R_X86_64_/ {n = $0; sub(/^ *[^ ]+ +[^ ]+ +[^ ]+ +[^ ]+ +/, "", n); sub(/ [-+] [0-9a-f]+$/, "", n); print $3 "\t" n}' >"$b.$o.rel"
        readelf -sW "$b.$o.o" | awk '$7 == "UND" && $8 != "" {n = $0; sub(/^ *([^ ]+ +){7}/, "", n); print n}' >"$b.$o.und"
        if ! awk -F '\t' 'NR == FNR {und[$0] = 1; next}
                  $1 ~ /^R_X86_64_(32|32S|64)$/ {print "absolute " $0; bad = 1}
                  $1 ~ /GOTPCREL/ && !($2 in und) {print "GOT for a symbol of the module " $0; bad = 1}
                  ($2 in und) && $1 !~ /^R_X86_64_(PLT32|GOTPCREL|REX_GOTPCRELX|GOTPCRELX)$/ {print "extern not through PLT or GOT " $0; bad = 1}
                  END {exit bad}' "$b.$o.und" "$b.$o.rel" >"$b.$o.relbad"; then
            printf 'asm_test: FAIL %s (%s): relocations:\n' "$s" "$o"; head -5 "$b.$o.relbad"; fail=1
        fi
    done
    if [ "${b##*/}" = asm ] && { [ ! -s "$b.gnu.rel" ] || [ ! -s "$b.llvm.rel" ]; }; then
        printf 'asm_test: FAIL %s: no relocations of .text read back (the check would see nothing)\n' "$s"; fail=1
    fi
    if ! cmp -s "$b.gnu.text" "$b.llvm.text"; then
        if ! same_code_or_xchg "$b.gnu.o" "$b.llvm.o" "$b.gnu.text" "$b.llvm.text"; then
            printf 'asm_test: FAIL %s: GNU as and llvm-mc built different code\n' "$s"; fail=1
        fi
    fi
done
# The frame notes of @"addr of" in asm.s, as the unwinder reads them.
if [ -f "$dir/asm.s" ]; then
    cat >"$dir/frame.want" <<'EOF'
DW_CFA_def_cfa_offset: 16
DW_CFA_offset: r6 (rbp) at cfa-16
DW_CFA_def_cfa_register: r6 (rbp)
DW_CFA_offset: r3 (rbx) at cfa-24
DW_CFA_offset: r12 (r12) at cfa-32
DW_CFA_remember_state
DW_CFA_def_cfa: r7 (rsp) ofs 8
DW_CFA_restore_state
EOF
    for o in gnu llvm; do
        lo=$(readelf -sW "$dir/asm.$o.o" | awk '$8 == "addr" && $9 == "of" {print $2}')
        readelf --debug-dump=frames "$dir/asm.$o.o" |
            awk -v lo="$lo" '/ FDE /{split($NF, r, "[=.]+"); keep = (r[2] == lo)} keep && /DW_CFA_/ && !/advance_loc|DW_CFA_nop/ {sub(/^ +/, ""); print}' >"$dir/frame.$o"
        if ! cmp -s "$dir/frame.want" "$dir/frame.$o"; then
            printf 'asm_test: FAIL the frame notes of "addr of" (%s) read back as:\n' "$o"; cat "$dir/frame.$o"; fail=1
        fi
    done
fi
if [ "$fail" = 0 ]; then
    printf 'asm_test: %d modules taken by GNU as and llvm-mc alike: the same code, the data and records as written, PIE relocations\n' "$n"
fi
exit "$fail"
