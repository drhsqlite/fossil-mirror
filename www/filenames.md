# File names

This draft policy describes how Fossil handles filenames, covering:

* the file names allowed in a repository
* the names `fossil add` will accept
* Fossil behavior when a check-out's file system can't correctly or
  safely represent a name in the repository

File names across platforms is a difficult topic,
[much discussed](#discussion) on the Fossil forum. The
[Known inconsistencies](#inconsistencies) section below addresses
problems in Fossil's behavior that we should address in future.

## Policy

*   **A name in the repository is a unique sequence of bytes.** Two names are
    the same file only if their bytes are the same. Thus `README` and
    `readme` are two files, and so are the two ways Unicode can spell
    "é". A repository on any platform can hold both. A check-out can
    hold both only on a file system that distinguishes them. Most
    but not all Linux/Unix type file systems do, and most Windows
    and macOS filesystems do not, and there are other operating systems
    supported by Fossil which are different again.

*   **Fossil never lets one tracked file overwrite another.** Where a file
    system would interpret two files in the repository as the same name a
    check-out would cause one to overwrite the other. In this case Fossil
    refuses to write anything to disk. This is detected by asking the file
    system, because it is impractical and unmaintainable to keep a table
    tracking the rules every filesystem uses to compare or validate names.
    Unfortunately filesystems cannot always be probed like this, one example
    being for file names containing ":" on Windows NTFS which has a special
    meaning and so Fossil must not use it, but it is also a valid NTFS
    character.

*   **`fossil add` has knowledge about illegal names on many platforms** By
    default, Fossil will prevent you adding a name that can't be checked out on
    another platform. If you don't care about other platforms you can override
    this.

*   **Fossil on Windows translates some characters.** A name with a
    character that Windows forbids is checked out under a different
    name on disk and read back under the name the repository has. In this
    special subset of cases Fossil does round-trip translations, which is
    quite different from Unicode and other examples.

## File names in the repository

A file name is UTF-8 text, relative to the top of the check-out, with
`/` between its parts. A name doesn't start or end with `/`, and its
parts can't be empty, `.` or `..`.

[`fossil add`](/help/add) is stricter than the repository, rejecting file names
that are valid to store in the Fossil DAG. `add` skips a
name, with the warning "filename contains illegal characters", if the
name has:

*   bytes that aren't valid UTF-8
*   a character above U+FFFF, such as most emoji
*   a character in the private use area U+E000 to U+F8FF

On Unix, `fossil add` converts a backslash `\` to a forward slash `/`.

The reason the repository is more relaxed than `add` is because a sync,
[`fossil import`](/help/import) or a check-in from an older Fossil can bring in
names that `fossil add` would skip.

Fossil reserves some names for itself, and `fossil add` skips them without a
warning: `_FOSSIL_`, `.fslckout`, their `-journal`, `-wal`
and `-shm` files, the repository file if it's inside the check-out, and
`manifest`, `manifest.uuid` and `manifest.tags` when the
[`manifest`](/help/manifest) setting asks for them.

## Windows device names

Windows won't create a file called `CON`, `PRN`, `AUX`, `NUL`, `COM0`
to `COM9` or `LPT0` to `LPT9`, in upper or lower case, with or without
an extension, in any directory. `fossil add` on every platform refuses
such a name and adds nothing, so that a Unix user doesn't make a
check-in that Windows users can't open. Give `--allow-reserved` to add
it anyway on non-Windows operating systems.

## Letter case

The [`case-sensitive`](/help/case-sensitive) setting says whether names
that differ only in letter case are different files in a check-out. It
is on by default on Unix, and off on Windows, macOS and Cygwin. The
`--case-sensitive` option overrides it for one command.

With the setting off, Fossil compares names ignoring the case of the
letters A to Z, and refuses to open, update or commit a check-out where
two tracked names are then the same.

On every platform, `fossil add` warns when a name it adds differs only
in letter case from another name in the check-out. That comparison uses
Unicode case folding, so it also catches `Ärger.txt` and `ärger.txt`.
It's a warning and the file is still added.

## Asking the file system

A file system that ignores case does it for more letters than A to Z,
and some also treat the two Unicode spellings of "é" as one name. They
don't all use the same rules, and Fossil doesn't try to copy them.

Before `fossil open`, `fossil checkout`, `fossil update` or
`fossil merge` writes any file, Fossil makes a temporary directory
named `.fossil-name-probe-` and a random number at the top of the
check-out. It then creates an empty file there for each name that
could collide:

*   names with a character outside ASCII
*   names that differ from another name only in letter case
*   names with a part that ends in a dot or a space, and names that
    differ from such a name only in dots, spaces and letter case
*   names with a control character or one of `" * : < > ? |`

If a name is already there when its turn comes, the file system thinks
it's the same file as an earlier one. Fossil lists those names, removes
the directory, and stops without changing any files. You then rename
one of the files in the repository from a check-out that can hold both,
or use a file system that keeps them apart.

Fossil first tries five pairs of test names in that directory. If the
file system keeps each pair apart, as most Unix file systems do, the
other names aren't tested.

After the files are written, Fossil reads the directories back and
warns about any name the file system didn't keep as written.

## Characters forbidden by Windows

Windows doesn't allow `" * : < > ? |` or the control characters U+0001
to U+001F in a file name. Fossil on Windows writes each of them as the
private use character U+F000 plus its code, so `a:b` is on disk as `a`,
U+F03A, `b`. Cygwin does the same, so a Cygwin shell shows the name you
expect, and Windows Explorer shows a box. When Fossil reads a directory
it turns those characters back, so the repository and the other
platforms only ever see `a:b`.

Windows also drops a dot or a space from the end of each part of a
name, so `notes.` is on disk as `notes`. Fossil doesn't translate
these, and doesn't put the dot or space back when it reads the name.

## macOS

HFS+ stores names decomposed: "é" as `e` followed by U+0301. Fossil on
macOS turns names it reads from a directory back into the composed
form, which is the form almost every repository uses.

## <a id="inconsistencies"></a>Known inconsistencies

*   `fossil add` on Unix accepts the characters Windows forbids, and
    names that end in a dot or a space, without a warning. Compare with
    the device names, which it refuses.
*   `fossil add` accepts a name with a newline in it, and
    [the file format](./fileformat.wiki) says it's not allowed.
*   `fossil add` skips a name with illegal characters and still exits
    with success.
*   A name can have a character above U+FFFF or in the private use area
    if it came from `fossil import` or a sync, but not from
    `fossil add`.
*   Fossil doesn't check the length of a name against any platform's
    limit.
*   The reading-back check after files are written only looks at names
    outside ASCII and names that differ in letter case.
*   On Windows, Fossil translates a forbidden character in both
    directions and does nothing about a dot or a space at the end of a
    name. `a:b` comes back from disk as `a:b`. `notes.` comes back as
    `notes`.
*   On Windows, Fossil turns the private use characters back for every
    name it reads, including a file it didn't write. A file that
    really is called `a`, U+F03A, `b` is read as `a:b`.

## Needs testing

These statements come from reading the source and haven't been run on
the platform they describe:

*   the translation of forbidden characters on Windows
*   that Fossil with the name probe refuses a check-out with both `a:b`
    and `a`, U+F03A, `b` on Windows, and one with both `notes.` and
    `notes`
*   that `notes.` with no `notes` in the same directory checks out on
    Windows as `notes` and is then reported by `fossil extras`
*   that a name HFS+ stores decomposed isn't reported by the
    reading-back check on macOS

## <a id="discussion"></a>Discussion

*   [Files named "AUX" on Windows][ml2016], on the fossil-users
    mailing list in 2016: a repository converted on Linux had a file
    called `aux.h` and wouldn't open on Windows.
*   [Proposed: Block "fossil add" of new files with reserved
    names][f2021], on the forum in 2021: the proposal that became
    `--allow-reserved`, with a list of the other name problems that
    `fossil add` could warn about.
*   [The "add" command should not directly use explicitly provided
    path parts (case sensitivity problem)][f2024], on the forum in
    2024: `fossil add` on a case-insensitive file system recorded the
    case typed on the command line and not the case on disk.
*   [ADDREMOVE command simultaneously add and delete same
    file][f2025], on the forum in 2025: `Fußball` and `Fussball`, and
    the two spellings of "é".
*   [New test suite ready for testing][f2026], on the forum in 2026:
    the developers decided that the next release won't support
    Unicode case folding.

[ml2016]: https://www.mail-archive.com/fossil-users@lists.fossil-scm.org/msg23919.html
[f2021]:  https://fossil-scm.org/forum/forumpost/5116485456a2c08c
[f2024]:  https://fossil-scm.org/forum/forumpost/b040be7817aaea51
[f2025]:  https://fossil-scm.org/forum/forumpost/1826ab2c05353371
[f2026]:  https://fossil-scm.org/forum/forumpost/36e99b5add93a440
