#!/bin/sh
# Commit README and readme, then open the repository in a directory that
# nocase-fs.so makes case-insensitive. Also deny probe-directory creation.
# Usage: t-probe.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
echo upper > README; echo lower > readme; echo plain > other.txt
"$FX" add README readme other.txt >/dev/null 2>&1
"$FX" commit -m add >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO "$FX" open ../r.fossil > ../out.txt 2>&1
echo "open exit $?"
grep -i -A3 'same file\|did not keep' ../out.txt
printf 'files on disk: '; ls | grep -v '^.fslckout$' | tr '\n' ' '
echo
printf 'readme holds: '; cat readme 2>/dev/null || echo "(none)"
ls -a | grep -c 'fossil-name-probe' | sed 's/^/probe directories left: /'
cd .. && mkdir w3 && cd w3 || exit 1
NOCASE_ROOT=$T/w3 LD_PRELOAD=$SO DENY_PROBE_MKDIR=1 \
  "$FX" open ../r.fossil > ../denied.txt 2>&1
rc=$?
printf 'probe directory denied: open exit %s\n' "$rc"
grep 'cannot create.*fossil-name-probe-' ../denied.txt || exit 1
printf 'checkout files after denial: '
find . -maxdepth 1 -type f ! -name .fslckout -print
printf '\n'
[ "$rc" -ne 0 ] && [ -z "$(find . -maxdepth 1 -type f ! -name .fslckout -print)" ] || exit 1
rm -rf "$T"
