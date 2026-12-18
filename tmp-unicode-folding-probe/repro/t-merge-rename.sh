#!/bin/sh
# A branch renames README to readme, a change of case only.  Merge it in
# a directory that nocase-fs.so makes case-insensitive: the merge must
# not be refused as a collision, and the file must keep its content.
# Usage: t-merge-rename.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
echo text > README; "$FX" add README >/dev/null
"$FX" commit -m base >/dev/null 2>&1
"$FX" mv README readme --hard >/dev/null 2>&1
"$FX" commit -m "rename README to readme" --branch side >/dev/null 2>&1
"$FX" update trunk >/dev/null 2>&1
echo other > other.txt; "$FX" add other.txt >/dev/null
"$FX" commit -m "add other" >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
export NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO
"$FX" open ../r.fossil trunk >/dev/null 2>&1
"$FX" merge side > ../out.txt 2>&1
echo "merge exit $?"
grep -i 'same file\|RENAME\|ERROR' ../out.txt
echo "readme: $(cat readme 2>&1)"
"$FX" changes 2>&1
unset LD_PRELOAD NOCASE_ROOT
rm -rf "$T"
