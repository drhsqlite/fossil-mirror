# Decisions in Fossil's Git export and import

Dan Shearer  
December 2026


The Fossil and Git data models differ, as do their implementations with respect
to topics such as data loss. That means no implementation of "fossil git
export" will be perfect in all circumstances, so we need to make decisions about
what to support.

## Guiding principle: Fossil DAG integrity

In line with Fossil's policy of keeping pristine history except under force
majeure, export/import round-trips and data model differences are not
accommodated by adding to the Fossil DAG. We do not mind what we add to the Git
DAG, such as the `FossilOrigin-Name:` line at the end of each commit message
which has been present since the first implementation. Another example is where 
we add our own kind of Git refs under `refs/heads/leaves/`. 

## Round-tripping is not a goal

A round-trip (ie Fossil --> Git --> Fossil etc.) must not be an obvious
corruption mode. Round-trips sometimes happen by accident; it has happened to
us. On the other hand, data models and conventions differ so the compromises
chosen for a practical Fossil are multiplied with round-tripping.
Round-tripping is not a good or even useful workflow, nevertheless, we believe
it does function and probably won't immediately corrupt the Fossil DAG.

When it comes to round-tripping, we interpret "Fossil DAG integrity" as not
adding anything Git-specific to the Fossil DAG. That means data will be lost on
re-import, such as the Git refs we have added. The Git DAG may have been added
to by the Git side, in fact we expect that, and we know that is going to be
problematic at times.

You have been warned, we do not recommend round-tripping. Really not.

## Explicit decisions for when Fossil exports to Git

1. When `git fast-import` fails, `fossil git export` stops with an error and
   rolls back what it recorded about the mirror, so the next export sends
   those check-ins again.
2. The export runs `git fast-import` with `--force`, so the ref of a forked
   branch can move from one leaf to the other. `refs/heads/unknown` points to
   the last check-in exported that has no `branch` tag, not the first.
3. The `main-branch` setting decides which Fossil branch the mirror's main
   Git branch follows.
4. Each export sends every check-in that the mirror doesn't have yet, apart
   from private ones, whatever its date.
5. A check-in with a file that the repository doesn't have yet, and its
   descendants, wait for a later export, and the export goes on with the
   other check-ins.
6. Each export that finds a change updates the ref of every branch in one
   `git update-ref --stdin`, so either every ref is updated or none is.
7. The export doesn't delete the ref of a branch that has no check-ins left.
8. A tag added since the last export is a change, so the next export runs.
9. The export records the Git name it gives each Fossil branch, and uses it
   in every later export. Where two Fossil branches would get one Git name,
   such as `a b` and `a_b`, the first exported keeps it and a later one gets
   `_2`, `_3` and so on, in export order. Two mirrors made at different times
   can therefore give a branch different names.
10. A branch ref points to one commit, and Git keeps only the commits that a
    ref leads to. Without more refs, Git can't reach the other leaf of a
    forked branch, `git push` doesn't send it, and `git gc` deletes it. The
    export gives every check-in that has no children in the mirror, and that
    a branch ref doesn't point to, a leaf ref, `refs/heads/leaves/HASH`, with
    HASH its Fossil hash. The leaf refs are under `refs/heads/` so that
    `git clone` fetches them, and a Git host lists each one as a branch. Git
    can't have a branch `leaves` beside refs under `leaves/`, so a Fossil
    branch called `leaves` is exported as `leaves_2`, and a Fossil branch
    whose name starts with `leaves/` has that slash changed to `_`.
11. Each export deletes a leaf ref whose check-in now has a child in the
    mirror, or now has a branch ref pointing to it. Where `git gc` has
    deleted the commit of a check-in that the mirror records, the export
    sends the check-in again, and its files that Git doesn't have.
12. Where the newest check-ins of a branch have the same time, the branch ref
    points to the one with the greater hash, and the others get leaf refs.
    Git then reaches all of them, and two exports of one repository choose
    the same check-in for the branch ref.
13. A check-in none of whose parents is in the mirror, such as one whose
    parent is shunned, private or a phantom, is exported as a commit with no
    parent and only its own files. The export doesn't hold it back until a
    parent is in the mirror, because then the descendants of a shunned or
    private check-in would never be exported. It doesn't rewrite the commit
    when the parent reaches the repository later.
14. `fossil import --git` makes a Fossil tag from a Git tag that has no
    message, which is the kind `fossil git export` writes. The tag has the
    date and user of its check-in, so two imports of one stream give the
    same tag.
15. `fossil import --git` refuses a commit whose `FossilOrigin-Name:` line
    gives a check-in that the repository already has. It stops before writing
    anything, reports the first such commit and its check-in, and goes on
    only with `--force`. Otherwise an import of a repository's own mirror
    adds a copy of every check-in, with new hashes, and because each export
    sends every check-in the mirror doesn't have, each further round-trip
    adds more copies. It doesn't map the commit to its check-in, so
    importing a repository's own mirror can't bring back commits made in Git.
16. `fossil import --git` removes from each commit what the export added to
    it: the `FossilOrigin-Name:` lines at the end of the message and, from a
    commit that has such a line, the files `manifest`, `manifest.uuid` and
    `manifest.tags` at the top of the tree, which the export writes when the
    `manifest` setting is on. Otherwise they become part of each imported
    check-in in the Fossil DAG. A check-in imported from a mirror has the
    comment and the files of the one it was exported from. A commit
    made in Git on top of an exported one doesn't get those files from its
    parent. A file with one of those names that a user checked in at the top
    of the tree, with the `manifest` setting off, is removed too.
17. Without `--rename-master`, `fossil import --git` puts the commits of Git's
    `master` on the repository's main branch, usually trunk, and not on a
    branch called `master`.
18. A commit with no parent that `git fast-export` writes on a tag ref, which
    it does for a first check-in that has a tag, goes on the main branch. A
    commit with a parent on a tag ref goes on its parent's branch.
19. `fossil import --git` doesn't make a branch from a leaf ref. A commit that
    `git fast-export` writes on `refs/heads/leaves/HASH` goes on its parent's
    branch, or on the main branch if it has no parent, so the other leaf of a
    forked branch comes back as a second leaf of that branch. The ref itself
    is lost.

## Decisions made by implication

* The export never writes a commit twice, so a change made in Fossil after
  an export, such as an edited comment, date or user, doesn't reach the
  mirror. A check-in moved to another branch does reach the refs, because
  each export updates the ref of every branch.
* The export writes each commit's `manifest` files as the current Fossil and
  the repository's current `manifest` setting make them, and takes each
  author's email from the user table of the repository it runs in. A mirror
  made again from scratch therefore has commits whose content differs from
  the old one's.
* [fixing-fossil-exports-to-git.md](./fixing-fossil-exports-to-git.md)
  repairs an existing mirror in place with one `fossil git export --force`,
  which keeps every commit hash, and replaces the GitHub repository by rename
  and push, not by a forced push, so that the old repository stays available.

## Testing round-trip

For this table a repository of 7 check-ins was exported to a mirror,
`git fast-export --all` wrote the mirror as a stream, and the stream was
imported into the same repository with
`fossil import --git --incremental --rename-master trunk`, three times. Git
and Fossil each kept a marks file between trips. The
`git-export-trips-back-*` cases in `test/git-export.test` check the last
row.

| Fossil | Check-ins after trips 1, 2, 3 | `FossilOrigin-Name:` lines in one comment |
| --- | --- | --- |
| Trunk `7590a15cee` [jan.nijtmans] | 12, 12, 12 | 1 |
| Export sends every check-in the mirror doesn't have | 12, 17, 23 | 3 |
| Decisions 1 to 14, without 15 to 19 | 14, 21, 28 | 3 |
| Every decision above | 7, import stops at trip 1 | 0 |

A round-trip into a new repository, with every decision above, keeps the 7
check-ins, their comments, the 5 leaves and the tag at every trip. Trunk
stays trunk, and the older leaf of the forked trunk comes back as a leaf of
trunk. Some branch names change at the first trip and are then stable: `a b`
becomes `a_b`, `a_b` becomes `a_b_2`, and `master` becomes `master_2`. The
`git-export-trips-*` cases in `test/git-export.test` check this over three
trips.
