/* win_host_test.c - lowend.exe on Windows: names of files, the command line, the tools it starts.
 *
 *   win_host_test.exe LOWEND.EXE [BIN]     in a directory it may write to
 *
 * Works in a folder whose name holds blanks, Korean and what cmd and quoting trip over. The assembler
 * and the linker are copies of this very program, which write down how they were called: each argument,
 * the environment and what stdin gives; so no other tool is needed. With BIN, a folder that has as.exe,
 * ld.exe, llvm-mc.exe and ld.lld.exe for Windows (MSYS2's, say), each pair builds a program too, which is
 * then run. Run by wine in `make test-win`,
 * and by tests/win_bundle.py on Windows itself. Built with mingw's gcc -municode. */
#include <fcntl.h>
#include <io.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>

static char *u8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = malloc((size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
    return s;
}
static char *slurp(const wchar_t *path, size_t *n) {
    static char empty[1];
    FILE *f = _wfopen(path, L"rb");
    *n = 0;
    if (!f) return empty;
    char *b = malloc(1 << 20);
    *n = fread(b, 1, (1 << 20) - 1, f);
    b[*n] = 0;
    fclose(f);
    return b;
}

/* ---- the assembler and the linker ----------------------------------------------------------- */
static int tool(const wchar_t *name, int argc, wchar_t **argv) {
    bool as = name[0] == L'a';
    if (argc == 2 && wcscmp(argv[1], L"--version") == 0) {
        puts(as ? "GNU assembler (GNU Binutils) 2.44\nThis assembler was configured for a target of `x86_64-w64-mingw32'." : "GNU ld (GNU Binutils) 2.44");
        return 0;
    }
    if (wcsstr(name, L"fail")) {
        for (int k = 0; k < 20000; k++) printf("wrong %d\n", k); /* more than a pipe holds */
        return 3;
    }
    FILE *out = NULL;
    for (int k = 1; k + 1 < argc; k++)
        if (wcscmp(argv[k], L"-o") == 0) out = _wfopen(argv[k + 1], L"wb");
    if (!out) return 9;
    fprintf(out, "%s:\n", as ? "as" : "ld");
    for (int k = 1; k < argc; k++) fprintf(out, "[%s]\n", u8(argv[k]));
    for (wchar_t *e = GetEnvironmentStringsW(); *e; e += wcslen(e) + 1) fprintf(out, "env %s\n", u8(e));
    fprintf(out, "stdin %d\n", getchar());
    for (int k = 1; !as && k < argc; k++) { /* the linker shows what the assembler wrote */
        size_t n, l = wcslen(argv[k]);
        if (l > 5 && wcscmp(argv[k] + l - 5, L".lw.o") == 0) fputs(slurp(argv[k], &n), out);
    }
    fclose(out);
    return 0;
}

/* ---- the test ------------------------------------------------------------------------------- */
static unsigned checks, bad;
static wchar_t lowend[4096];
static char *said; /* stdout and stderr of the last run */
static size_t saidn;

static void check(bool ok, const char *what) {
    checks++;
    if (ok) return;
    bad++;
    printf("win_host: FAIL %s; it said: %.600s\n", what, said ? said : "");
}

/* a program with the rest of the command line as given; its exit status */
static int start(const wchar_t *exe, const wchar_t *rest) {
    wchar_t line[8192];
    swprintf(line, 8192, L"\"%ls\" %ls", exe, rest);
    SECURITY_ATTRIBUTES sa = {.nLength = sizeof sa, .bInheritHandle = TRUE};
    HANDLE o = CreateFileW(L"said", GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS, 0, NULL);
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = NULL, .hStdOutput = o, .hStdError = o};
    PROCESS_INFORMATION pi;
    DWORD st = 999;
    if (CreateProcessW(exe, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 60000);
        GetExitCodeProcess(pi.hProcess, &st);
        CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    }
    CloseHandle(o);
    said = slurp(L"said", &saidn);
    return (int)st;
}
static int run(const wchar_t *rest) { return start(lowend, rest); }
static bool says(const wchar_t *part) { return strstr(said, u8(part)) != NULL; }
static bool gone(const wchar_t *p) { return GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES; }

int wmain(int argc, wchar_t **argv) {
    wchar_t self[4096], here[4096], tools[4200], v[8192];
    GetModuleFileNameW(NULL, self, 4096);
    const wchar_t *name = wcsrchr(self, L'\\') + 1;
    if (wcsncmp(name, L"as", 2) == 0 || wcsncmp(name, L"ld", 2) == 0) return tool(name, argc, argv);
    wchar_t bin[4096] = L"";
    if (argc < 2 || argc > 3 || !GetFullPathNameW(argv[1], 4096, lowend, NULL) || (argc == 3 && !GetFullPathNameW(argv[2], 4096, bin, NULL))) return 2;
    static const wchar_t dir[] = L"일하는 곳 & (1) %TEMP% ^'é";
    CreateDirectoryW(dir, NULL);
    if (!SetCurrentDirectoryW(dir) || !GetCurrentDirectoryW(4096, here)) return 2;
    CreateDirectoryW(L"도구 모음", NULL);
    swprintf(tools, 4200, L"%ls\\도구 모음", here);
    static const wchar_t *const copies[] = {L"도구 모음\\as.exe", L"도구 모음\\ld.exe", L"도구 모음\\as fail.exe"};
    for (int k = 0; k < 3; k++) CopyFileW(self, copies[k], FALSE);
    FILE *f = _wfopen(L"프로 그램.gir", L"wb");
    fputs("gir 1 ptrbits=64\n\nfunc @f(%a: i64, $s) -> (i64, st) {\n  return %a, $s\n}\n", f);
    fclose(f);

    check(run(L"check \"프로 그램.gir\"") == 0 && saidn == 0, "check");
    check(run(L"run \"프로 그램.gir\" @f -7") == 0 && strcmp(said, "-7\n") == 0, "run, and a line end of one byte");
    check(run(L"check \"없는 파일.gir\"") != 0 && says(L"없는 파일.gir: "), "a file that is not there, by its name");
    check(run(L"asm --target x86-64-windows \"프로 그램.gir\"") == 0 && saidn > 100 && !strchr(said, '\r'), "asm");
    size_t n;
    char *text = _strdup(said);
    check(run(L"asm --target x86-64-windows \"프로 그램.gir\" -o 글.s") == 0 && strcmp(slurp(L"글.s", &n), text) == 0, "asm to a file");

    /* the tools by a path, .exe left out; what they are given; the files in between gone */
    static const wchar_t build[] = L"build --target x86-64-windows \"프로 그램.gir\" @f -o \"결과 물.exe\"";
    swprintf(v, 8192, L"%ls\\as", tools), SetEnvironmentVariableW(L"LOWEND_AS", v);
    swprintf(v, 8192, L"%ls/ld.exe", tools), SetEnvironmentVariableW(L"LOWEND_LD", v);
    SetEnvironmentVariableW(L"SECRET", L"1");
    swprintf(v, 8192, L"%ls \"q \\\"x\\\" \\\\\" \"\" \"b\\c d\\\\\\\\\" \"c\\\\\\\"d\" %%PATH%% *", build);
    check(run(v) == 0 && says(L"lowend: built 결과 물.exe with GNU as 2.44 (") && says(L"도구 모음\\as.exe"), "build with tools given by path");
    char *got = slurp(L"결과 물.exe", &n), *as = strstr(got, "as:\n");
    check(strncmp(got, "ld:\n[-m]\n[i386pep]\n", 19) == 0 && strstr(got, u8(L"[-o]\n[결과 물.exe]\n[결과 물.exe.lw.o]\n[q \"x\" \\]\n[]\n[b\\c d\\\\]\n[c\\\"d]\n[%PATH%]\n[*]\n[결과 물.exe.lw.a]\n")), "the arguments of the linker");
    if (bad) printf("%s\n", got);
    check(as && strstr(as, u8(L"[-o]\n[결과 물.exe.lw.o]\n[결과 물.exe.lw.s]\n")), "the arguments of the assembler");
    swprintf(v, 8192, L"[--debug-prefix-map=%ls=.]\n", here);
    check(as && strstr(as, u8(v)), "the working directory left out of the object");
    check(strstr(got, "env LC_ALL=C\n") && strstr(got, "stdin -1\n") && !strstr(got, "SECRET") && !strstr(got, "LOWEND_"), "the environment and stdin of the tools");
    check(gone(L"결과 물.exe.lw.s") && gone(L"결과 물.exe.lw.o") && gone(L"결과 물.exe.lw.a"), "the files in between");

    /* along PATH: a name that is not absolute is passed over */
    SetEnvironmentVariableW(L"LOWEND_AS", NULL), SetEnvironmentVariableW(L"LOWEND_LD", NULL);
    swprintf(v, 8192, L"도구 모음;C:\\nowhere;;%ls", tools), SetEnvironmentVariableW(L"PATH", v);
    check(run(build) == 0 && says(L"도구 모음\\ld.exe"), "build with tools along PATH");
    SetEnvironmentVariableW(L"PATH", L"도구 모음");
    check(run(build) == 4 && says(L"no assembler (x86_64-w64-mingw32-as, llvm-mc) along PATH"), "no assembler");

    /* one that fails after much output, one that is no program, one that is not there */
    swprintf(v, 8192, L"%ls\\ld", tools), SetEnvironmentVariableW(L"LOWEND_LD", v);
    swprintf(v, 8192, L"%ls\\as fail", tools), SetEnvironmentVariableW(L"LOWEND_AS", v);
    check(run(build) == 4 && says(L"GNU as refused 결과 물.exe.lw.s; it said: wrong 0\r\nwrong 1\r\n") && saidn < 5000, "an assembler that fails");
    swprintf(v, 8192, L"%ls\\프로 그램.gir", here), SetEnvironmentVariableW(L"LOWEND_AS", v);
    check(run(build) == 4 && says(L"could not start ") && says(L"not a program for this Windows"), "a file that is no program");
    swprintf(v, 8192, L"%ls\\없다", here), SetEnvironmentVariableW(L"LOWEND_AS", v);
    check(run(build) == 4 && says(L"없다 (LOWEND_AS) is not an executable file"), "a tool that is not there");

    static const wchar_t *const pairs[2][2] = {{L"as", L"ld"}, {L"llvm-mc", L"ld.lld"}};
    for (int k = 0; *bin && k < 4; k++) {
        swprintf(v, 8192, L"%ls\\%ls", bin, pairs[k % 2][0]), SetEnvironmentVariableW(L"LOWEND_AS", v);
        swprintf(v, 8192, L"%ls\\%ls", bin, pairs[k / 2][1]), SetEnvironmentVariableW(L"LOWEND_LD", v);
        DeleteFileW(L"결과 물.exe");
        BOOL lost = FALSE; /* GNU tools read names in the code page of the system, and ours may hold no Korean */
        if (GetACP() != CP_UTF8) WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, L"결과 물", -1, NULL, 0, NULL, &lost);
        if (lost && k < 3) {
            check(run(build) == 4 && says(L"which lacks a letter of 결과 물.exe"), "a name the GNU tools cannot read");
            continue;
        }
        check(run(build) == 0, "build with the real tools");
        printf("win_host: %s", said);
        check(start(L"결과 물.exe", L"-7") == 0 && strcmp(said, "-7\r\n") == 0, "the program built");
    }

    if (bad) return printf("win_host: %u of %u checks failed\n", bad, checks), 1;
    printf("win_host: ok (%u checks)\n", checks);
    return 0;
}
