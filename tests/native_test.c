/* native_test.c - generated modules, built as executables, give the interpreter's answers.
 *
 *   native_test LOWEND RT_MIN.o RT_START.s DIR [--gen N] [--float N] [--all N] [--lanes N] [--loop FILE.gir]
 *                [--O1] [--target x86-64|aarch64|x86-64-windows] [--no-libc]
 *
 * For seeds 1..N (default 20), g_gen_mod makes a module of integers (every other seed with up
 * to ten parameters, so that calls pass arguments on the stack) and writes it to DIR/gSEED.gir;
 * with --float, for seeds 1..N (default 0) also a module of integers and floats (DIR/gfSEED.gir);
 * with --all, for seeds 1..N (default 0) also a module of everything the generator makes, i128
 * and atomics among them (DIR/gaSEED.gir); an i128 argument is 0, 1, -1, MIN or MAX, or two
 * halves drawn.
 * with --lanes, for seeds 1..N (default 0) also a module of everything and 128-bit lanes
 * (DIR/glSEED.gir), its functions that take or give lanes run only as callees.
 * That file is what everything below reads, so it alone repeats a failure. Float arguments are
 * 0, 1, -1, the largest finite and -0 in turn, and two drawn from the seed (any bits: NaNs,
 * infinities, subnormals); before stdout is compared, a NaN however spelled (-nan, nan:0x...)
 * is read as nan on both sides, since G-IR leaves a NaN's sign and payload open.
 *
 * Each function that
 * takes and gives the state token is built by `LOWEND build` itself, once under each pair of
 * assembler (GNU as, llvm-mc) and linker (GNU ld, lld), with the test runtime. Each is run
 * with six sets of arguments (all 0, all 1, all -1, MIN and MAX in turn, two drawn from the
 * seed). The interpreter first says how the call ends: only a return or a trap has a native
 * answer, so a run that ends otherwise (steps, depth, memory) is counted and skipped. Then
 * stdout, stderr and the exit status of each executable must equal, byte for byte, those of
 * `LOWEND run` with the same arguments, and that status must be the one the interpreter gave.
 *
 * Every child runs under a time limit (alarm before exec, 10 seconds): one killed by a
 * signal fails with the signal's name. The harness first checks that limit on itself: the
 * function @spin of --loop FILE never ends, and must be killed within a 1 second limit and
 * be told as such. It fails too when fewer modules were built, or fewer cases compared, than
 * the floors below, so that an empty run cannot pass. Not compared: what the data symbols
 * hold after a run (only the printed results and the traps).
 *
 * With --target aarch64 everything is built for aarch64 Linux, with the cross binutils in the
 * place of as and ld, and run under qemu-aarch64 with the cross libc.
 *
 * With --no-libc the programs have no libc (lowend build --libc none) and no test runtime.
 *
 * Says it skipped, and exits 0, on a host that is not x86-64 Linux or lacks all four tools.
 * POSIX only (fork, exec, waitpid): a test of executables for Linux.
 */
#define _POSIX_C_SOURCE 200809L

#include "g_gen.h"
#include "g_ir.h"
#include "g_run.h"
#include "g_text.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

enum { NPAIR = 4, NSETS = 6, LIMIT_S = 10, MAXP = 16 };

static const char *as_of[NPAIR] = {"as", "as", "llvm-mc", "llvm-mc"};
static const char *ld_of[NPAIR] = {"ld", "ld.lld", "ld", "ld.lld"};
static const char *target = "x86-64", *triple = "-triple=x86_64-linux-gnu";
/* What runs an executable, when the host does not: three words before its name. */
static const char *emulator[3] = {"qemu-aarch64", "-L", "/usr/aarch64-linux-gnu"};
static bool own_rt; /* no runtime objects: lowend's own */
static bool emulated;
static bool have[NPAIR];

static const char *tool, *rtmin, *dir;
static char rtstart_o[NPAIR][4400];
static unsigned failures;

[[gnu::format(printf, 1, 2)]] static void say(const char *fmt, ...);
static void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("native_test: ", stdout);
    vprintf(fmt, ap);
    fputc('\n', stdout);
    va_end(ap);
    fflush(stdout);
}

static bool in_path(const char *name) {
    const char *p = getenv("PATH");
    if (!p) return false;
    char buf[4096];
    while (*p) {
        const char *e = strchr(p, ':');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n && n + strlen(name) + 2 < sizeof buf) {
            snprintf(buf, sizeof buf, "%.*s/%s", (int)n, p, name);
            if (access(buf, X_OK) == 0) return true;
        }
        if (!e) break;
        p = e + 1;
    }
    return false;
}

/* Runs argv (argv[0] found through PATH) with stdout and stderr to the files named, the
 * pair's tools in LOWEND_AS and LOWEND_LD (pair < 0: none), and a limit of secs seconds.
 * Returns the wait status, or -1 when it could not start. */
static int run(char *const argv[], const char *out, const char *err, int pair, unsigned secs) {
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int fo = open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644), fe = open(err, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fo < 0 || fe < 0 || dup2(fo, 1) < 0 || dup2(fe, 2) < 0) _exit(126);
        if (pair >= 0 && (setenv("LOWEND_AS", as_of[pair], 1) || setenv("LOWEND_LD", ld_of[pair], 1))) _exit(126);
        signal(SIGALRM, SIG_DFL);
        alarm(secs); /* kept across exec: the child dies of SIGALRM when it runs too long */
        execvp(argv[0], argv);
        _exit(127);
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR) return -1;
    return st;
}

/* "exit N", "killed by SIGNAME" or "timed out" for a wait status. */
static const char *status_text(int st, char buf[64]) {
    if (st == -1) snprintf(buf, 64, "could not start");
    else if (WIFEXITED(st)) snprintf(buf, 64, "exit %d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st) && WTERMSIG(st) == SIGALRM) snprintf(buf, 64, "timed out");
    else if (WIFSIGNALED(st)) snprintf(buf, 64, "killed by signal %d (%s)", WTERMSIG(st), strsignal(WTERMSIG(st)));
    else snprintf(buf, 64, "status %#x", (unsigned)st);
    return buf;
}

static char *slurp(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    *n = 0;
    if (!f) return nullptr;
    size_t cap = 4096;
    char *b = malloc(cap);
    for (size_t k; b && (k = fread(b + *n, 1, cap - *n, f)) > 0;) {
        *n += k;
        if (*n == cap) {
            char *nb = realloc(b, cap *= 2);
            if (!nb) free(b);
            b = nb;
        }
    }
    fclose(f);
    return b;
}

/* Text with every NaN spelling, `-`? `nan` (`:0x` hex)?, made `nan`, in place; its new length. */
static size_t nan_as_one(char *t, size_t n) {
    size_t o = 0;
    for (size_t k = 0; k < n;) {
        size_t m = k + (t[k] == '-');
        if (m + 3 <= n && memcmp(t + m, "nan", 3) == 0) {
            m += 3;
            if (m + 2 < n && t[m] == ':' && t[m + 1] == '0' && t[m + 2] == 'x') {
                m += 3;
                while (m < n && ((t[m] >= '0' && t[m] <= '9') || (t[m] >= 'a' && t[m] <= 'f'))) m++;
            }
            memcpy(t + o, "nan", 3);
            o += 3;
            k = m;
        } else {
            t[o++] = t[k++];
        }
    }
    return o;
}

static bool same_file(const char *a, const char *b, bool nans) {
    size_t na, nb;
    char *x = slurp(a, &na), *y = slurp(b, &nb);
    if (nans && x && y) {
        na = nan_as_one(x, na);
        nb = nan_as_one(y, nb);
    }
    bool same = x && y && na == nb && memcmp(x, y, na) == 0;
    free(x);
    free(y);
    return same;
}

static void show(const char *label, const char *path) {
    size_t n;
    char *b = slurp(path, &n);
    printf("  %s: %.*s%s", label, (int)(n > 2000 ? 2000 : n), b ? b : "", n && b && b[n - 1] != '\n' ? "\n" : "");
    free(b);
}

static uint64_t mix(uint64_t *s) { /* splitmix64 */
    uint64_t z = (*s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

static uint64_t mask(unsigned bits) { return bits >= 64 ? ~0ull : (1ull << bits) - 1; }

static const char *level = "-O0"; /* or -O1, with --O1 */
static bool no_libc;

/* Builds @name of file as exe under pair; 0 built, 1 refused (a function of the module not
 * compiled, as lowend says), 2 failed (lowend caught a fault of its own, or any other end, a file lowend could not read among them). */
static int build(const char *file, const char *name, const char *exe, int pair) {
    char at[300], o[4200], e[4200], st_buf[64];
    snprintf(at, sizeof at, "@%s", name);
    snprintf(o, sizeof o, "%s/b.out", dir);
    snprintf(e, sizeof e, "%s/b.err", dir);
    char *argv[14] = {(char *)tool, "build", "--target", (char *)target, (char *)level};
    int n = 5;
    if (no_libc) argv[n++] = "--libc", argv[n++] = "none";
    argv[n++] = (char *)file, argv[n++] = at, argv[n++] = "-o", argv[n++] = (char *)exe;
    if (!own_rt) argv[n++] = rtstart_o[pair], argv[n++] = (char *)rtmin;
    int st = run(argv, o, e, pair, 60);
    if (st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0) return 0;
    if (st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 1) { /* exit 1 is also a file that does not read */
        size_t len;
        char *why = slurp(e, &len), *nul = why ? memchr(why, 0, len) : nullptr;
        bool refused = why && !nul && len && why[len - 1] == '\n' && (why[len - 1] = 0, strstr(why, ": not compiled: ") && !strstr(why, "(a fault of lowend)"));
        free(why);
        if (refused) return 1;
    }
    say("FAIL build %s %s under %s+%s: %s", file, at, as_of[pair], ld_of[pair], status_text(st, st_buf));
    show("stderr", e);
    failures++;
    return 2;
}

typedef struct {
    unsigned modules, refused, exes, compared, trapped, skipped;
} counts;

/* One generated module: every function that takes and gives the state token. */
enum { K_INTS, K_FLOATS, K_ALL, K_LANES };
static const char *const kind_prefix[] = {"", "f", "a", "l"};

static void one_module(uint64_t seed, counts *c, int kind) {
    g_mod m;
    g_gen_opts o = {.ptr_bits = 64, .ints_only = kind == K_INTS, .floats = kind == K_FLOATS, .lanes = kind == K_LANES, .max_params = seed % 2 ? 10 : 0,
                    .max_results = seed % 2 ? 10 : 0};
    if (g_gen_mod(&m, seed, &o, nullptr) != G_OK) {
        say("FAIL seed %llu: the generator failed", (unsigned long long)seed);
        failures++;
        g_mod_free(&m);
        return;
    }
    char file[4200];
    snprintf(file, sizeof file, "%s/g%s%llu.gir", dir, kind_prefix[kind], (unsigned long long)seed);
    FILE *f = fopen(file, "wb");
    g_filesink fs;
    if (f) g_filesink_init(&fs, f);
    if (!f || g_print_mod(&m, &fs.sink) != G_OK || fclose(f) != 0) {
        say("FAIL cannot write %s", file);
        failures++;
        g_mod_free(&m);
        return;
    }
    bool built_any = false, refused = false;
    uint64_t rs = seed * 0x2545f4914f6cdd1dull;
    for (uint32_t s = 0; s < m.syms.len && !refused; s++) {
        const g_syminfo *si = g_mod_sym(&m, (g_sym){s});
        if (si->kind != G_SK_FUNC) continue;
        const g_ftypeinfo *ft = g_mod_ftypeinfo(&m, (g_ftype){si->ftype});
        bool st_in = false, st_out = false, lanes = false; /* a program takes and prints no lanes; its callees do */
        unsigned bits[MAXP], np = 0;
        bool isf[MAXP];
        for (uint32_t k = 0; k < ft->nparams; k++) {
            g_ty t = g_mod_ftype_param(&m, ft, k);
            lanes |= g_ty_is_lane(t);
            if (t == G_TY_ST) st_in = true;
            else if (np < MAXP) isf[np] = g_ty_is_float(t), bits[np++] = g_ty_bits(t, 64);
        }
        for (uint32_t k = 0; k < ft->nres; k++) st_out |= g_mod_ftype_result(&m, ft, k) == G_TY_ST, lanes |= g_ty_is_lane(g_mod_ftype_result(&m, ft, k));
        if (lanes || !st_in || !st_out || np >= MAXP) continue;

        char exe[NPAIR][4400];
        bool ok[NPAIR] = {0};
        for (int p = 0; p < NPAIR; p++) {
            if (!have[p]) continue;
            snprintf(exe[p], sizeof exe[p], "%s/%s+%s/g%s%llu_%s", dir, as_of[p], ld_of[p], kind_prefix[kind], (unsigned long long)seed,
                     si->name);
            int b = build(file, si->name, exe[p], p);
            if (b == 1) { /* the whole module is compiled: one refusal refuses all its functions */
                refused = true;
                char e[4200];
                snprintf(e, sizeof e, "%s/b.err", dir);
                say("%s: not compiled (counted):", file);
                show("why", e);
                break;
            }
            ok[p] = b == 0;
            c->exes += ok[p];
        }
        if (refused) break;
        built_any = true;

        for (int set = 0; set < NSETS; set++) {
            char text[MAXP][G_TEXT_NUM_MAX], *argv[MAXP + 5];
            g_word words[MAXP + 1] = {0}, res[64];
            uint32_t w = 0, a = 0;
            for (uint32_t k = 0; k < ft->nparams; k++) {
                if (g_mod_ftype_param(&m, ft, k) == G_TY_ST) {
                    words[w++] = (g_word){0, 0};
                    continue;
                }
                unsigned b = bits[a];
                uint64_t v = set == 0 ? 0 : set == 1 ? 1 : set == 2 ? ~0ull : set == 3 ? (a % 2 ? mask(b) >> 1 : 1ull << (b - 1) % 64)
                                                                                         : mix(&rs);
                if (isf[a]) { /* 0, 1, -1, the largest finite or -0, two drawn */
                    uint64_t one = b == 32 ? 0x3f800000 : 0x3ff0000000000000ull, sign = 1ull << (b - 1);
                    v = set == 0 ? 0 : set == 1 ? one : set == 2 ? one | sign : set == 3 ? (a % 2 ? sign : b == 32 ? 0x7f7fffffull : 0x7fefffffffffffffull) : mix(&rs);
                }
                uint64_t vh = 0;
                if (b == 128) { /* 0, 1, -1, MAX or MIN, two halves drawn */
                    vh = set == 0 || set == 1 ? 0 : set == 2 ? ~0ull : set == 3 ? (a % 2 ? ~0ull >> 1 : 1ull << 63) : mix(&rs);
                    if (set == 3) v = a % 2 ? ~0ull : 0;
                }
                v &= mask(b);
                if (isf[a]) g_text_float(text[a], v, b);
                else if (vh) snprintf(text[a], sizeof text[a], "0x%llx%016llx", (unsigned long long)vh, (unsigned long long)v);
                else snprintf(text[a], sizeof text[a], "0x%llx", (unsigned long long)v);
                words[w++] = (g_word){v, vh};
                a++;
            }
            /* a new runner for each case: each executable, and lowend run, start with the data
             * as the module writes it, while a runner keeps what earlier runs wrote */
            g_runner r;
            g_run_out out;
            g_run_limits lim = {100000000, 0, 0};
            if (g_run_init(&r, &m) != G_OK) {
                say("FAIL %s: the interpreter refused the module", file);
                failures++;
                break;
            }
            g_err ran = g_run_call(&r, (g_sym){s}, words, w, res, ft->nres, &lim, &out);
            g_run_free(&r);
            if (ran != G_OK || (out.end != G_RUN_RETURNED && out.end != G_RUN_TRAPPED)) {
                c->skipped++;
                continue;
            }
            int want = out.end == G_RUN_RETURNED ? 0
                       : out.trap != G_NONE     ? g_mod_trapinfo(&m, (g_trap){out.trap})->exit_value & 0xff
                                                : G_RUN_EXIT_NOCODE;
            /* lowend run, once for the four executables */
            char at[300], ro[4200], re[4200], xo[4200], xe[4200], b1[64], b2[64];
            snprintf(at, sizeof at, "@%s", si->name);
            snprintf(ro, sizeof ro, "%s/r.out", dir);
            snprintf(re, sizeof re, "%s/r.err", dir);
            snprintf(xo, sizeof xo, "%s/x.out", dir);
            snprintf(xe, sizeof xe, "%s/x.err", dir);
            uint32_t n = 0;
            argv[n++] = (char *)tool;
            argv[n++] = "run";
            argv[n++] = file;
            argv[n++] = at;
            for (uint32_t k = 0; k < a; k++) argv[n++] = text[k];
            argv[n] = nullptr;
            int rst = run(argv, ro, re, -1, LIMIT_S);
            if (rst == -1 || !WIFEXITED(rst) || WEXITSTATUS(rst) != want) {
                say("FAIL lowend run %s %s: %s, the interpreter here ends with exit %d", file, at, status_text(rst, b1), want);
                show("stderr", re);
                failures++;
                continue;
            }
            for (int p = 0; p < NPAIR; p++) {
                if (!ok[p]) continue;
                for (int k = 0; k < 3; k++) argv[k] = (char *)emulator[k];
                argv[3] = exe[p];
                int xst = run(emulated ? argv : argv + 3, xo, xe, -1, LIMIT_S);
                c->compared++;
                c->trapped += out.end == G_RUN_TRAPPED;
                if (xst != rst || !same_file(xo, ro, true) || !same_file(xe, re, false)) {
                    say("FAIL %s %s under %s+%s: executable %s, lowend run %s", file, at, as_of[p], ld_of[p],
                        status_text(xst, b1), status_text(rst, b2));
                    printf("  again: LOWEND_AS=%s LOWEND_LD=%s %s build --target %s%s %s %s %s -o EXE RT_START.o %s && EXE", as_of[p],
                           ld_of[p], tool, target, no_libc ? " --libc none" : "", level, file, at, rtmin);
                    for (uint32_t k = 0; k < a; k++) printf(" %s", text[k]);
                    printf("\n");
                    show("executable stdout", xo);
                    show("executable stderr", xe);
                    show("lowend run stdout", ro);
                    show("lowend run stderr", re);
                    failures++;
                }
                argv[3] = at;
            }
        }
    }
    c->modules += built_any && !refused;
    c->refused += refused;
    g_mod_free(&m);
}

/* The time limit seen to work: @spin never ends; under a 1 second limit it must die of it. */
static bool limit_works(const char *loop) {
    int p = 0;
    while (p < NPAIR && !have[p]) p++;
    char exe[4200], o[4200], e[4200], b[64];
    snprintf(exe, sizeof exe, "%s/spin", dir);
    snprintf(o, sizeof o, "%s/x.out", dir);
    snprintf(e, sizeof e, "%s/x.err", dir);
    if (build(loop, "spin", exe, p) != 0) return false;
    char *argv[] = {(char *)emulator[0], (char *)emulator[1], (char *)emulator[2], exe, "0", nullptr};
    int st = run(emulated ? argv : argv + 3, o, e, -1, 1);
    if (st == -1 || !WIFSIGNALED(st) || WTERMSIG(st) != SIGALRM) {
        say("FAIL the time limit: @spin of %s ended with %s, not timed out", loop, status_text(st, b));
        return false;
    }
    return true;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fputs("usage: native_test LOWEND RT_MIN.o RT_START.s DIR [--gen N] [--float N] [--all N] [--lanes N] [--loop FILE.gir] [--O1] [--target x86-64|aarch64|x86-64-windows] [--no-libc]\n", stderr);
        return 2;
    }
    tool = argv[1];
    rtmin = argv[2];
    const char *rtstart = argv[3], *loop = "tests/golden/native_loop.gir";
    dir = argv[4];
    unsigned gen = 20, nfl = 0, nall = 0, nlanes = 0;
    for (int i = 5; i < argc; i++) {
        if (!strcmp(argv[i], "--gen") && i + 1 < argc) gen = (unsigned)strtoul(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--float") && i + 1 < argc) nfl = (unsigned)strtoul(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--lanes") && i + 1 < argc) nlanes = (unsigned)strtoul(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--all") && i + 1 < argc) nall = (unsigned)strtoul(argv[++i], nullptr, 10);
        else if (!strcmp(argv[i], "--loop") && i + 1 < argc) loop = argv[++i];
        else if (!strcmp(argv[i], "--O1")) level = "-O1";
        else if (!strcmp(argv[i], "--target") && i + 1 < argc && !strcmp(argv[i + 1], "aarch64")) {
            target = argv[++i];
            triple = "-triple=aarch64-linux-gnu";
            as_of[0] = as_of[1] = "aarch64-linux-gnu-as";
            ld_of[0] = ld_of[2] = "aarch64-linux-gnu-ld";
            emulated = true;
        } else if (!strcmp(argv[i], "--target") && i + 1 < argc && !strcmp(argv[i + 1], "x86-64-windows")) {
            target = argv[++i];
            as_of[0] = as_of[1] = "x86_64-w64-mingw32-as";
            ld_of[0] = ld_of[2] = "x86_64-w64-mingw32-ld";
            emulator[0] = "sh", emulator[1] = "tests/wine.sh", emulator[2] = "--";
            emulated = own_rt = true;
        } else if (!strcmp(argv[i], "--target") && i + 1 < argc && !strcmp(argv[i + 1], "x86-64")) {
            i++; /* as it is */
        } else if (!strcmp(argv[i], "--no-libc")) {
            own_rt = no_libc = true;
        }
        else {
            fprintf(stderr, "native_test: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }
    const char *big = getenv("LOWEND_NATIVE_COUNT");
    if (big && *big) gen = (unsigned)strtoul(big, nullptr, 10);

    struct utsname u;
    if (uname(&u) != 0 || strcmp(u.machine, "x86_64") != 0 || strcmp(u.sysname, "Linux") != 0) {
        say("skipped (not an x86-64 Linux host)");
        return 0;
    }
    bool wine = strcmp(target, "x86-64-windows") == 0;
    const char *runs = wine ? "wine" : emulator[0];
    if (emulated && !in_path(runs)) {
        say("skipped (no %s)", runs);
        return 0;
    }
    mkdir(dir, 0755);
    unsigned npairs = 0;
    for (int p = 0; p < NPAIR; p++) {
        if (!in_path(as_of[p]) || !in_path(ld_of[p])) {
            say("skipped %s+%s (not found)", as_of[p], ld_of[p]);
            continue;
        }
        char sub[4200], o[4200], e[4200], b[64];
        snprintf(sub, sizeof sub, "%s/%s+%s", dir, as_of[p], ld_of[p]);
        mkdir(sub, 0755);
        snprintf(rtstart_o[p], sizeof rtstart_o[p], "%s/rt_start.o", sub);
        snprintf(o, sizeof o, "%s/a.out", dir);
        snprintf(e, sizeof e, "%s/a.err", dir);
        char *gnu[] = {(char *)as_of[p], "-o", rtstart_o[p], (char *)rtstart, nullptr};
        char *llvm[] = {"llvm-mc", (char *)triple, "-filetype=obj", "-o", rtstart_o[p], (char *)rtstart, nullptr};
        int st = own_rt ? 0 : run(p < 2 ? gnu : llvm, o, e, -1, 60);
        if (st == -1 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            say("FAIL assembling %s with %s: %s", rtstart, as_of[p], status_text(st, b));
            show("stderr", e);
            return 1;
        }
        have[p] = true;
        npairs++;
    }
    if (!npairs) {
        say("skipped (no assembler and linker pair)");
        return 0;
    }
    if (!wine && !limit_works(loop)) return 1; /* under wine.sh the limit is the shell's, not the program's */

    counts c = {0};
    for (uint64_t seed = 1; seed <= gen; seed++) one_module(seed, &c, K_INTS);
    for (uint64_t seed = 1; seed <= nfl; seed++) one_module(seed, &c, K_FLOATS);
    for (uint64_t seed = 1; seed <= nall; seed++) one_module(seed, &c, K_ALL);
    for (uint64_t seed = 1; seed <= nlanes; seed++) one_module(seed, &c, K_LANES);
    gen += nfl + nall + nlanes; /* the floors count every kind */

    say("%u modules built (%u not compiled), %u executables under %u pairs, %u runs compared with lowend run "
        "(%u of them traps), %u skipped (the interpreter did not end them); data after a run not compared",
        c.modules, c.refused, c.exes, npairs, c.compared, c.trapped, c.skipped);
    /* the floors: an empty run must not pass */
    if (c.modules < gen * 3 / 4 || c.compared < gen * 20 * npairs / NPAIR || c.trapped < gen * npairs / NPAIR) {
        say("FAIL below the floors: at least %u modules, %u runs compared, %u of them traps", gen * 3 / 4,
            gen * 20 * npairs / NPAIR, gen * npairs / NPAIR);
        failures++;
    }
    if (failures) {
        say("%u failure(s)", failures);
        return 1;
    }
    say("ok: generated modules give lowend run's results, trap texts and exit values under every pair");
    return 0;
}
