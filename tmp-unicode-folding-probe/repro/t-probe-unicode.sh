#!/bin/sh
# Commit Ärger.txt and ärger.txt, then open the repository in a
# directory that nocase-fs.so makes case-insensitive.  Fossil folds only
# A to Z, so only the probe can find that the two names are one file.
# Usage: t-probe-unicode.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
echo upper > Ärger.txt; echo lower > ärger.txt
"$FX" add Ärger.txt ärger.txt >/dev/null 2>&1
"$FX" commit -m add >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO "$FX" open ../r.fossil > ../out.txt 2>&1
echo "open exit $?"
grep -i -A3 'same file' ../out.txt
printf 'files on disk: '; ls | grep -v '^.fslckout$' | tr '\n' ' '
echo
ls -a | grep -c 'fossil-name-probe' | sed 's/^/probe directories left: /'
rm -rf "$T"
