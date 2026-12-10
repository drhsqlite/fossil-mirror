# Fixing Git mirrors made by Fossil 2.28 or earlier

Dan Shearer  
December 2026


A Git mirror maintained by regular pushes from `fossil git export` of Fossil
2.28 or earlier will have problems. This document contains the steps needed to
reconstruct the most correct mirror possible.

Mirrors made before 2.29 are likely:

* Oversized, because Fossil 2.28 and earlier don't repack the mirror directory.
  For example, the Fossil mirror on GitHub was 13 times its repacked size, and
  the the SQLite mirror 4 times larger.
* Incomplete, because of several Fossil bugs mapping the Fossil data model to
  Git. Percentagewise this is unlikely to be high: the SQLite mirror was
  missing 213 check-ins out of 38,202, and the Fossil mirror 242 out of 21,454.
  Nevertheless, this is not acceptable.

In addition, any Git mirror which is round-tripping into Fossil at any time
will lose data by definition, because Git has many data loss modes by design,
whereas Fossil chooses to keep all history.

A companion document
[discussed Git's lossy data model](./fossil-vs-git-lossy-data-model.md),
how it relates to Fossil and what can be done to limit the damage.

## Cause of the size bloat

The inflated size is due to poor delta compression. A full
`git clone --mirror` of the [SQLite mirror](https://github.com/sqlite/sqlite),
made on 2026-12-09, was 604 MiB as opposed to 147 MiB after `git repack -adf`.

The mirror directory is a Git repository on the machine that runs `fossil git
export`. Fossil writes each batch of check-ins to it through `git fast-import`,
then pushes it to the remote git repo (eg GitHub.) Every `git fast-import` run
adds one pack with little delta compression. Fossil 2.28 and earlier don't
repack the mirror directory, so the packs accumulate. Later versions run `git
repack -adf --keep-unreachable` on a new mirror directory and on one with more
than 20 packs.

The repack happens on the machine that runs the export. `git push` sends
only the objects the remote repository doesn't have yet, so it doesn't
replace the packs GitHub stored from earlier pushes. Thus (as two highly
visible examples) both the Fossil and the SQLite mirrors stayed bloated.

## Causes of the missing check-ins

The missing check-ins have four causes. The script `github-mirror.sh` listed
further down counted the following in drh's official GitHub Fossil & SQLite
mirrors in December 2026.

| Cause | Fossil | SQLite |
| --- | --- | --- |
| No ref for a check-in with no children that isn't the newest of its branch | 173 | 139 |
| A tag moved the check-in to another branch after its export, and the new branch never got a ref | 21 | 47 |
| The check-in is dated before the newest one already exported, so the export skipped it | 44 | 27 |
| A check-in with no parents was exported as a child of another commit | 4 | 0 |


## How to fix Git mirrors

The following steps use drh's Fossil mirror as the example. Steps 3 to 5 fix the
missing check-ins while keeping commit hashes. Steps 6 to 11 fix the size.

1. **Measure the size.** Run
   `git clone --mirror https://github.com/drhsqlite/fossil-mirror` and
   record the clone's size. Run `git repack -adf` in the clone and record
   the size again. On 2026-12-09 the clone was 1,122 MB and the repacked
   clone was 84 MB. If the two sizes are close, repacking isn't needed:
   do steps 2 to 5 and stop.
2. **Measure what's missing.** With REPO a clone of the Fossil repository
   pulled to the mirror's newest commit, save `github-mirror.sh` from
   "Evidence from the GitHub mirrors" and run
   `sh github-mirror.sh fossil WORK REPO URL` with the mirror's URL. It
   prints how many check-ins the mirror's refs don't reach, and lists them
   in `WORK/missing`.
3. **Pause the export.** Stop the job that runs `fossil git export`, so
   that it doesn't push during the change.
4. **Upgrade Fossil.** Upgrade the Fossil that runs the export to 2.29 or
   later.
5. **Complete the mirror directory.** Run
   `fossil git export MIRROR --force` once. The export adds the check-ins it
   skipped by date, and `--force` makes it update the ref of every branch,
   so each branch that a tag created gets its ref. The commits already in
   the mirror keep their hashes. If the mirror has an `--autopush` URL, the
   export pushes the new commits and refs to the current GitHub repository,
   and existing clones get them at their next fetch. The export also gives
   a leaf ref to each check-in with no children that isn't the newest of its
   branch, pointing to the commit already in the mirror directory. If
   `git gc` has already deleted such a commit, the export writes it again.

   This step was tested on a mirror of the Fossil repository made in steps
   of 2,000 check-ins by a Fossil from before 2.29, and then pruned with
   `git gc --prune=now`. Git reached 21,276 of its 21,459 check-ins. Step 5
   with 2.29 took 8 seconds and at most 0.4 GB of memory, exported 149
   check-ins again, and added 126 leaf refs. Git then reached all 21,459,
   and `git fsck` found no missing objects. Every commit and ref that was
   already in the mirror kept its hash, except `refs/heads/unknown`, which
   moved to the last check-in with no `branch` tag that step 5 exported
   again.
6. **Repack the mirror directory.** Count the files matching
   `.git/objects/pack/*.pack` in the mirror directory. Fossil repacks only
   above 20 packs, so if there are fewer and the directory is much larger
   than the repacked clone from step 1, run
   `git repack -adf --keep-unreachable` there by hand.
7. **Save the refs.** In the mirror directory, run
   `git ls-remote . >before.txt`.
8. **Rename the GitHub repository** to `fossil-mirror-old`, then create an
   empty repository called `fossil-mirror`. The old repository stays
   available if a later step fails.
9. **Push.** In the mirror directory, run
   `git push --mirror URL` with the new repository's push URL. This is the
   command `fossil git export` runs for its `--autopush` setting.
10. **Verify.** Run `git ls-remote URL` on the new repository and compare
    its output with `before.txt`. The two should be identical. Run step 2
    again with the new repository: it should reach every check-in. Clone the
    new repository and compare its size with the repacked clone from step 1.
11. **Resume the export.** Delete `fossil-mirror-old` after several
    successful exports.

## Using existing Git clones of the mirror

* A clone keeps working with no change after the above procedure. 
* A bloated clone isn't fixed until you run `git repack -adf` in it, or do a fresh
  clone.
* A GitHub fork made before the change belongs to the
  [old repository's network of forks](https://docs.github.com/en/pull-requests/collaborating-with-pull-requests/working-with-forks/what-happens-to-forks-when-a-repository-is-deleted-or-changes-visibility).
  To get a fork of the new repository, delete the old fork and re-fork.

## Pros and cons of just deleting everything

Deleting the mirror directory makes `fossil git export` write every Git
commit again, so all commits have different hashes. The new commits have
different content too, so the only way to match the old history to the new
one is the `FossilOrigin-Name:` line at the end of each commit message.

The export generates each commit's `manifest` files with the current Fossil
and the repository's current `manifest` setting, and takes each author's
email from the user table of the repository it runs in. New exports of
clones made on 2026-12-08 and 2026-12-09 don't have a single commit hash in
common with the GitHub mirrors, across the 21,210 Fossil commits and the
37,983 SQLite commits that are in both. Even the first Fossil commit, for
check-in `a28c83647d` (drh), differs. The new export adds
`manifest.tags`, which the mirror's commit doesn't have, and writes different
`manifest` and `manifest.uuid` files. Two check-ins changed those files after
the old commits were written:

* [fc8d476aca](https://fossil-scm.org/home/info/fc8d476aca) (drh), of
  2024-06-19, ends `manifest.uuid` with a newline.
* [4ff45df429](https://fossil-scm.org/home/info/4ff45df429) (drh), of
  2021-12-21, adds a comment line to the end of `manifest`.

Apart from the `manifest` files, the newest commit of each mirror has the
same files in both. The author emails of the new exports differ too, because
the user tables of the clones don't have the contact details that the
servers' tables have.

If the old Git mirror has a commit with a parent not in the Fossil DAG,
repairing the mirror in place leaves that parent alone. Only a new mirror made
by Fossil 2.29 or later corrects it.

After the forced push of the new mirror each existing Git clone or
GitHub/GitLab/Codeberg fork has a new history. If your project takes account
of Git hashes in say bug reports, they will stop resolving. This doesn't apply
to the Fossil or SQLite mirrors, which publish only code in Git form,
read-only.

On GitHub (and presumably other forges; untested) deleting and re-creating a
mirror will lose all stars, watches and forks. If you rename the GitHub repo
before deleting it, stars and watchers
[follow the rename](https://docs.github.com/en/repositories/creating-and-managing-repositories/renaming-a-repository).

## Evidence from the GitHub mirrors

`github-mirror.sh FOSSIL WORK REPO [URL]` clones a mirror into WORK
and compares it with REPO, a clone of the Fossil repository the mirror is
made from. URL defaults to
[drh's mirror of Fossil](https://github.com/drhsqlite/fossil-mirror). Each
commit message in a mirror ends with `FossilOrigin-Name:` and the check-in
hash, so the script writes the hash of each check-in that has no commit to
`WORK/missing`.

```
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
```

### The Fossil mirror

drh's mirror has about 1,200 branches. On 8 December 2026 the script
reported:

```
check-ins in REPO: 21454
check-ins the mirror's refs reach: 21217
check-ins the mirror doesn't have: 242
```

The mirror has 5 commits whose check-ins weren't in REPO, so the first two
counts differ by 237. Four are check-ins of that day that REPO hadn't pulled.
The fifth is `5712fa8f13`, which REPO has only as a phantom.

To see one of the 242, use a hash from `WORK/missing`:

```
fossil info -R REPO 003062b7d8
git -C WORK/mirror.git log --all --grep 003062b7d8
```

`fossil info` shows the check-in, and `git log` prints nothing.

A new mirror of REPO, made in one export by a Fossil from before 2.29,
reaches 21,275 check-ins and doesn't reach 179.

| Check-ins | New mirror | GitHub | Cause |
| --- | --- | --- | --- |
| 173 | Not reached | Not reached | A check-in with no children that isn't the newest of its branch has no ref |
| 21 | Reached | Not reached | A tag moved the check-in to another branch after it was exported |
| 44 | Reached | Not reached | Likely the date test, inferred from the code and GitHub's refs. See below |
| 4 | Reached, by a parent Fossil doesn't record | Not reached | A check-in with no parents is exported as a child of the last commit on its ref |

In the other direction, GitHub reaches 6 check-ins that the new mirror
doesn't. Its refs `ssl_platform_fixes`, `MISTAKE` and `mistake` still point
to them, and the new mirror has those refs at later check-ins, or not at
all.

**A check-in moved to another branch.** The 21 are on 13 branches, such as
`mistake`, `oops`, `wrong-branch` and `msvc_make_fixup`, whose first check-in
got its `branch` tag from a tag artifact added minutes or hours after the
check-in. Fossil 2.28 updates the ref of a branch only when the branch has a
check-in dated after the newest one already exported, so the new branch
doesn't get a ref, and the ref of the old branch moves to that branch's next
check-in.

**The 44.** They are on 16 branches whose names come from a check-in's own
manifest, or from a tag years older. GitHub has no ref for 8 of those
branches, which have 30 of the check-ins between them, including the 18 on
`vor0nwe-wiki-wysiwyg`. A commit written to a branch creates its ref, so those
check-ins were never exported. The other 8 refs, such as `branch-2.8`, point
to a check-in weeks or months older than the branch's newest. Fossil 2.28
exports only check-ins dated after the newest one already exported, so it
skips a check-in that reaches the server after a later-dated one was
exported, such as a branch pushed some days after its commits. That is the
likely cause.

You can reproduce both faults in a repository of four check-ins. This is
what a Fossil from before 2.29 gives; with 2.29 both mirrors have 4 commits
and the same refs. The `git-export-late-*` and `git-export-moved-*` cases in
`test/git-export.test` check the same two faults.

```
A check-in dated before the newest exported check-in:
export says: no changes
check-ins: 4
this mirror: 3 commits
  refs/heads/master = C
a new mirror: 4 commits
  refs/heads/master = C
  refs/heads/side = B

A check-in moved to another branch:
check-ins: 4
this mirror: 3 commits
  refs/heads/master = C
a new mirror: 4 commits
  refs/heads/master = C
  refs/heads/mistake = B
```

**A check-in with no parents.** REPO has 5 check-ins with no parents, and
both mirrors have 1 commit with no parents. Fossil 2.28 doesn't write a
`from` line for a check-in whose parents have no commit, and
`git fast-import` then uses the last commit on that ref as the parent. The 4
check-ins of August 2013 have no parents and no `branch` tag, so each is a
child of the one before on `refs/heads/unknown`. In the new mirror,
check-in `b208bf7577` [dave.vines], whose parent is the phantom
`5712fa8f13`, is a child of the last of them, and 747 refs lead to it. One
export reaches 21,275 check-ins and 12 exports of 2,000 check-ins each reach
21,271, and these 4 check-ins are the whole difference.

To reproduce this, shun the parent of two check-ins and export. With a
Fossil from before 2.29, the second becomes a child of the first in Git, and
its commit includes the first one's file. The `git-export-orphan-*` cases in
`test/git-export.test` check this:

```
Fossil: the parent of five is two. Artifacts with the hash of two:
0
Fossil: files of five:
  five.txt
  one.txt
  two.txt
Git: the parent of five is:
  four
Git: files of five:
  five.txt
  four.txt
  one.txt
  two.txt
Git: commits with no parent: 2
```

### The SQLite mirror

The [SQLite mirror on GitHub](https://github.com/sqlite/sqlite) is also made
by `fossil git export`:

```
sh github-mirror.sh fossil WORK REPO https://github.com/sqlite/sqlite
```

On 9 December 2026, with REPO a clone of the SQLite repository pulled to the
mirror's newest commit, it reported:

```
check-ins in REPO: 38202
check-ins the mirror's refs reach: 37991
check-ins the mirror doesn't have: 213
```

The mirror has 2 commits whose check-ins aren't in REPO, so the first two
counts differ by 211.

A new mirror of REPO, made in one export by a Fossil from before 2.29,
reaches 38,057 of its 38,203 check-ins. The script doesn't count check-ins
newer than the mirror's newest commit, so it counts one fewer. With leaf
refs, a new mirror has 117 leaf refs and reaches all 38,203 check-ins.
Neither mirror has a Git parent that isn't a Fossil parent.

| Check-ins | New mirror | GitHub | Cause |
| --- | --- | --- | --- |
| 139 | Not reached | Not reached | A check-in with no children that isn't the newest of its branch, or a check-in whose descendants are all such check-ins, has no ref. 111 have no children, and 83 are on `mistake` |
| 47 | Reached | Not reached | A tag moved the check-in to another branch after it was exported |
| 27 | Reached | Not reached | On 19 branches, 14 of which have no ref on GitHub. They have parents and a `branch` tag from their own manifest, so the likely cause is the date test |

In the other direction, GitHub reaches 7 check-ins that the new mirror
doesn't. They are older leaves of `disable-vtab`, `mistake` and
`wrong-branch`, which have more than one leaf with no children, and GitHub's
refs point to a different leaf from the new mirror's. A mirror with leaf refs
reaches them all.

REPO has 1 check-in with no parents, plus `6f3081a8e5` [drh], whose parent
`590d4ac1ee` is shunned. Both mirrors have the two as commits with no
parents, the second only because it was the first commit written to its ref.

