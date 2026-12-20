#!/bin/sh
# A branch renames README to readme, a change of case only.  In a
# directory that nocase-fs.so makes case-insensitive, update to that
# branch, first with README unedited and then with README edited.  The
# file must keep its content.  The shim stores names lower-cased.
# Usage: t-update-rename.sh FOSSIL_BINARY NOCASE_SHIM
FX=${1:?fossil binary}
SO=${2:?nocase-fs.so}
T=$(mktemp -d)
export FOSSIL_HOME=$T FOSSIL_USER=test
cd "$T" || exit 1
"$FX" new r.fossil >/dev/null
mkdir w && cd w || exit 1
"$FX" open ../r.fossil >/dev/null
printf 'one\ntwo\nthree\n' > README; "$FX" add README >/dev/null
"$FX" commit -m base >/dev/null 2>&1
"$FX" mv README readme --hard >/dev/null 2>&1
printf 'one\ntwo\nthree\nfour\n' > readme
"$FX" commit -m "rename README to readme" --branch side >/dev/null 2>&1
for edit in no yes; do
  rm -rf "$T/w2"; mkdir "$T/w2" && cd "$T/w2" || exit 1
  export NOCASE_ROOT=$T/w2 LD_PRELOAD=$SO
  "$FX" open ../r.fossil trunk >/dev/null 2>&1
  if [ $edit = yes ]; then
    unset LD_PRELOAD
    printf 'zero\none\ntwo\nthree\n' > readme
    export LD_PRELOAD=$SO
  fi
  "$FX" update side > ../out.txt 2>&1
  echo "update with README edited=$edit: exit $?"
  grep -i 'same file\|ERROR\|CONFLICT' ../out.txt
  unset LD_PRELOAD NOCASE_ROOT
  echo "readme: $(cat readme 2>&1 | tr '\n' ' ')"
  LD_PRELOAD=$SO NOCASE_ROOT=$T/w2 "$FX" changes 2>&1
done
rm -rf "$T"
