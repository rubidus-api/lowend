/* example.c - the smallest front end of lowend: G-IR text from a file, assembly to stdout.
 *
 *     cc -Iinclude docs/manual/example.c build/liblowend.a -o example
 *     ./example add.gir > add.s
 */
#include "lowend.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv) {
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!f) {
        fputs("usage: example FILE.gir\n", stderr);
        return 2;
    }
    static char gir[1 << 20];
    size_t len = fread(gir, 1, sizeof gir, f);
    fclose(f);

    lowend_options opt = {0};
    opt.size = sizeof opt;
    opt.level = 1;
    opt.file_name = argv[1];

    lowend_result r;
    lowend_status st = lowend_assemble(gir, len, &opt, &r);
    if (st == LOWEND_OK) fwrite(r.text, 1, r.len, stdout);
    else fputs(r.messages ? r.messages : "out of memory\n", stderr);
    lowend_result_free(&r);
    return st == LOWEND_OK ? 0 : 1;
}
