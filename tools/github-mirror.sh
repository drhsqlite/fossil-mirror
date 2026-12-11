#!/bin/sh
# Usage: github-mirror.sh FOSSIL WORK REPO [URL]
# Clones the Git mirror at URL into WORK/mirror.git, unless
# WORK/mirror.git exists, and lists the check-ins of REPO that the refs of
# the mirror don't reach.  URL is the GitHub mirror of Fossil unless given,
# and REPO is a clone of the Fossil repository the mirror is made from.
fossil=$1
work=$2
repo=$3
url=${4:-https://github.com/drhsqlite/fossil-mirror}
mirror=$work/mirror.git

mkdir -p "$work" || exit 2
if [ ! -d "$mirror" ]; then
  git clone --quiet --bare --filter=blob:none "$url" "$mirror" || exit 2
fi

# "fossil git export" ends each commit message with the check-in hash.
git -C "$mirror" log --all --format=%b |
  sed -n 's/^FossilOrigin-Name: //p' | sort > "$work/in-mirror"

# Check-ins newer than the mirror's newest commit aren't exported yet.
newest=$(git -C "$mirror" log --all --format=%ct | sort -n | tail -1)
"$fossil" sql --readonly -R "$repo" "
  SELECT blob.uuid FROM event, blob
   WHERE event.type='ci' AND blob.rid=event.objid
     AND event.mtime <= julianday($newest, 'unixepoch')" |
  sort > "$work/in-fossil"

comm -13 "$work/in-mirror" "$work/in-fossil" > "$work/missing"
echo "check-ins in REPO: $(wc -l < "$work/in-fossil")"
echo "check-ins the mirror's refs reach: $(wc -l < "$work/in-mirror")"
echo "check-ins the mirror doesn't have: $(wc -l < "$work/missing")"
echo "the first three of the missing check-ins (all are in $work/missing):"
head -3 "$work/missing"
