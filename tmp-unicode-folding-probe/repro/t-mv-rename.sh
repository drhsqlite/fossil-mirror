#!/bin/sh
# Rename README to readme, and ä.txt to Ä.txt, with "fossil mv --hard"
# and case-sensitive off, in a directory that nocase-fs.so makes
# case-insensitive.  Each file must keep its content.  The shim stores
# names lower-cased, so the listing shows readme and ä.txt.
# Usage: t-mv-rename.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
L=$(printf '\303\244.txt')
U=$(printf '\303\204.txt')
echo text > README; echo umlaut > "$L"
"$FX" add README "$L" >/dev/null 2>&1
"$FX" commit -m base >/dev/null 2>&1
cd .. && mkdir w2 && cd w2 || exit 1
export NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO
"$FX" open ../r.fossil >/dev/null 2>&1
"$FX" settings case-sensitive off >/dev/null
for pair in "README readme" "$L $U"; do
  set -- $pair
  "$FX" mv --hard "$1" "$2" > ../out.txt 2>&1
  echo "mv $1 $2: exit $?"
  grep -v '^RENAME\|^MOVED_FILE' ../out.txt
done
unset LD_PRELOAD NOCASE_ROOT
for f in *; do echo "$f: $(cat "$f")"; done
LD_PRELOAD=$SO NOCASE_ROOT=$T/w2 "$FX" changes 2>&1
rm -rf "$T"
