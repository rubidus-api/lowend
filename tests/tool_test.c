/* tool_test.c - finding and starting the assembler and the linker (o_tool).
 *
 *   tool_test WORKDIR
 *
 * Makes fake tools (#!/bin/sh scripts that use builtins only: they get no PATH) under
 * WORKDIR, in folders whose names hold a space, a quote and a $, and checks: the search
 * order (a given path, the environment's value, the names along PATH), what a tool is read
 * from its --version text (real texts of GNU as, llvm-mc, GNU ld and lld, old versions,
 * gold and mold refused), arguments arriving as they were, the environment being LC_ALL=C
 * alone, stdin empty, exit statuses and signals, long output read to its end. Then, with
 * the real tools along this process's PATH (skipped when there are none): both assemblers
 * build the same .text from tests/golden/asm.s, from a relative path starting with '-' and
 * from absolute ones, and no object holds the working directory's path.
 */
#define _XOPEN_SOURCE 700
#include "o_tool.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c)                                                                            \
    do {                                                                                    \
        checks++;                                                                           \
        if (!(c)) {                                                                         \
            failures++;                                                                     \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c);           \
        }                                                                                   \
    } while (0)

static g_arena A;
static char root[4096]; /* realpath: at most PATH_MAX */

static const char *path_of(const char *dir, const char *name) {
    static char b[8][8192 + 64];
    static int k;
    k = (k + 1) % 8;
    int len = snprintf(b[k], sizeof b[k], "%s/%s%s%s", root, dir, name ? "/" : "", name ? name : "");
    if (len < 0 || (size_t)len >= sizeof b[k]) abort();
    return b[k];
}

static void mkdir_p(const char *dir) {
    struct stat st;
    CHECK(mkdir(path_of(dir, nullptr), 0755) == 0 || (stat(path_of(dir, nullptr), &st) == 0 && S_ISDIR(st.st_mode)));
}

/* What GNU as and llvm-mc add after their version line: their target (\047 is a quote). */
#define GAS_X64 "This assembler was configured for a target of `x86_64-linux-gnu\\047.\\n"
#define MC_X64 "  Registered Targets:\\n    x86         - 32-bit X86\\n    x86-64      - 64-bit X86: EM64T and AMD64\\n"

/* A fake tool: dir/name, a sh script with body; mode 0755 unless exec is false. */
static void fake(const char *dir, const char *name, const char *body, bool exec) {
    mkdir_p(dir);
    const char *p = path_of(dir, name);
    FILE *f = fopen(p, "w");
    CHECK(f != nullptr);
    if (!f) return;
    fprintf(f, "#!/bin/sh\n%s\n", body);
    fclose(f);
    CHECK(chmod(p, exec ? 0755 : 0644) == 0);
}

/* A fake whose --version prints text (as printf's format: no %). */
static void fake_version(const char *dir, const char *name, const char *text) {
    char body[1024];
    snprintf(body, sizeof body, "printf '%s'", text);
    fake(dir, name, body, true);
}

static o_machine machine = O_X86_64; /* what find looks for tools for */
static const char *find(o_role role, const char *given, const char *env, const char *path_var, o_tool *t) {
    const char *why = "(not run)";
    *t = (o_tool){0};
    CHECK(o_tool_find(role, machine, given, env, path_var, &A, t, &why) == G_OK);
    return why;
}

static bool has(const char *s, const char *part) { return s && strstr(s, part) != nullptr; }

static void test_find(void) {
    char P1[8300], P2[8300], E[8300]; /* path_of's buffers are reused */
    snprintf(P1, sizeof P1, "%s", path_of("bin one \"q\" $x", nullptr));
    snprintf(P2, sizeof P2, "%s", path_of("bin two", nullptr));
    snprintf(E, sizeof E, "%s", path_of("empty", nullptr));
    char pv[3 * 8300 + 64];
    o_tool t;
    mkdir_p("empty");
    /* nothing along PATH: what to install, and where to give a path */
    const char *why = find(O_ROLE_AS, nullptr, nullptr, E, &t);
    CHECK(has(why, "install GNU binutils (as, ld) or LLVM (llvm-mc, ld.lld)") && has(why, "LOWEND_AS"));
    why = find(O_ROLE_LD, nullptr, "", nullptr, &t);
    CHECK(has(why, "no linker") && has(why, "LOWEND_LD"));
    /* a given path that is missing, a folder, not executable */
    CHECK(has(find(O_ROLE_AS, path_of("empty", "nope"), nullptr, E, &t), "is not an executable file"));
    CHECK(has(find(O_ROLE_AS, E, nullptr, E, &t), "is not an executable file"));
    fake("bin two", "noexec", "printf 'GNU assembler (GNU Binutils) 2.44\\n'", false);
    CHECK(has(find(O_ROLE_AS, path_of("bin two", "noexec"), nullptr, E, &t), "is not an executable file"));
    CHECK(has(find(O_ROLE_AS, nullptr, "nosuchtool", E, &t), "no nosuchtool along PATH (LOWEND_AS)"));

    /* the order: given > environment > names along PATH; the earlier PATH entry wins */
    fake_version("bin one \"q\" $x", "as", "GNU assembler (GNU Binutils for Debian) 2.44\\n" GAS_X64);
    fake_version("bin two", "as", "GNU assembler (GNU Binutils) 2.40\\n" GAS_X64);
    fake_version("bin two", "llvm-mc", "Debian LLVM version 19.1.7\\n  Optimized build.\\n" MC_X64);
    snprintf(pv, sizeof pv, "relative/dir::%s:%s", P1, P2);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, pv, &t) == nullptr && t.flavor == O_GNU_AS && t.major == 2 && t.minor == 44 &&
          strcmp(t.path, path_of("bin one \"q\" $x", "as")) == 0);
    CHECK(strcmp(t.version, "GNU assembler (GNU Binutils for Debian) 2.44") == 0);
    snprintf(pv, sizeof pv, "%s:%s", P2, P1);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, pv, &t) == nullptr && t.minor == 40); /* as before llvm-mc */
    CHECK(find(O_ROLE_AS, nullptr, "llvm-mc", pv, &t) == nullptr && t.flavor == O_LLVM_MC && t.major == 19); /* env > PATH */
    CHECK(find(O_ROLE_AS, path_of("bin one \"q\" $x", "as"), path_of("bin two", "llvm-mc"), pv, &t) == nullptr &&
          t.flavor == O_GNU_AS && t.minor == 44); /* given > env */
    CHECK(find(O_ROLE_AS, nullptr, path_of("bin two", "llvm-mc"), E, &t) == nullptr && t.flavor == O_LLVM_MC);
    /* the path found is the tool's own, not the caller's string */
    char given[8300];
    snprintf(given, sizeof given, "%s", path_of("bin two", "llvm-mc"));
    CHECK(find(O_ROLE_AS, given, nullptr, E, &t) == nullptr);
    memset(given, 'x', 16);
    CHECK(strcmp(t.path, path_of("bin two", "llvm-mc")) == 0);
    /* a relative PATH entry is never searched */
    CHECK(chdir(root) == 0);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, "bin two", &t) != nullptr);
    /* as too old, llvm-mc taken; when every one is refused, the first refusal is told */
    fake_version("old", "as", "GNU assembler (GNU Binutils) 2.25\\n" GAS_X64);
    fake_version("old", "llvm-mc", "LLVM (http://llvm.org/):\\n  LLVM version 8.0.1\\n" MC_X64);
    fake_version("old2", "as", "GNU assembler (GNU Binutils) 2.25.1\\n" GAS_X64);
    snprintf(pv, sizeof pv, "%s:%s", path_of("old2", nullptr), P2);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, pv, &t) == nullptr && t.flavor == O_LLVM_MC);
    why = find(O_ROLE_AS, nullptr, nullptr, path_of("old", nullptr), &t);
    CHECK(has(why, "is GNU as 2.25, older than the 2.26 of GNU binutils lowend needs"));
}

static void test_versions(void) {
    static const struct {
        o_role role;
        const char *text;
        int flavor; /* -1: refused */
        unsigned major, minor;
        const char *why;
    } cases[] = {
        {O_ROLE_AS, "GNU assembler (GNU Binutils) 2.26\\n" GAS_X64, O_GNU_AS, 2, 26, nullptr},
        {O_ROLE_AS, "GNU assembler version 2.30-123.el8\\nCopyright\\n" GAS_X64, O_GNU_AS, 2, 30, nullptr},
        {O_ROLE_AS, "GNU assembler (GNU Binutils) 2.25\\n" GAS_X64, -1, 0, 0, "older than the 2.26"},
        {O_ROLE_AS, "GNU assembler (GNU Binutils) 2.44\\nThis assembler was configured for a target of `aarch64-linux-gnu\\047.\\n", -1, 0, 0, "GNU as for another target than x86-64"},
        {O_ROLE_AS, "GNU assembler (GNU Binutils) 2.44\\n", -1, 0, 0, "GNU as for another target than x86-64"},
        {O_ROLE_AS, "GNU assembler 2\\n", -1, 0, 0, "is not GNU as, llvm-mc, GNU ld or lld"},
        {O_ROLE_AS, "LLVM (http://llvm.org/):\\n  LLVM version 19.1.7\\n  Optimized build.\\n" MC_X64, O_LLVM_MC, 19, 1, nullptr},
        {O_ROLE_AS, "Ubuntu LLVM version 9.0.0\\n" MC_X64, O_LLVM_MC, 9, 0, nullptr},
        {O_ROLE_AS, "LLVM (http://llvm.org/):\\n  LLVM version 8.0.1\\n" MC_X64, -1, 0, 0, "older than the 9 of LLVM"},
        {O_ROLE_AS, "Debian LLVM version 19.1.7\\n  Registered Targets:\\n    aarch64 - AArch64\\n    x86 - 32-bit X86\\n", -1, 0, 0, "llvm-mc without the x86-64 target"},
        {O_ROLE_AS, "clang version 19.1.7\\n", -1, 0, 0, "is not GNU as"},
        {O_ROLE_AS, "GNU ld (GNU Binutils) 2.44\\n", -1, 0, 0, "is GNU ld, a linker, not an assembler"},
        {O_ROLE_LD, "GNU ld (GNU Binutils for Debian) 2.44\\nCopyright\\n", O_GNU_LD, 2, 44, nullptr},
        {O_ROLE_LD, "GNU ld version 2.30-123.el8\\n", O_GNU_LD, 2, 30, nullptr},
        {O_ROLE_LD, "Debian LLD 19.1.7 (compatible with GNU linkers)\\n", O_LLD, 19, 1, nullptr},
        {O_ROLE_LD, "LLD 14.0.0 (compatible with GNU linkers)\\n", O_LLD, 14, 0, nullptr},
        {O_ROLE_LD, "LLD 8.0.0 (compatible with GNU linkers)\\n", -1, 0, 0, "older than the 9 of LLVM"},
        {O_ROLE_LD, "GNU gold (GNU Binutils 2.38) 1.16\\n", -1, 0, 0, "is not GNU as"},
        {O_ROLE_LD, "mold 2.4.0 (compatible with GNU ld)\\n", -1, 0, 0, "is not GNU as"},
        {O_ROLE_LD, "Debian LLVM version 19.1.7\\n", -1, 0, 0, "is llvm-mc, an assembler, not a linker"},
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        char name[32];
        snprintf(name, sizeof name, "v%zu", k);
        fake_version("versions", name, cases[k].text);
        o_tool t;
        const char *why = find(cases[k].role, path_of("versions", name), nullptr, nullptr, &t);
        bool ok = cases[k].flavor < 0 ? has(why, cases[k].why)
                                      : why == nullptr && (int)t.flavor == cases[k].flavor && t.major == cases[k].major &&
                                            t.minor == cases[k].minor;
        CHECK(ok);
        if (!ok) fprintf(stderr, "tool_test: version case %zu: %s\n", k, why ? why : "(found)");
    }
    /* an `ld` that is lld is lld */
    fake_version("ldlld", "ld", "Debian LLD 19.1.7 (compatible with GNU linkers)\\n");
    o_tool t;
    CHECK(find(O_ROLE_LD, nullptr, nullptr, path_of("ldlld", nullptr), &t) == nullptr && t.flavor == O_LLD);
    /* --version that fails, with what it said */
    fake("versions", "fails", "printf 'bad option\\n'; exit 1", true);
    CHECK(has(find(O_ROLE_AS, path_of("versions", "fails"), nullptr, nullptr, &t), "--version failed; it said: bad option"));
}

/* For Windows: the mingw names first, then llvm-mc, as and ld.lld, ld; GNU as for Linux is passed over, and
 * one for Windows is for Linux. No loader and no C library to look for. */
static void test_windows(void) {
    static const char win[] = "GNU assembler (GNU Binutils) 2.44\\nThis assembler was configured for a target of `x86_64-w64-mingw32\\047.\\n";
    static const char lin[] = "GNU assembler (GNU Binutils) 2.44\\nThis assembler was configured for a target of `x86_64-linux-gnu\\047.\\n";
    o_tool t;
    const char *loader = "", *libc = "", *why = nullptr;
    machine = O_X86_64_WIN;
    fake_version("win", "as", lin);
    CHECK(has(find(O_ROLE_AS, nullptr, nullptr, path_of("win", nullptr), &t), "GNU as for another target than x86-64 Windows"));
    fake_version("win2", "as", win);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, path_of("win2", nullptr), &t) == nullptr && t.machine == O_X86_64_WIN);
    fake_version("win3", "x86_64-w64-mingw32-as", win);
    fake_version("win3", "as", lin);
    fake_version("win3", "x86_64-w64-mingw32-ld", "GNU ld (GNU Binutils) 2.44\\n");
    CHECK(find(O_ROLE_AS, nullptr, nullptr, path_of("win3", nullptr), &t) == nullptr && has(t.path, "win3/x86_64-w64-mingw32-as"));
    CHECK(find(O_ROLE_LD, nullptr, nullptr, path_of("win3", nullptr), &t) == nullptr && has(t.path, "x86_64-w64-mingw32-ld"));
    CHECK(has(find(O_ROLE_AS, nullptr, nullptr, path_of("empty", nullptr), &t), "install GNU binutils (x86_64-w64-mingw32-as, x86_64-w64-mingw32-ld)"));
    CHECK(o_tool_libc(O_X86_64_WIN, &loader, &libc, &why) == G_OK && !loader && !libc && !why);
    machine = O_X86_64;
    CHECK(has(find(O_ROLE_AS, nullptr, nullptr, path_of("win2", nullptr), &t), "GNU as for another target than x86-64"));
}

/* For aarch64: the cross names first, then as and ld; an x86-64 assembler is passed over. */
static void test_aarch64(void) {
    static const char arm[] = "GNU assembler (GNU Binutils) 2.44\\nThis assembler was configured for a target of `aarch64-linux-gnu\\047.\\n";
    static const char mc[] = "Debian LLVM version 19.1.7\\n  Registered Targets:\\n    aarch64    - AArch64 (little endian)\\n    aarch64_be - AArch64 (big endian)\\n";
    o_tool t;
    machine = O_AARCH64;
    fake_version("arm", "as", "GNU assembler (GNU Binutils) 2.44\\n" GAS_X64);
    fake_version("arm", "ld", "GNU ld (GNU Binutils) 2.44\\n");
    CHECK(has(find(O_ROLE_AS, nullptr, nullptr, path_of("arm", nullptr), &t), "GNU as for another target than aarch64"));
    CHECK(find(O_ROLE_LD, nullptr, nullptr, path_of("arm", nullptr), &t) == nullptr && has(t.path, "arm/ld"));
    fake_version("arm0", "llvm-mc", "LLVM version 19.1.7\\n" MC_X64);
    CHECK(has(find(O_ROLE_AS, path_of("arm0", "llvm-mc"), nullptr, nullptr, &t), "llvm-mc without the aarch64 target"));
    fake_version("arm2", "llvm-mc", mc);
    fake_version("arm2", "as", arm);
    CHECK(find(O_ROLE_AS, nullptr, nullptr, path_of("arm2", nullptr), &t) == nullptr && t.flavor == O_LLVM_MC && t.machine == O_AARCH64);
    fake_version("arm3", "as", "GNU assembler (GNU Binutils) 2.44\\n" GAS_X64);
    fake_version("arm3", "aarch64-linux-gnu-as", arm);
    fake_version("arm3", "aarch64-linux-gnu-ld", "GNU ld (GNU Binutils) 2.44\\n");
    CHECK(find(O_ROLE_AS, nullptr, nullptr, path_of("arm3", nullptr), &t) == nullptr && t.flavor == O_GNU_AS);
    CHECK(find(O_ROLE_LD, nullptr, nullptr, path_of("arm3", nullptr), &t) == nullptr && has(t.path, "aarch64-linux-gnu-ld"));
    CHECK(has(find(O_ROLE_AS, nullptr, nullptr, path_of("empty", nullptr), &t), "install GNU binutils (aarch64-linux-gnu-as, aarch64-linux-gnu-ld)"));
    const char *loader = nullptr, *libc = nullptr, *why = nullptr;
    CHECK(o_tool_libc(O_AARCH64, &loader, &libc, &why) == G_OK && strcmp(loader, "/lib/ld-linux-aarch64.so.1") == 0);
    CHECK(why ? has(why, "no aarch64 libc.so.6") : has(libc, "aarch64-linux-gnu"));
    machine = O_X86_64;
}

static void test_run(void) {
    o_result r;
    const char *why = "(not run)";
    /* arguments arrive as they were: no shell splits, globs or expands them */
    fake("bin one \"q\" $x", "echo args", "for a in \"$@\"; do printf '[%s]\\n' \"$a\"; done", true);
    static const char *const args[] = {"a b", "\"q\"", "$HOME", "*", "-x", "", "\\", nullptr};
    CHECK(o_tool_run(path_of("bin one \"q\" $x", "echo args"), args, &A, &r, &why) == G_OK && why == nullptr);
    CHECK(r.exited && r.status == 0 && strcmp(r.out, "[a b]\n[\"q\"]\n[$HOME]\n[*]\n[-x]\n[]\n[\\]\n") == 0);
    /* the environment is LC_ALL=C alone */
    if (access("/usr/bin/env", X_OK) == 0) {
        CHECK(o_tool_run("/usr/bin/env", (const char *const[]){nullptr}, &A, &r, &why) == G_OK && why == nullptr);
        CHECK(r.exited && r.status == 0 && strcmp(r.out, "LC_ALL=C\n") == 0);
    } else {
        printf("tool_test: skipped the environment check (no /usr/bin/env)\n");
    }
    /* GNU as cannot map a working directory whose path holds '=' */
    mkdir_p("eq=dir");
    CHECK(chdir(path_of("eq=dir", nullptr)) == 0);
    o_tool fake_as = {.role = O_ROLE_AS, .flavor = O_GNU_AS, .path = "/nonexistent/as", .version = "", .major = 2, .minor = 44};
    CHECK(o_tool_assemble(&fake_as, "in.s", "out.o", &A, &r, &why) == G_OK && has(why, "holds '='"));
    CHECK(chdir(root) == 0);
    /* stdin is empty; stdout and stderr come together */
    fake("run", "stdin", "read x; printf '[%s]' \"$x\"; printf 'err' >&2", true);
    CHECK(o_tool_run(path_of("run", "stdin"), (const char *const[]){nullptr}, &A, &r, &why) == G_OK && why == nullptr);
    CHECK(r.exited && strcmp(r.out, "[]err") == 0);
    /* an exit status, a signal */
    fake("run", "three", "exit 3", true);
    CHECK(o_tool_run(path_of("run", "three"), (const char *const[]){nullptr}, &A, &r, &why) == G_OK && why == nullptr);
    CHECK(r.exited && r.status == 3 && r.signal == 0);
    fake("run", "killed", "kill -9 $$", true);
    CHECK(o_tool_run(path_of("run", "killed"), (const char *const[]){nullptr}, &A, &r, &why) == G_OK && why == nullptr);
    CHECK(!r.exited && r.signal == 9);
    /* long output is read to its end (the tool would block on a full pipe), its start kept */
    fake("run", "long", "i=0; while [ $i -lt 20000 ]; do printf 'line %d\\n' $i; i=$((i+1)); done; exit 5", true);
    CHECK(o_tool_run(path_of("run", "long"), (const char *const[]){nullptr}, &A, &r, &why) == G_OK && why == nullptr);
    CHECK(r.exited && r.status == 5 && r.len == O_TOOL_OUT_MAX && strncmp(r.out, "line 0\nline 1\n", 14) == 0 &&
          strlen(r.out) == O_TOOL_OUT_MAX);
    /* a path that cannot be started */
    CHECK(o_tool_run(path_of("run", "missing"), (const char *const[]){nullptr}, &A, &r, &why) == G_OK && has(why, "could not start"));
}

/* The bytes of section name in the ELF64 object at path; false when it cannot read it. */
static bool section(const char *path, const char *name, unsigned char **out, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    static unsigned char b[1 << 20];
    size_t len = fread(b, 1, sizeof b, f);
    fclose(f);
    if (len < 64 || memcmp(b, "\177ELF\2\1", 6) != 0) return false;
#define U(o, w) ((uint64_t)b[o] | ((uint64_t)b[(o) + 1] << 8) | ((w) > 2 ? ((uint64_t)b[(o) + 2] << 16 | (uint64_t)b[(o) + 3] << 24) : 0) | ((w) > 4 ? ((uint64_t)b[(o) + 4] << 32 | (uint64_t)b[(o) + 5] << 40 | (uint64_t)b[(o) + 6] << 48 | (uint64_t)b[(o) + 7] << 56) : 0))
    uint64_t shoff = U(0x28, 8), shnum = U(0x3c, 2), shstr = U(0x3e, 2);
    if (shoff + shnum * 64 > len || shstr >= shnum) return false;
    uint64_t stroff = U(shoff + shstr * 64 + 0x18, 8);
    for (uint64_t k = 0; k < shnum; k++) {
        uint64_t h = shoff + k * 64, nm = U(h, 4), off = U(h + 0x18, 8), sz = U(h + 0x20, 8);
        if (stroff + nm >= len || strcmp((const char *)b + stroff + nm, name) != 0) continue;
        if (off + sz > len) return false;
        *out = malloc(sz + 1);
        if (!*out) return false;
        memcpy(*out, b + off, sz);
        *n = sz;
        return true;
    }
#undef U
    return false;
}

static bool file_holds(const char *path, const char *part) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    static char b[1 << 20];
    size_t len = fread(b, 1, sizeof b, f);
    fclose(f);
    size_t pl = strlen(part);
    for (size_t k = 0; k + pl <= len; k++)
        if (memcmp(b + k, part, pl) == 0) return true;
    return false;
}

/* An executable without _start, which both linkers only warn of, is refused and not left behind. */
static void test_no_start(const o_tool *as) {
    static const char *const names[] = {"ld", "ld.lld"};
    const char *loader, *libc, *why;
    o_result r;
    if (o_tool_libc(O_X86_64, &loader, &libc, &why) != G_OK || why) {
        printf("tool_test: skipped the link (%s)\n", why ? why : "?");
        return;
    }
    FILE *f = fopen(path_of("sp ace", "f.s"), "w");
    CHECK(f && fputs("\t.text\n\t.globl f\nf:\n\tret\n", f) >= 0 && fclose(f) == 0);
    CHECK(o_tool_assemble(as, path_of("sp ace", "f.s"), path_of("sp ace", "f.o"), &A, &r, &why) == G_OK && why == nullptr);
    for (unsigned k = 0; k < 2; k++) {
        o_tool ld;
        if (find(O_ROLE_LD, names[k], nullptr, getenv("PATH"), &ld)) continue; /* not here */
        const char *obj = path_of("sp ace", "f.o"), *exe = path_of("sp ace", "f");
        CHECK(o_tool_link(&ld, &obj, 1, exe, loader, libc, &A, &r, &why) == G_OK && has(why, "none of the objects defines _start"));
        CHECK(access(path_of("sp ace", "f"), F_OK) != 0);
    }
}

static void test_real(const char *golden) {
    const char *pv = getenv("PATH");
    o_tool gnu = {0}, llvm = {0};
    const char *wg = find(O_ROLE_AS, "as", nullptr, pv, &gnu), *wl = find(O_ROLE_AS, "llvm-mc", nullptr, pv, &llvm);
    o_tool ld = {0}, lld = {0};
    const char *wd = find(O_ROLE_LD, "ld", nullptr, pv, &ld), *wdl = find(O_ROLE_LD, "ld.lld", nullptr, pv, &lld);
    if (wg || wl) {
        printf("tool_test: skipped the real assemblers (%s)\n", wg ? wg : wl);
        return;
    }
    CHECK(gnu.flavor == O_GNU_AS && llvm.flavor == O_LLVM_MC);
    printf("tool_test: found %s (%s), %s (%s)", gnu.path, gnu.version, llvm.path, llvm.version);
    if (!wd) printf(", %s (%s)", ld.path, ld.version);
    if (!wdl) printf(", %s (%s)", lld.path, lld.version);
    printf("\n");
    /* the input in a folder with a space, as a relative path starting with '-' */
    mkdir_p("sp ace");
    char src[8192];
    snprintf(src, sizeof src, "%s", path_of("sp ace", "-in.s"));
    FILE *in = fopen(golden, "rb"), *out = fopen(src, "wb");
    CHECK(in && out);
    if (!in || !out) return;
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, got, out);
    fclose(in);
    fclose(out);
    CHECK(chdir(path_of("sp ace", nullptr)) == 0);
    char cwd[4096];
    CHECK(getcwd(cwd, sizeof cwd) != nullptr);
    o_result r;
    const char *why = "(not run)";
    CHECK(o_tool_assemble(&gnu, "-in.s", "-gnu.o", &A, &r, &why) == G_OK && why == nullptr);
    if (why) fprintf(stderr, "tool_test: %s\n", why);
    CHECK(o_tool_assemble(&llvm, "-in.s", "-llvm.o", &A, &r, &why) == G_OK && why == nullptr);
    if (why) fprintf(stderr, "tool_test: %s\n", why);
    /* absolute paths, outside the working directory */
    CHECK(chdir(root) == 0);
    mkdir_p("elsewhere");
    CHECK(o_tool_assemble(&gnu, src, path_of("elsewhere", "abs.o"), &A, &r, &why) == G_OK && why == nullptr);
    const char *objs[] = {path_of("sp ace", "-gnu.o"), path_of("sp ace", "-llvm.o"), path_of("elsewhere", "abs.o")};
    unsigned char *text[3] = {nullptr, nullptr, nullptr};
    size_t n[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        CHECK(section(objs[k], ".text", &text[k], &n[k]) && n[k] > 0);
        CHECK(!file_holds(objs[k], cwd) && !file_holds(objs[k], root)); /* no path of the host */
    }
    CHECK(n[0] == n[1] && n[0] == n[2] && text[0] && text[1] && text[2] && memcmp(text[0], text[1], n[0]) == 0 &&
          memcmp(text[0], text[2], n[0]) == 0);
    for (int k = 0; k < 3; k++) free(text[k]);
    /* text the assembler refuses: its message comes back */
    FILE *bad = fopen(path_of("sp ace", "bad.s"), "w");
    CHECK(bad != nullptr);
    if (bad) {
        fputs("\tnot_an_instruction %rax\n", bad);
        fclose(bad);
    }
    test_no_start(&gnu);
    CHECK(o_tool_assemble(&llvm, path_of("sp ace", "bad.s"), path_of("sp ace", "bad.o"), &A, &r, &why) == G_OK &&
          has(why, "llvm-mc refused") && has(why, "not_an_instruction"));
    CHECK(o_tool_assemble(&gnu, path_of("sp ace", "bad.s"), path_of("sp ace", "bad.o"), &A, &r, &why) == G_OK &&
          has(why, "GNU as refused") && has(why, "not_an_instruction"));
    printf("tool_test: both assemblers built the same code from a path with a space and a leading '-', and from absolute paths; no object holds the host's path\n");
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: tool_test WORKDIR tests/golden/asm.s\n");
        return 2;
    }
    char golden[4096];
    if (!realpath(argv[2], golden) || (mkdir(argv[1], 0755) != 0 && access(argv[1], W_OK) != 0) || !realpath(argv[1], root)) {
        fprintf(stderr, "tool_test: cannot use %s or %s\n", argv[1], argv[2]);
        return 2;
    }
    g_arena_init(&A, 0);
    test_find();
    test_versions();
    test_aarch64();
    test_windows();
    test_run();
    test_real(golden);
    g_arena_free(&A);
    printf("tool_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
