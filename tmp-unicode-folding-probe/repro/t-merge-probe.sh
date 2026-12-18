#!/bin/sh
# Trunk adds README and a branch adds readme.  Open trunk in a directory
# that nocase-fs.so makes case-insensitive, merge the branch, and report
# whether README was overwritten or mode.sh made executable.
# Usage: t-merge-probe.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
echo base > base.txt; echo mode > mode.sh
"$FX" add base.txt mode.sh >/dev/null
"$FX" commit -m base >/dev/null 2>&1
chmod +x mode.sh
echo lower > readme; "$FX" add readme >/dev/null
"$FX" commit -m "add readme" --branch side >/dev/null 2>&1
"$FX" update trunk >/dev/null 2>&1
echo upper > README; "$FX" add README >/dev/null
"$FX" commit -m "add README" >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
export NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO
"$FX" open ../r.fossil trunk >/dev/null 2>&1
test ! -x mode.sh || exit 1
"$FX" merge side > ../out.txt 2>&1
rc=$?
echo "merge exit $rc"
grep -i -A2 'same file' ../out.txt || exit 1
printf 'mode.sh executable after failed merge: '
if test -x mode.sh; then echo yes; else echo no; fi
[ "$rc" -ne 0 ] && [ ! -x mode.sh ] || exit 1
unset LD_PRELOAD NOCASE_ROOT
# The shim stores names in lower case, so README is on disk as readme.
printf 'README (stored as readme) holds: '; cat readme
rm -rf "$T"
