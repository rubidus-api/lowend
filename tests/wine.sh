#!/bin/sh
# wine.sh - runs a Windows program for the tests: sh tests/wine.sh -- PROGRAM.exe [ARG]...
# Its output comes with the line ends of Linux (the C library writes CR LF), its exit status is the
# program's. The Windows it sees is one of the tests' own, made on first use and kept (LOWEND_WINE says
# where); nothing of the user's is touched. It is in /tmp whatever TMPDIR says: in a folder that gives new files
# its own access rights, wine does not find the server it has just started, and no Windows can be made.
set -u
[ "${1-}" = -- ] && shift
tmpdir=${TMPDIR:-/tmp}
WINEPREFIX=${LOWEND_WINE:-/tmp/lowend-wine-$(id -u)}
unset TMPDIR    # wine 10.0 dies of "free(): invalid pointer" (exit 134) whenever it is set
export LC_ALL=C.UTF-8 WINEPREFIX WINEDEBUG=-all DISPLAY='' XDG_RUNTIME_DIR="$WINEPREFIX" WINEDLLOVERRIDES='mscoree,mshtml='
if [ ! -e "$WINEPREFIX/lowend-ready" ]; then
    mkdir -p "$WINEPREFIX" || exit 125
    ( flock 9; [ -e "$WINEPREFIX/lowend-ready" ] || { (ulimit -t unlimited; wine wineboot -i) >/dev/null 2>&1 && : >"$WINEPREFIX/lowend-ready"; } ) 9>"$WINEPREFIX/lock"
    [ -e "$WINEPREFIX/lowend-ready" ] || { echo "wine.sh: no Windows could be made in $WINEPREFIX" >&2; exit 125; }
fi
[ $# -gt 0 ] || exit 0
# One server serves every run in this Windows, and the first run would start it under its own limit of CPU
# time: at the end of that the server dies, and all that run then end with exit 0 and no output. So it is started
# here without one, which needs a caller that sets the soft limit alone (ulimit -S -t).
(ulimit -S -t unlimited; exec wineserver -p60) >/dev/null 2>&1 </dev/null
t=$(mktemp -d "$tmpdir/lowend-run.XXXXXX") || exit 125
wine "$@" >"$t/out" 2>"$t/err" </dev/null; rc=$?
tr -d '\r' <"$t/out"
tr -d '\r' <"$t/err" >&2
rm -rf "$t"
exit $rc
