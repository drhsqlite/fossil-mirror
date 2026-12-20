#!/bin/sh
# Run the reproducers for the file-system name probe against one fossil
# binary.  Builds the two LD_PRELOAD shims in a temporary directory.
# Usage: run.sh FOSSIL_BINARY
FX=${1:?fossil binary}
FX=$(cd "$(dirname "$FX")" && pwd)/$(basename "$FX")
HERE=$(cd "$(dirname "$0")" && pwd)
exec </dev/null
SO=$(mktemp -d)
cc -shared -fPIC -o "$SO/nocase-fs.so" "$HERE/nocase-fs.c" -ldl || exit 1
cc -shared -fPIC -o "$SO/nfd-readdir.so" "$HERE/nfd-readdir.c" -ldl || exit 1
for t in t-probe t-probe-unicode t-merge-probe t-merge-rename t-mv-rename \
         t-update-rename; do
  echo "== $t"
  sh "$HERE/$t.sh" "$FX" "$SO/nocase-fs.so"
done
echo "== t-nfd"
sh "$HERE/t-nfd.sh" "$FX" "$SO/nfd-readdir.so"
echo "== t-case"
sh "$HERE/t-case.sh" "$FX"
rm -rf "$SO"
