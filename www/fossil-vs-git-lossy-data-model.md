# The lossy Git data model compared to Fossil

Dan Shearer  
December 2026

Fossil aims precisely record versions of data so it can be completely
constructed by whatever kinds of computers are used many human generations from
today. Git has different aims.

This is why [Git](https://git-scm.com/) is designed to lose history in ways
that [Fossil](https://fossil-scm.org/) generally does not. This document
identifies 20 data loss modes, of which Fossil shares 5. Moreover, Git records
information in a commit that Fossil considers irrelevant, for example "author
timezone" is a temporary and changable property a user chooses.

Git's intentional lossiness affects how `fossil git export` is implemented.
This documents discusses where Fossil attempts to mitigate these losses without
compromising Fossil principles.

## Principles of operation: what is recorded

**Fossil** keeps every check-in. Artifacts are only ever added to a
repository, removable by the rare commands of last resort; `fossil purge`,
`fossil scrub --private` and shunning. A branch is a tag, `branch=NAME`, on
each of its check-ins, and the tag propagates to commit descendants. A *leaf*
is "a check-in with no children in the same branch"
(`www/branching.wiki`). A branch can have any number of leaves, and a
check-in doesn't have to belong to a branch at all.

**Git** lets you edit history with the recommended and regularl-used command
`git rebase`, also with `amend`, `reset` and branch deletion. Git has deletion
criteria and expiry dates for commits the user has replaced deliberately or by
accident, and Git uses the concept of *tree reachability* to decides when to
delete. A branch is a ref pointing at one commit. Git will not delete an object
if it can be reached from:

* a branch, tag or remote-tracking branch
* anything else under `refs/`
* the index
* a *reflog*, the log of the commits a branch or `HEAD` has pointed to, with
  expiry dates

Everything else is unreachable. So Git keeps a commit if a ref points to it,
or if it keeps any of the commit's descendants, on any branch. After a
rebase, the commits you replaced can be reached only from a reflog, unless
some other ref points to them.

## What Git deletes after a set time

`git gc` and `git maintenance` delete everything in the following table once
it's old enough. Fossil has no deletion policy, so none of it applies.

| What | Git default | Git source | Fossil |
| --- | --- | --- | --- |
| Unreachable objects pruned | 2 weeks (`gc.pruneExpire`) | `builtin/gc.c` | Artifacts don't become unreachable |
| Reflog entries expire | 90 days; 30 days if unreachable from the tip | `reflog.h` | Has no reflog; history isn't rewritten |
| Resolved [rerere][^rerere] entries expire | 60 days, or 15 if never resolved | `rerere.c` | No equivalent feature |
| Worktree admin data pruned, including that worktree's HEAD reflog | 3 months (`gc.worktreePruneExpire`) | `builtin/gc.c`, `builtin/worktree.c` | Checkouts don't hold history |
| Failed-gc log deleted | 1 day (`gc.logExpiry`) | `builtin/gc.c` | No equivalent feature |

[^rerere]: "Reuse recorded resolution". When `rerere.enabled` is set, Git
  saves each merge conflict and your resolution in `.git/rr-cache/`, and applies
  the resolution again if the same conflict recurs.

*Worktree admin data* is the directory `.git/worktrees/<name>/` that the main
repository keeps for each linked worktree. It contains that worktree's
`HEAD`, `index`, `gitdir` (its path on disk), `logs/HEAD` (its HEAD reflog),
per-worktree refs, and the state of any rebase or merge in progress. If you
delete the worktree's folder by hand, Git prunes this directory, reflog
included, after 3 months.

Git's deletion rules sometimes combine. For instance, you can recover a commit
replaced by a rebase for about 30 + 15 days. After that its reflog entry
expires, then `git gc` prunes it.

The following commands delete unreachable objects:

* `git gc`, which you can run by hand and which Git also runs for you. The
  [git-gc documentation](https://git-scm.com/docs/git-gc) says: "When common
  porcelain operations that create objects are run, they will check whether
  the repository has grown substantially since the last maintenance, and if so
  run `git gc` automatically." Examples are `git commit`, `git merge` and
  `git fetch`.
* `git prune`, which deletes them straight away, however new they are.
* `git repack -ad`, which does the same unless you add `--keep-unreachable`.

## How Git loses data

Each command below either loses data when it runs or makes objects
unreachable so that `git gc` deletes them later.

| Command | Git behavior | Git source | Fossil |
| --- | --- | --- | --- |
| History rewriting | Rebase, amend, squash and reset make the commits they replace unreachable | by design | No rebase, [on purpose](./rebaseharm.md) |
| Branch deletion | `git branch -D` also deletes the branch's reflog | `refs/files-backend.c` | A branch can't be deleted, only [marked `closed`](./branching.wiki#tags) |
| Tag moves and deletes | Tags have no reflog unless `core.logAllRefUpdates=always` | `refs.c` | A tag change is a new control artifact, and the earlier ones stay |
| Stash drop and clear | A stash is a reflog entry, and dropping it makes its commits unreachable | `builtin/stash.c` | `fossil stash` is local working state, not history |
| Signatures on amend or rebase | Git omits the `gpgsig` header from a commit it rewrites | `sequencer.c` | Check-ins aren't rewritten |
| Commit message cleanup | The default mode removes `#` lines and extra whitespace | `sequencer.c` | Stores the comment unchanged |
| Fetch pruning (opt-in) | `--prune` deletes remote-tracking refs and their reflogs | `builtin/fetch.c` | Sync only adds artifacts |
| Clone and push | Git doesn't send reflogs, stashes, rerere data or unreachable objects, and `--depth` omits old history | by design | A clone copies every artifact that isn't private or shunned; [details](./backup.md) |
| Uncommitted work | `reset --hard`, `restore` and `clean -f` overwrite or delete it, and running `git add` again makes the earlier staged blob unreachable | by design | Revertable with `fossil undo` |

## Data Git does not record

Fossil records the first three rows and Git doesn't. Neither Git nor Fossil
records the last three rows, which are included because they seem the sort of
thing that might logically be kept.

| Information | Git | Fossil | Reference |
| --- | --- | --- | --- |
| Renames | Inferred afterwards from content similarity | Recorded: the F card's 4th field is the file's name in the parent check-in | [docs](./fileformat.wiki) |
| Branch of each commit | Not recorded. After a fast-forward merge, the repository doesn't show that the branch existed | Recorded as a propagating `branch=` / `sym-` tag. Fossil has no fast-forward, so every merge is a check-in with a P card | docs; [1](./branching.wiki), [2](./fileformat.wiki) |
| Cherry-picks and backouts | Only as message text with `cherry-pick -x` | Recorded on Q cards | [docs](./fileformat.wiki) |
| Empty directories | Not stored | Not stored. The `empty-dirs` setting creates the directories it lists on checkout | [source](../src/db.c) |
| Timestamps and permissions | Doesn't store mtimes, and stores only the executable bit and symlinks | The same: `x` and `l` only. `update --setmtime` sets each file's time to that of its last check-in | [docs](./fileformat.wiki), [source](../src/update.c) |
| Merge conflict resolution | Stores only the final result | Stores only the final result, but `fossil commit` refuses unresolved conflict markers unless you give `--allow-conflict` | [source](../src/checkin.c) |

Background: A card is a line in a Fossil manifest. An F card records a file
and, if the file was renamed, its old name. A P card records the parents,
merges included, and a T card records a tag, which is how Fossil stores a
branch name. See [wiki page on Fossil data design details XXXXXX].

## Git records ephemeral data

Think of "ephemeral" in the context of many decades from now, which is the
Fossil world view.

A Git commit has four fields a Fossil check-in leaves out, which presents a
mapping problem when Fossil is importing and exporting. Git needs the first two
because it rewrites commits causing churn in the Git DAG. The other two are
changeable user interface items - an arbitary hint on how to display a time,
and how a person spelled their name on one particular computer.

| Git records | Why, and what goes wrong | Fossil |
| --- | --- | --- |
| Both author and a committer | Git rewrites commits. After a rebase, a cherry-pick or an amend, the commit still has its first author, and whoever ran the command is the committer. The second person is there to say who last rewrote the commit | One user. A check-in is never rewritten. A cherry-pick is a new check-in by the user who made it, with a Q card pointing at the original |
| Two times | The author's time stays and the committer's time changes with each rewrite. `git log` shows the author's time, so a commit that was rebased today shows the date it was first written | One time, when the check-in was made |
| A time zone with each time | An offset such as `-0700`, copied from the clock settings of the computer the commit was made on. A time zone says how to display a time, not when something happened. The offset is part of the commit's text, so it is part of the commit's hash | UTC. The time is converted for display |
| A name and an email address | Free text from the configuration of each clone, so one person turns up under several spellings. Git has the `.mailmap` file to map them back to one | A login. The person's name and email address are stored once, as the contact information of the login |

[Decisions in Fossil's Git export and import](./fossil-git-decisions.md)
explains what `fossil import --git` does with each of these mapping issues.

## Data Fossil doesn't keep

Not everything in a Fossil repository is an artifact, and some rare artifacts
can be removed.

| What | Fossil behavior | Reference |
| --- | --- | --- |
| Unversioned files | Keeps only the newest version of each file. A sync replaces an older version with the newer one. A clone copies them only with `--unversioned` | docs; [1](./unvers.wiki, [2](./backup.md) |
| Configuration | A configuration item received in a sync overwrites the receiver's. Most of it, such as the skin and the email alert settings, doesn't sync unless you ask | docs; [1](./sync.wiki), [2](./backup.md) |
| Private branches | Never synced automatically. `fossil scrub --private` removes them permanently | [docs](./private.wiki) |
| Purged check-ins | `fossil purge` moves them to a graveyard, and `fossil purge obliterate` makes them unrecoverable | [source](../src/purge.c) |
| Shunned artifacts | Removed when the repository is rebuilt, and refused in every later push or pull | [docs](./shunning.wiki) |

[Unversioned](./unvers.wiki) files are in the repository and they sync, but
Fossil stores them without history, for "ephemeral content such as builds or
frequently changing web pages.". The Fossil repository stores its download page
as unversioned content.

## Making Git keep more

Git's ability to discard history is useful, just not for long-term accurate
storage. A Git user can publish a curated history, has ordinary everyday
commands to remove a leaked secret or an oversized file, and can keep the
repository small. In Fossil, removing a secret or an oversized file takes
extra effort such as shunning or `fossil purge`, and the concept of rebase
doesn't even arise.

To make Git keep most of what it would otherwise expire, set
`gc.reflogExpire`, `gc.reflogExpireUnreachable` and `gc.pruneExpire` to
`never`, and set `core.logAllRefUpdates=always` so that tag changes are logged
too. Deleting a branch still deletes its reflog.

These actions still won't make a Git repo as faithful as the Fossil record, but
they do reduce the differences between the two data models.

## What `fossil git export` can do about Git lossiness

`fossil git export` copies check-ins from a Fossil repository into a Git
repository, where `git gc` deletes any commit that a ref doesn't reach. It
records the Git commit of each exported check-in in the mirror's `mmark`
table, so a later export adds to the mirror without writing any check-in
twice. It repacks with
`git repack -adf --keep-unreachable`, so its own repack doesn't delete
anything. drh made 99 of the check-ins to [its `export` command](../src/export.c), more than any other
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


