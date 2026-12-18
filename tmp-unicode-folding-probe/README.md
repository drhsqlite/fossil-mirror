# Detect file name collisions on case-insensitive file systems

Fossil folds the A-Z when it compares file names with `case-sensitive` off.
Case-insensitive file systems, such as those on macOS and Windows, fold letters
in non-ASCII scripts too, and macOS also normalizes Unicode, each by its own
rules.  So there will be collisions: two names that Fossil in the Fossil DAG
which Fossil treats as different files, such as `Ärger.txt` and `ärger.txt`,
are likely to become one file on disk. The filesystem algorithm will determine
which file wins or what other effect there may be. Fossil has no idea what's
going to happen, only that there is likely going to be a problem, so we probe
first.

Fossil now detects collisions and refuses any action that would trigger one.
On `checkout`, `open`, `update` and `merge` we do a test run first. Files
with at-risk names are are created in a temporary directory on the
case-insensitive file system. If there's a collision Fossil stops.

## Scope

* Two names in the repository that the check-out's file system stores
  as one file.
* A name the file system did not keep as written, such as a name that
  HFS+ stored decomposed.
* Names that differ only in letter case, warned about at `fossil add`
  and `addremove`, for a repository that will be checked out on macOS
  or Windows.
* A case-only rename outside ASCII in `fossil mv`, such as `ä.txt` to
  `Ä.txt`.

## Testing

`repro/run.sh FOSSIL` builds `LD_PRELOAD` shims and runs 
reproducers against supplied binary.
`nocase-fs.so` makes a directory tree fold letter case with
`towlower()` like NTFS and APFS, and `nfd-readdir.so` makes
`readdir()` return "ä" decomposed like HFS+.

These are the scripts demonstrating the new errors:

* `t-probe.sh` opens a repository with `README` and `readme` in a
  case-insensitive directory.
* `t-probe-unicode.sh` does the same with `Ärger.txt` and `ärger.txt`.
* `t-merge-probe.sh` merges a branch that adds `readme` into a trunk
  that has `README`. 
* `t-merge-rename.sh` merges a branch that renames `README` to
  `readme`, which should always succeeds.
* `t-mv-rename.sh` renames `README` to `readme` and `ä.txt` to `Ä.txt`
  with `fossil mv --hard` and `case-sensitive` off.
* `t-update-rename.sh` updates to a branch that renames `README` to
  `readme`, with and without a local edit to `README`.
* `t-nfd.sh` opens a repository with `härte.txt` while `readdir()`
  returns it decomposed. This is a warning.
* `t-case.sh` shows the warnings at `fossil add` (but not on Linux,
  obvs)

The three rename scripts print the renamed file's content.  The file is
missing where Fossil writes the new name and then deletes the old one,
since a case-insensitive file system treats both names as one file.

`unicode-pathnames.test` adds names such as `ÄRGER.TXT` to a check-out that
has `ärger.txt`, with `case-sensitive` on.  The new warning at `fossil
add` goes to standard error, so the test log shows "ERROR (1)" for those
three commands, though `fossil add` exits with status 0 and the tests
pass.

## Performance (ie not a DOS)

`repro/t-time.sh FOSSIL [N [NOCASE_SHIM]]` times an `update` that
changes one file and an `open`, in a check-out with N non-ASCII names.
With N=20000 on ext4 on a slow old machine:

| | without the probe | with the probe |
|---|---|---|
| `update` changing one file | 0.5 s | 1.0 s |
| `open` | 1.7 s | 2.1 s |
| `open` in a directory the shim makes case-insensitive | 2.2 s | 3.9 s |

## How it works

`vfile_probe_names()` in `src/vfile.c` runs before `checkout`, `open`,
`update` and `merge` change any check-out file.  It creates each name at
risk as an empty file in a temporary directory beneath the check-out
root.  A name that already exists when its turn comes is the same file,
to that file system, as one created before it, and Fossil stops with "No
files were changed" and lists the names.  The names at risk are names
outside ASCII and names that equal another under Unicode case folding.
If the temporary directory can't be created, Fossil stops.

Before testing the names, `vfile_dir_folds_names()` creates three test
files in the temporary directory and looks each one up under another
spelling: a different ASCII case, a different non-ASCII case, and a
different Unicode normalization.  If the file system keeps all three
spellings distinct, as most Linux file systems do, the names aren't
tested.  ext4 can fold case in some directories and not others, and the
test only looks at the check-out root.

`vfile_check_names_on_disk()` runs after the files are written and
warns about any name the file system did not keep as written.  It reads
the directories that hold names at risk, and looks each name up in an
indexed table.

The Unicode case folding chooses which names to probe and which to warn
about at `fossil add`.  It calls `unicode_fold()` in `src/unicode.c`,
which Fossil copied from SQLite's FTS5, and adds no tables.  The
comparison functions, `fossil_unicode_stricmp()` and the SQL
function `unicode_casefold()`, are in `src/encode.c` with
`fossil_utf8_read()`.  The probe itself doesn't depend on them, since
it asks the file system.

`vfile_check_case_collisions()` runs first and refuses names
that differ only in A to Z when `case-sensitive` is off.  The probe also
runs when `case-sensitive` is on, for a check-out on a case-insensitive
file system.  It doesn't cover other rules a file system applies to
ASCII names, such as Windows ignoring a trailing dot or space.
