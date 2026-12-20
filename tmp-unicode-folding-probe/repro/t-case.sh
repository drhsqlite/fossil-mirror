#!/bin/sh
# Add files whose names differ only in non-ASCII letter case, then check
# the check-out out again into a new directory.  On Linux the names do
# not collide, so the check after checkout should print nothing.
FX=${1:?fossil binary}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
mkdir -p dir/子目录
echo 1 > Ärger.txt; echo 2 > ärger.txt; echo 3 > dir/子目录/文件.txt
echo 4 > README; echo 5 > readme
"$FX" add Ärger.txt ärger.txt dir README readme 2>&1 | grep -v '^ADDED'
"$FX" commit -m add >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
echo "-- open in a new directory:"
"$FX" open ../r.fossil 2>&1 | grep -i 'warning' || echo "(no warnings)"
ls | sort | tr '\n' ' '; echo
rm -rf "$T"
