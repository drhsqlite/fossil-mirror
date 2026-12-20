#!/bin/sh
# Check out files named with U+00E4 while readdir() reports the names in
# decomposed form, as HFS+ does.
FX=${1:?fossil binary}
SO=${2:?readdir shim}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
echo 1 > Ärger.txt; echo 2 > härte.txt; echo 3 > plain.txt
"$FX" add Ärger.txt härte.txt plain.txt >/dev/null 2>&1
"$FX" commit -m add >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
LD_PRELOAD=$SO "$FX" open ../r.fossil 2>&1 | grep -i warning || echo "(no warnings)"
rm -rf "$T"
