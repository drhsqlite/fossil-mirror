# The lossy Git datamodel, and Fossil comparisons

Dan Shearer  
December 2026


[Git](https://git-scm.com/) is designed to lose history in ways that
[Fossil](https://fossil-scm.org/) does not, in most cases. This document is
background for Fossil developers, and for anyone who keeps a Git mirror of a
Fossil repository. We found 20 data loss modes, of which Fossil shares 5.
It also shows where Git designed-in lossiness affects a Git repo written
by `fossil git export`, and where attempts Fossil makes to mitigate these.

Source files for Git are from master `e1ec09b` [gitster] of 16 November
2026, and for Fossil from trunk `dafca28e84` [drh].

## How each system decides what to keep

**Fossil** keeps every check-in. Artifacts are only ever added to a
repository, and the only ways to remove one are `fossil purge`,
`fossil scrub --private` and shunning. A branch is a tag, `branch=NAME`, on
each of its check-ins, and the tag propagates to their descendants. A *leaf*
is "a check-in with no children in the same branch"
(`www/branching.wiki`). A branch can have any number of leaves, and a
check-in doesn't have to belong to a branch at all.

**Git** lets you edit history with rebase, amend, reset and branch deletion.
The commits you replace stay in the repository until Git deletes them, and
*reachability* decides when that is. A branch is a ref pointing at one
commit, and Git keeps an object if it can be reached from:

* a branch, tag or remote-tracking branch
* anything else under `refs/`
* the index
* a *reflog*, the log of the commits a branch or `HEAD` has pointed to, until
  its entries expire

Everything else is unreachable. So Git keeps a commit if a ref points to it,
or if it keeps any of the commit's descendants, on any branch. After a
rebase, the commits you replaced can be reached only from a reflog, unless
some other ref points to them.

## What Git deletes after a set time

`git gc` and `git maintenance` delete everything in this table once it's old
enough. Fossil doesn't garbage-collect history, so none of the rows apply to
it.

| What | Git default | Git source | Fossil |
| --- | --- | --- | --- |
| Unreachable objects pruned | 2 weeks (`gc.pruneExpire`) | `builtin/gc.c` | Artifacts don't become unreachable |
| Reflog entries expire | 90 days; 30 days if unreachable from the tip | `reflog.h` | Has no reflog; history isn't rewritten |
| rerere resolutions expire | 60 days resolved; 15 days unresolved | `rerere.c` | No equivalent feature |
| Worktree admin data pruned, including that worktree's HEAD reflog | 3 months (`gc.worktreePruneExpire`) | `builtin/gc.c`, `builtin/worktree.c` | Checkouts don't hold history |
| Failed-gc log deleted | 1 day (`gc.logExpiry`) | `builtin/gc.c` | No equivalent feature |

*rerere* is "reuse recorded resolution". When `rerere.enabled` is set, Git
saves each merge conflict and your resolution in `.git/rr-cache/`, and applies
the resolution again if the same conflict recurs.

*Worktree admin data* is the directory `.git/worktrees/<name>/` that the main
repository keeps for each linked worktree. It contains that worktree's
`HEAD`, `index`, `gitdir` (its path on disk), `logs/HEAD` (its HEAD reflog),
per-worktree refs, and the state of any rebase or merge in progress. If you
delete the worktree's folder by hand, Git prunes this directory, reflog
included, after 3 months.

You can recover a commit that a rebase replaced for about 30 days, until its
reflog entry expires, and then for 2 more weeks, until `git gc` prunes it.

These commands delete unreachable objects:

* `git gc`, which you can run by hand and which Git also runs for you. The
  [git-gc documentation](https://git-scm.com/docs/git-gc) says: "When common
  porcelain operations that create objects are run, they will check whether
  the repository has grown substantially since the last maintenance, and if so
  run `git gc` automatically." Examples are `git commit`, `git merge` and
  `git fetch`.
* `git prune`, which deletes them straight away, however new they are.
* `git repack -ad`, which does the same unless you add `--keep-unreachable`.

## What Git commands lose

Each command below either loses data when it runs, or makes objects
unreachable so that `git gc` deletes them later.

| Command | Git behavior | Git source | Fossil |
| --- | --- | --- | --- |
| History rewriting | Rebase, amend, squash and reset make the commits they replace unreachable | Design | Has no rebase (`www/fossil-v-git.wiki`) |
| Branch deletion | `git branch -D` also deletes the branch's reflog | `refs/files-backend.c` | A branch can't be deleted, only marked `closed` (`www/branching.wiki`) |
| Tag moves and deletes | Tags have no reflog unless `core.logAllRefUpdates=always` | `refs.c` | A tag change is a new control artifact, and the earlier ones stay |
| Stash drop and clear | A stash is a reflog entry, and dropping it makes its commits unreachable | `builtin/stash.c` | `fossil stash` is local working state too, not history |
| Signatures on amend or rebase | Git omits the `gpgsig` header from a commit it rewrites | `sequencer.c` | Check-ins aren't rewritten |
| Commit message cleanup | The default mode removes `#` lines and extra whitespace | `sequencer.c` | Stores the comment unchanged |
| Fetch pruning (opt-in) | `--prune` deletes remote-tracking refs and their reflogs | `builtin/fetch.c` | Sync only adds artifacts |
| Clone and push | Git doesn't send reflogs, stashes, rerere data or unreachable objects, and `--depth` omits old history | Design | A clone copies every artifact that isn't private or shunned, and part of the configuration (`www/backup.md`) |
| Uncommitted work | `reset --hard`, `restore` and `clean -f` overwrite or delete it, and running `git add` again makes the earlier staged blob unreachable | Design | Unprotected too, but `fossil undo` reverts the last working-copy operation |

## What Git doesn't record

Fossil records the first three rows and Git doesn't. Neither system records
the last three.

| Information | Git | Fossil | Fossil source |
| --- | --- | --- | --- |
| Renames | Inferred afterwards from content similarity | Recorded: the F card's 4th field is the file's name in the parent check-in | `www/fileformat.wiki` |
| Branch of each commit | Not recorded. After a fast-forward merge, the repository doesn't show that the branch existed | Recorded as a propagating `branch=` / `sym-` tag. Fossil has no fast-forward, so every merge is a check-in with a P card | `www/branching.wiki`, `www/fileformat.wiki` |
| Cherry-picks and backouts | Only as message text with `cherry-pick -x` | Recorded on Q cards | `www/fileformat.wiki` |
| Empty directories | Not stored | Not stored. The `empty-dirs` setting creates the directories it lists on checkout | `src/db.c` |
| Timestamps and permissions | Doesn't store mtimes, and stores only the executable bit and symlinks | The same: `x` and `l` only. `update --setmtime` sets each file's time to that of its last check-in | `www/fileformat.wiki`, `src/update.c` |
| Merge conflict resolution | Stores only the final result | Stores only the final result, but `fossil commit` refuses unresolved conflict markers unless you give `--allow-conflict` | `src/checkin.c` |

A card is a line in a Fossil manifest. An F card records a file and, if the
file was renamed, its old name. A P card records the parents, merges
included. A Q card records a cherry-pick or a backout, and a T card records a
tag, which is how Fossil stores a branch name.

## What Fossil doesn't keep

Not everything in a Fossil repository is an artifact, and some artifacts can
be removed.

| What | Fossil behavior | Fossil source |
| --- | --- | --- |
| Unversioned files | Keeps only the newest version of each file. A sync replaces an older version with the newer one. A clone copies them only with `--unversioned` | `www/unvers.wiki`, `www/backup.md` |
| Configuration | A configuration item received in a sync overwrites the receiver's. Most of it, such as the skin and the email alert settings, doesn't sync unless you ask | `www/sync.wiki`, `www/backup.md` |
| Private branches | Never synced automatically. `fossil scrub --private` removes them permanently | `www/private.wiki` |
| Purged check-ins | `fossil purge` moves them to a graveyard, and `fossil purge obliterate` makes them unrecoverable | `src/purge.c` |
| Shunned artifacts | Removed when the repository is rebuilt, and refused in every later push or pull | `www/shunning.wiki` |

Unversioned files are in the repository and they sync, but Fossil stores
them without history, for "ephemeral content such as builds or frequently
changing web pages" (`www/unvers.wiki`). The Fossil repository stores
its download page as unversioned content.

## Making Git keep more

Git's ability to discard history is useful. You can publish a curated
history, remove a leaked secret or an oversized file with ordinary commands,
and keep the repository small. In Fossil, removing a secret or an oversized
file takes shunning or `fossil purge`, and there's no rebase.

To make Git keep most of what it would otherwise expire, set
`gc.reflogExpire`, `gc.reflogExpireUnreachable` and `gc.pruneExpire` to
`never`, and set `core.logAllRefUpdates=always` so that tag changes are logged
too. Deleting a branch still deletes its reflog.

## What `fossil git export` does about Git's losses

`fossil git export` copies check-ins from a Fossil repository into a Git
repository, where `git gc` deletes any commit that a ref doesn't reach. It
records the Git commit of each exported check-in in the mirror's `mmark`
table, so a later export adds to the mirror without writing any check-in
twice. It repacks with
`git repack -adf --keep-unreachable`, so its own repack doesn't delete
anything. drh made 99 of the check-ins to `src/export.c`, more than any other
author.

* **Unreachable objects pruned.** A branch's ref, `refs/heads/NAME`, points
  at the branch's newest check-in. Any check-in that the branch refs don't
  reach, such as the other leaves of a forked branch, gets a ref of its own,
  `refs/heads/leaves/HASH`, so `git gc` keeps its commit. In a copy of the
  Fossil repository with 21,458 check-ins, 126 have such a ref, and the
  mirror's refs reach them all. If `git gc` has already deleted commits or
  blobs that the mirror's `mmark` table lists, the export sends them again.
* **Clone and push.** The leaf refs are under `refs/heads/`, so
  `git push --mirror`, which `--autopush` runs, sends them, and `git clone`
  fetches them.
* **Branch of each commit.** Git only has a ref to the newest commit of a
  branch. Each export updates every branch's ref, so a check-in that a tag
  has moved to another branch still has a ref. Where Git's rules for ref
  names would give two Fossil branches the same ref, the second gets a name
  of its own, which the mirror records.
* **Parents.** `git fast-import` makes a commit with no `from` line a child
  of the last commit on its ref. Before a check-in whose parents aren't in
  the mirror, the export writes a `reset` of the ref, so the check-in becomes
  a commit with no parent.
* **Import.** `fossil import --git` refuses to import a repository's own
  mirror into it, removes the `FossilOrigin-Name:` lines and `manifest`
  files that the export adds, and puts trunk and the commits of leaf refs
  back on their Fossil branches.

A mirror made by Fossil 2.28 or earlier can be missing check-ins. [Fixing Git
mirrors made by Fossil 2.28 or earlier](./fixing-fossil-exports-to-git.md)
has the evidence from the GitHub mirrors of Fossil and SQLite, and the
steps to complete a mirror.

## Sources

* [Git source](https://github.com/git/git) at commit `e1ec09b` [gitster]
* Fossil trunk at check-in `dafca28e84` [drh]
* [Fossil file format](https://fossil-scm.org/home/doc/trunk/www/fileformat.wiki)
* [Fossil versus Git](https://fossil-scm.org/home/doc/trunk/www/fossil-v-git.wiki)
* [Fossil branching](https://fossil-scm.org/home/doc/trunk/www/branching.wiki)
