#!/bin/sh
# Time an "update" that changes one file, and an "open", in a check-out
# with N non-ASCII file names.  Given nocase-fs.so, also time an "open"
# in a directory that the shim makes case-insensitive.
# Usage: t-time.sh FOSSIL_BINARY [N [NOCASE_SHIM]]
FX=${1:?fossil binary}
N=${2:-20000}
SO=$3
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
now() { date +%s.%N; }
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
mkdir d
i=0
while [ $i -lt "$N" ]; do
  echo $i > "d/fichier-é-$i.txt"
  i=$((i+1))
done
echo one > plain.txt
"$FX" add d plain.txt >/dev/null 2>&1
"$FX" commit -m base >/dev/null 2>&1
echo two > plain.txt
"$FX" commit -m edit >/dev/null 2>&1
"$FX" update prev >/dev/null 2>&1
s=$(now); "$FX" update trunk >/dev/null 2>&1; e=$(now)
awk -v s="$s" -v e="$e" -v n="$N" \
  'BEGIN{printf "update of one file, %d non-ASCII names: %.1f s\n", n, e-s}'
cd .. && mkdir w2 && cd w2 || exit 1
s=$(now); "$FX" open ../r.fossil >/dev/null 2>&1; e=$(now)
awk -v s="$s" -v e="$e" -v n="$N" \
  'BEGIN{printf "open, %d non-ASCII names: %.1f s\n", n, e-s}'
if [ -n "$SO" ]; then
  cd .. && mkdir w3 && cd w3 || exit 1
  s=$(now)
  NOCASE_ROOT=$T/w3 LD_PRELOAD=$SO "$FX" open ../r.fossil >/dev/null 2>&1
  e=$(now)
  awk -v s="$s" -v e="$e" -v n="$N" 'BEGIN{printf \
    "open in a case-insensitive directory, %d non-ASCII names: %.1f s\n", \
    n, e-s}'
fi
cd / && rm -rf "$T"
