#!/bin/sh
#
# Usage: github-mirror.sh FOSSIL WORK REPO [URL]
#
# Clone the Git mirror at URL into WORK/mirror.git and list the
# check-ins of REPO unreachable by branches and tags of the mirror.
#
# If WORK/mirror.git exists, the script uses it instead.
#
# FOSSIL is the fossil binary that reads REPO.
# URL is the GitHub mirror of Fossil unless given.
# REPO is a clone of the Fossil repository being mirrored.

fossil=$1
work=$2
repo=$3
url=${4:-https://github.com/drhsqlite/fossil-mirror}
mirror=$work/mirror.git

mkdir -p "$work" || exit 2
if [ ! -d "$mirror" ]; then
  git clone --quiet --bare --filter=blob:none "$url" "$mirror" || exit 2
fi

# Warn if the mirror directory has two Git repositories, because that
# almost certainly means we have a normal .git repo and also a bare repo.
# A bare repo is made by "git clone --bare" or "git clone --mirror" and
# has HEAD, objects/ and refs/ in its top directory and no .git.
if [ -d "$mirror/.git" ] && [ -f "$mirror/HEAD" ] &&
   [ -d "$mirror/objects" ] && [ -d "$mirror/refs" ]; then
  echo "warning: $mirror is a bare Git repository with a second"
  echo "repository in .git.  These counts are of the one in .git."
fi

# "fossil git export" ends each commit message with the check-in hash.
# A "git clone --mirror" also has GitHub's refs/pull/, which Fossil export
# doesn't create, so only branches and tags are read.
git -C "$mirror" log --branches --tags --format=%b |
  sed -n 's/^FossilOrigin-Name: //p' | sort > "$work/commits"
sort -u "$work/commits" > "$work/in-mirror"

# Skip check-ins made after the mirror's newest commit because they haven't
# been exported yet.  Allow one second of slack, because Git doesn't keep
# fractions of a second but Fossil does, so a check-in can look slightly
# newer than its own commit and would be skipped by mistake.
newest=$(git -C "$mirror" log --branches --tags --format=%ct |
  sort -n | tail -1)
"$fossil" sql --readonly -R "$repo" "
  SELECT blob.uuid FROM event, blob
   WHERE event.type='ci' AND blob.rid=event.objid
     AND event.mtime < julianday($newest + 1, 'unixepoch')" |
  sort > "$work/in-fossil"

comm -13 "$work/in-mirror" "$work/in-fossil" > "$work/missing"
commits=$(wc -l < "$work/commits")
reached=$(wc -l < "$work/in-mirror")
missing=$(wc -l < "$work/missing")
echo "check-ins in REPO: $(wc -l < "$work/in-fossil")"
echo "check-ins the mirror's refs reach: $reached"
if [ "$commits" -ne "$reached" ]; then
  echo "commits that repeat one of those check-ins: $((commits - reached))"
fi
echo "check-ins the mirror doesn't have: $missing"
if [ "$missing" -gt 0 ]; then
  echo "the first three of them (all are in $work/missing):"
  head -3 "$work/missing"
fi
