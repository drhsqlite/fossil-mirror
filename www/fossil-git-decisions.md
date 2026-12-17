# Decisions in Fossil's Git export and import

Dan Shearer  
December 2026


The Fossil and Git data models differ, as do their implementations with respect
to topics such as data loss and object names. 

Overall policy:

* **Export:** `fossil git export` keeps a Git mirror that has all of the Fossil
  repository's history, and stays correct as the Fossil repository changes. It
  should be set and forget.
  
* **Import:** `fossil import --git` brings a Git repository into Fossil, usually
  once, as faithfully as the two data models allow.

Round-trips, eg from Fossil to Git and back, are allowed and should not
cause corruption, but are not encouraged or recommended. See the last section
for comments on round-tripping.

## Guiding principle: Fossil DAG integrity

In line with Fossil's policy of keeping pristine history except under force
majeure, data model differences including round trips are not accommodated by
adding to the Fossil DAG. We do not mind what we add to the Git DAG, such as
the `FossilOrigin-Name:` line at the end of each commit message which has been
present since the first implementation. Another example is where we add our own
kind of Git refs under `refs/heads/leaves/`.

## Export: keeping a Git mirror

### Every check-in is sent to Git

**1.** Each export sends every check-in that the mirror doesn't have, apart
from private ones. We don't check dates, especially date order. For example, a
sync can validly bring a check-in dated before the last export, so we just
update the mirror.

**2.** A check-in without parents in the mirror, such as one whose parent is
shunned or a phantom, is exported as a commit with no parent containing all
files in the check-in. The export doesn't hold it back until a parent is in the
mirror, because then the descendants of a shunned check-in would never be
exported. It doesn't rewrite the commit when the parent reaches the repository
later. A private check-in is never a parent of a public one, because a merge
from a private branch doesn't record the private parent
([private.wiki](./private.wiki)).

**3.** A branch ref points to one commit, and Git only keeps commits a
ref leads to. Without more refs, Git can't reach the other leaf of a forked
branch, so that leaf is not sent by `git push` and is eventually deleted by
`git gc`. Check-ins without children in the mirror, and not pointed to by a
branch ref, each get a leaf ref called `refs/heads/leaves/HASH`, where HASH is
the Fossil hash of the check-in. The leaf refs are under `refs/heads/` so that
`git clone` fetches them, and a Git host lists each one as a branch. Git can't
have a branch called `leaves` as well as branches called `leaves/something`,
so a Fossil branch called `leaves` is exported as `leaves_2`, and a Fossil
branch with a name that starts with `leaves/` is exported with `leaves_` in
place of `leaves/`.

**4.** Each export deletes the leaf ref of a check-in that now has a child in
the mirror, or now has a branch ref pointing to it. If `git gc` has deleted a
commit that the mirror has a record of, the export sends that check-in again,
along with any of its files that Git no longer has.

### Each commit matches its check-in

**5.** Each commit has a committer line and no author line, so Git uses the
committer as the author too. The committer is the user of the check-in, with
the email address from that user's contact information, or from the `fx_git`
table of an earlier `fossil import --git`. If neither has an address, the
committer is `USER@noemail.invalid`, because `.invalid` is reserved and can
never be a real address. The commit has the time of the check-in, to the
second, at `+0000`; Fossil keeps milliseconds and Git doesn't. A check-in with
an empty comment gets the message `(no comment)`, and every message ends with
a `FossilOrigin-Name:` line giving the hash of the check-in. A file with the
`x` permission has mode 100755, a symlink 120000, and any other file 100644.

**6.** `git fast-import` builds each commit on top of the commit in its `from`
line, or on an empty tree if there is no `from` line. So the export writes
only the files that differ from the check-in of that `from` commit. The `from`
commit is the first parent that is in the mirror, which isn't always the first
parent on the P card of the check-in.

**7.** If a check-in has a file that the repository doesn't have yet, the
export leaves that check-in and its descendants for a later export, and goes
on with the other check-ins. There are two exceptions, so that a check-in
isn't held back for ever: a shunned file, and any missing file in a check-in
more than a year old. Each of these is exported as an empty file with the same
name. The mirror then has an empty file where the Fossil repository has no
content.

### Branches and tags look Git-ish

**8.** The export records the Git name it gives each Fossil branch, and uses it
in every later export. A Fossil name is changed into a Git name by these
rules, which come from `git check-ref-format`:
* Each character Git doesn't allow in a ref, and each non-ASCII
 character, becomes `_`, and so does a `/` at either end or next to
 another `/`.
* A `.` that is at the end, next to another `.`, at the start of a part
 between slashes, or before `lock` at the end of a part, becomes `_`.
 `git fast-import` stops on a name like that, and a single branch with
 one would make every later export fail. Any other `.` is kept.
* Two names that differ only in upper and lower case are treated as the
 same name, because Windows and macOS keep each ref in a file and can't
 have both.
* Git can't have both `a` and `a/b`, so whichever of the two branches is
 exported later gets `_` in place of `/`, or a number.

If two Fossil branches would end up with the same Git name, such as `a b`
and `a_b`, the first one exported keeps the name and each later one gets
`_2`, `_3` and so on added. Two mirrors made at different times can
therefore give a branch different names.

**9.** The `main-branch` setting selects the Fossil branch that the main Git
branch of the mirror follows.

**10.** A branch ref points to the newest check-in of the branch. If the
newest check-ins of a branch have the same time, the branch ref points to the
one with the greater hash, and the others get leaf refs. Git can then reach
all of them, and exporting the same repository twice gives the same branch
ref.

**11.** The export doesn't delete the ref of a branch that has no check-ins left.

**12.** Each Fossil tag `sym-NAME` that currently applies to an exported
check-in is exported as the lightweight Git tag `refs/tags/NAME`, with NAME
changed by the rules in decision 8. The export looks at which tags apply now
and doesn't check their dates, so a tag that a sync brings with an older date
is still exported. A Git tag can only point to one commit, so a Fossil tag
that applies to several check-ins points to the newest of them, as
[mirrorlimitations.md](./mirrorlimitations.md) says. When a Fossil tag is
cancelled the export deletes the Git tag, and when a Fossil tag is moved it
moves the Git tag. If two Fossil tags would end up with the same Git name,
such as `a b` and `a_b`, the first in name order gets it, and the export
reports that the other wasn't exported.

**13.** The export owns `refs/tags/` in the mirror. If the mirror has no
record yet of the refs the export wrote (decision 14), the export treats
every branch, leaf and tag ref already in the mirror as its own. That means
it deletes any Git tag in the mirror that doesn't match a current Fossil tag,
such as a tag made by an earlier export where the Fossil tag was later
cancelled.

### Idempotent

**14.** The export keeps a record in the mirror of every ref it wrote. An
export has work to do if a check-in isn't in the mirror yet, or if any ref it
would write differs from that record, for example because a tag was added,
moved or cancelled, or a check-in was moved to another branch. We don't
compare times, because a sync can bring a tag or a check-in dated before the
last export. If there is no work to do, the export says "no changes" and does
nothing.

**15.** When an export has work to do, it sets all of its refs (branch refs,
leaf refs and tags) and deletes the leaf and tag refs it no longer writes, in
a single `git update-ref --stdin`. Git makes either all of those changes or
none of them. If the command fails, the export stops with an error and rolls
back what it recorded, the same as in decision 16. Any branch refs that
`git fast-import` had already moved (decision 17) stay moved until the next
export.

**16.** When `git fast-import` fails, `fossil git export` stops with an error and
rolls back what it recorded about the mirror, so the next export sends
those check-ins again.

**17.** The export runs `git fast-import` with `--force`, so the ref of a forked
branch can move from one leaf to the other. `git fast-import` also moves
branch refs by itself: when it finishes, it moves the ref of every branch it
added a commit to. That happens before the export sets the refs in
decision 15. `refs/heads/unknown` points to the last exported check-in that
has no `branch` tag, not the first.

### Corollaries of the export decisions

* The export never writes a commit twice, so a change made in Fossil after
  an export, such as an edited comment, date or user, doesn't show up in the
  mirror. Moving a check-in to another branch does show up, because each
  export updates the ref of every branch.
* The `manifest` files in each commit depend on the version of Fossil doing
  the export and on the `manifest` setting at the time, and each author's
  email comes from the user table of the repository the export runs in. So a
  mirror made again from scratch can have commits that differ from the
  commits in the old mirror.
* [fixing-fossil-exports-to-git.md](./fixing-fossil-exports-to-git.md)
  repairs an existing mirror in place with one `fossil git export --force`,
  which keeps every commit hash, and replaces the GitHub repository by rename
  and push, not by a forced push, so that the old repository stays available.

## Import: bringing a Git repository into Fossil

### Importing an ordinary Git repository

**18.** Without `--rename-master`, `fossil import --git` puts the commits of
Git's `master` on the main branch of the repository, usually trunk, and not on
a branch called `master`.

**19.** A Git commit specifies both author and committer, while a Fossil check-in has
a single username. By default Fossil keeps the committer's identity and time, and
discards the author; with `--use-author` it keeps the author instead.
The Fossil user is the login with
contact information corresponding exactly to the Git identity, `NAME <EMAIL>`. If there
is no such login, the Fossil user is the email address, and the name is not
kept. The time of the check-in is in UTC. A Git time zone is an ephemeral user interface concept
Fossil discards. `--attribute "EMAIL USER"` says which login to use for an email address.
Fossil records this in the `fx_git` table, where later imports use it, and
so `fossil git export` can map the email address to a login.

**20.** Git doesn't record renames. `fossil import --git` records a rename, as
`fossil mv` does, only where the stream has a rename command, but these are only
recorded by `git fast-export` with `-M`. `-M` deduces renames
by content similarity the same way `git log -M` does. Without `-M` a renamed file
shows up as one file deleted and another added, and Fossil's history of the
file stops at the rename, so a one-off import should use
`git fast-export --all -M`. A Git file copy is deduced by `-C`, and it becomes a new
file in Fossil because copies are not distinguished in Fossil.

**21.** `fossil import --git` makes a Fossil tag from a Git lightweight tag,
which is a ref with no tag object. That is the kind `fossil git export`
writes. `git fast-export` writes it as a `reset refs/tags/NAME` with a
`from` line. The tag has the date and user of its check-in, so two
imports of one stream give the same tag.

**22.** `git fast-export` walks the history and writes each commit under the
first ref that leads it to that commit. So any commit can arrive under a tag
ref or a leaf ref, not only a first check-in that has a tag. The import puts a
commit that arrives under a tag ref on the branch of its parent, or on the
main branch if it has no parent.

**23.** `fossil import --git` doesn't keep the Git commit hash, so a check-in
has no record of the commit it came from. The link can be kept outside the
repository with marks files: `git fast-export --export-marks=git.marks` writes
each mark with its Git hash, `fossil import --git --export-marks fossil.marks`
writes the same marks with their Fossil hashes, and joining the two files on
the mark gives the check-in of each commit. The marks files are also what an
incremental import (`fossil import --git --incremental`) needs.

The import doesn't keep Git signatures either. A Git signature signs the text
of the Git commit or tag, and a Fossil check-in has different text, so the
signature can't be checked against the check-in. `git fast-export` leaves the
signature out of every signed commit unless you give it
`--signed-commits=verbatim`, and `fossil import --git` stops at a stream that
has one. `git fast-export` stops at a signed tag unless you give it
`--signed-tags=strip`, which leaves the signature out, or
`--signed-tags=verbatim`, which puts the signature in the comment of the
Fossil tag. If the signatures matter to you, keep a copy of the Git
repository, such as a `git bundle`, where `git verify-commit` and
`git verify-tag` still work.

## Round-trips

Supporting round-tripping is not a main goal.

A round-trip (ie Fossil --> Git --> Fossil etc.) must not be an obvious
corruption mode. Round-trips sometimes happen by accident; it has happened to
us. On the other hand, data models and conventions differ so the compromises
chosen for a practical Fossil are amplified with round-tripping. Round-tripping
is not a good workflow in our view, nevertheless, we believe it does function,
it can be useful, and probably won't immediately corrupt the Fossil DAG.

When it comes to round-tripping, we still abide by the principle at the top of
this file that we do not add anything Git-specific to the Fossil DAG, even
though it would help round trips a lot. That means data will be lost on
re-import, such as the Git refs Fossil adds. The Git DAG may also have been
added to by the Git side, in fact we expect that, and we know that is going to
be problematic at times.

You have been warned, we do not recommend round-tripping. Really not.

### Importing a Git repo from a Fossil mirror

**24.** `fossil import --git` removes from each commit what the export added to
it: the `FossilOrigin-Name:` lines at the end of the message, and the files
`manifest`, `manifest.uuid` and `manifest.tags` at the top of the tree, which
the export writes when the `manifest` setting is on. If they were left in,
they would become part of each imported check-in in the Fossil DAG.

The files are only removed if the import can tell that the export wrote them.
It checks them against the check-in hash in the last `FossilOrigin-Name:`
line. The commit must have `manifest`, `manifest.uuid` or both.
`manifest.uuid` must be that hash followed by a newline. `manifest`, once the
line added by `sterilize_manifest()` is taken out, must have that hash. If the
checks pass, all three files are removed, and if not, none are. So a file that
a user called `manifest` and checked in is kept, even in a commit with a
`FossilOrigin-Name:` line.

A check-in imported from a mirror has the same comment and files as the
check-in it was exported from. If it is imported into a different repository
from the one the mirror was made from, it has no record of the hash of that
check-in. A commit made in Git on top of an exported one doesn't get those
files from its parent.

**25.** `fossil import --git` doesn't make a branch from a leaf ref. A commit
that `git fast-export` writes on `refs/heads/leaves/HASH` goes on the branch of
its parent, or on the main branch if it has no parent, so the other leaf of a
forked branch comes back as a second leaf of that branch. The ref itself is
lost. A ref only counts as a leaf ref if its name is `leaves/` followed by a
Fossil hash, so the import doesn't mistake an ordinary Git branch for one.

**26.** `fossil import --git` refuses a commit that has a `FossilOrigin-Name:`
line for a check-in already in the repository. It stops before writing
anything, reports the first such commit and its check-in, and goes on only with
`--force`. Otherwise importing a mirror into the repository it was made from
adds a copy of every check-in, with new hashes, and because each export sends
every check-in the mirror doesn't have, each further round-trip adds more
copies. The import doesn't match such a commit up with its existing check-in,
so importing a mirror into the repository it was made from can't bring back
commits made in Git.

