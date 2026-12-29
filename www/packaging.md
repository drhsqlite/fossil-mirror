# Notes for Packagers

This document is for people who are building Fossil for distribution in an
operating system or any other collection of packages. Fossil tries to support
distribution maintainers with their specific build/test/ci needs.

## Packaging in brief

*   Use the bundled SQLite if your policy allows it. While not mandatory,
    Fossil is an unusual application in that it is developed symbiotically
    with SQLite. If you do use a system SQLite, it needs to be **3.54.0 or
    later, built with FTS4, FTS5 and DBSTAT**.
*   State optional features explicitly, using `--json`, `--disable-fusefs`
    and the `--with-` options, because otherwise `configure` might surprise
    you with what it detects and enables. FUSE support is an example; if the
    build machine has libfuse then it will be enabled.
*   Set `SOURCE_DATE_EPOCH` for **every** `make` command, including
    `make install`. This is because every `make` command writes the time into
    the executable again, so without it the binary you install is not the
    one you tested.
*   `make install` only installs the executable. If you want the man page
    and shell completions, that is up to you.

Example:

    export SOURCE_DATE_EPOCH=...        # e.g. the release date
    export CFLAGS="$DISTRO_CFLAGS -ffile-prefix-map=$PWD=."
    export LDFLAGS="$DISTRO_LDFLAGS"
    ./configure --prefix=/usr --json --disable-fusefs
    make
    make test
    make install DESTDIR="$STAGING"

## Testing in brief

Fossil has an extensive test suite.

*   Choose one of three assurance levels: `smoke`, `ci` or `stress`.
    `make test` is the same as `smoke`. `make test TESTFLAGS="-assurance ci"`
    adds the `powerloss` tests and the rest of the hand-written cases. The
    `stress` level will take some time even on a fast machine.
*   Tests work even if there is no networking, not even loopback. Some tests
    such as `http`, `unversioned` and the HTTP tests in `sync` are
    automatically skipped in this case.
*   The tests set `USER` themselves, so they don't depend on the build
    environment. They will run correctly as the root user if that's what your
    system uses.
*   Full test output is in `fossil-test-PID.log` in the temporary directory,
    and `make test` prints its path.


## Source Archive

Build from a release tarball or an archive of a specific check-in. Keep the
`manifest`, `manifest.uuid` and `VERSION` files in the root directory because
they are used to fill in `fossil version`. `configure` succeeds without the
manifest files, but `make` does not.

The path of the source and build directories must not contain spaces.


## Dependencies

| Dependency      | Needed  | Notes                                                            |
|-----------------|---------|------------------------------------------------------------------|
| C compiler, `make` | build |                                                                |
| zlib            | yes     | The system library is used by default                            |
| OpenSSL         | yes     | `configure` fails without it unless given `--with-openssl=none`. `fossil tls-config show -v` recommends 3.5.1 or later |
| SQLite          | bundled | See below                                                        |
| libfuse 2       | no      | Detected automatically                                           |
| Tcl             | no      | Build: only with `--with-tcl`. Tests: `tclsh` 8.6 or later is required |
| Python 3        | tests   | `make test` fails without it                                     |
| `git`, `openssl` | tests  | Tests that need them are skipped if they are missing             |
| `tclsh`, `wish` | no      | Run time, for `fossil diff --tk`. A suggested dependency is enough |
| `ssh`           | no      | Run time, for `ssh:` URLs and remote `diff --tk`                 |

Please do not ship a general-purpose package built with `--with-openssl=none`.
Such a build cannot use `https:` URLs, and so cannot clone from many public
repositories, including Fossil's own.


## SQLite

Fossil is very particular about SQLite version and build options. The bundled
copy may be newer than the latest SQLite release, which is one of many reasons
we prefer you don't use a system SQLite if at all possible.

If your policy forbids bundled libraries:

    ./configure --disable-internal-sqlite

and make sure of the following.

*   **Version 3.54.0 or later, at run time too.** Fossil checks when it
    starts, and refuses to run with anything older. Put the version in the
    package's run-time dependency, not only in the build dependency. The
    minimum can change with each Fossil release, so have your build script
    ask for it:

        ./configure --print-minimum-sqlite-version

*   **`SQLITE_ENABLE_FTS4`, `SQLITE_ENABLE_FTS5` and
    `SQLITE_ENABLE_DBSTAT_VTAB`.** `configure` checks for all three. If the
    run-time library lacks FTS5, every command that opens a repository prints
    errors, and creating a search index fails with "no such module: fts5".

Check the finished package. The first command must list your SQLite library,
and the last must not report an error:

    ldd fossil | grep sqlite
    fossil version -v
    fossil init /tmp/t.fossil
    fossil fts-config index on -R /tmp/t.fossil


## Configure Options

Features that depend on what is installed make for packages that differ from
one build machine to the next. We suggest deciding each of these explicitly:

| Option                     | Default       | Suggestion                                           |
|----------------------------|---------------|------------------------------------------------------|
| `--json`                   | off           | Enable. It adds no dependency                        |
| `--disable-fusefs`         | auto-detected | Disable, or declare a dependency on libfuse 2        |
| `--with-tcl`               | off           | Leave off unless users ask for it                    |
| `--with-th1-docs`          | off           | Leave off. Read the security notes in [TH1](./th1.md) first |
| `--with-th1-hooks`         | off           | Leave off unless users ask for it                    |
| `--static`                 | off           | Leave off, except for a separate static package      |

### Compiler flags

`configure` honors `CC`, `CFLAGS` and `LDFLAGS` from the environment or the
`./configure` command line. The default `CFLAGS` is `-g -Os`. User `CFLAGS`
override that default, including `CFLAGS` set for `make`. Project flags such
as `-Wall` stay in front of `CFLAGS`, so a later user flag can override them.
To see the compiler commands, just run `make`: there is no quiet mode to turn
off.

### Cross-compiling

The build compiles and runs several small programs on the build machine, using
`CC_FOR_BUILD`. They are given the same `CFLAGS` as the target. If those
contain target-specific options such as `-march` or `-mbranch-protection`,
override them:

    make BCCFLAGS="-O1"

### Runtime search paths

`configure` doesn't add an rpath for the `-L` directories it uses, because a
library can be in one directory at build time and in another when Fossil runs.
If `configure` finds OpenSSL with `pkg-config`, it uses the linker flags from
the `.pc` file, including any `-Wl,-R`. For any other library directory that
the runtime linker doesn't search, put the runtime path in `LDFLAGS`:

    LDFLAGS="-Wl,-R/opt/pkg/lib" ./configure --with-openssl=/opt/pkg

Check with:

    readelf -d fossil | grep -E 'RPATH|RUNPATH'

### System autosetup

You may delete everything in `autosetup/` **except `local.tcl`**, which belongs
to Fossil. If `autosetup/autosetup` is missing, `configure` runs the
`autosetup` found on `PATH`. The bundled version is 0.7.2.


## Reproducible Builds

Two builds in different directories give identical binaries if you:

*   set `SOURCE_DATE_EPOCH` to the same value;
*   pass `-ffile-prefix-map=$PWD=.` in `CFLAGS`, as debugging information
    otherwise records the build path; and
*   use the same layout each time. In-tree and out-of-tree builds differ,
    because source file names are compiled in.

**`SOURCE_DATE_EPOCH` matters when installing, too.** Every `make` command,
including `make install`, regenerates `VERSION.h` and links the executable
again. The current time goes into that file if `SOURCE_DATE_EPOCH` is not set,
so the binary installed is then not the one that you built and tested. Either
set the variable throughout, or copy the executable into place yourself.


## Testing

*   Set `TMPDIR` to a directory that your build system keeps if you want the
    log of a failed run.
*   For release builds consider `make test TESTFLAGS="-assurance ci"`, which
    needs a C compiler for the `powerloss` tests.
*   The tests for JSON, TH1 docs, TH1 hooks and Tcl only run on a Fossil
    built with those features. `configure --with-all-features` enables all
    four, and `make test-full` makes that build in `bld/test-full` and runs
    the tests on it, so you can test them without shipping them.

See [the test suite's README](../test/README.md) for details.


## Installing

`make install` copies the executable to `$(DESTDIR)$prefix/bin`, and does
nothing else. `--bindir` and `--mandir` have no effect. Please also install:

| Source                             | Typical destination                              |
|------------------------------------|--------------------------------------------------|
| `fossil.1`                         | `/usr/share/man/man1/fossil.1`                   |
| `tools/fossil-autocomplete.bash`   | `/usr/share/bash-completion/completions/fossil`  |
| `tools/fossil-autocomplete.zsh`    | `/usr/share/zsh/site-functions/_fossil`          |
| `COPYRIGHT-BSD2.txt`               | wherever you put licenses                        |

Skins, help text and web assets are compiled into the executable, so there is
no data directory.

Do not install the executable setuid or setgid.

### Services

Please do not start a Fossil server by default. There is no repository that a
package could sensibly choose to serve. If you ship a service file, leave it
disabled, and run it as a dedicated unprivileged user that owns the
repositories. Examples are in
[the server documentation](./server/debian/service.md).


## Bundled Code and licensing

Fossil is under the 2-clause BSD license. For your license and bundled-library
records, the source tree also includes:

*   SQLite, in `extsrc/` (public domain)
*   Pikchr, in `extsrc/` (Zero-Clause BSD)
*   linenoise, in `extsrc/` (2-clause BSD)
*   cson, in `extsrc/`, under its own permissive license
*   Marc Stevens' SHA-1 collision detection, in `src/sha1hard.c` (MIT)
*   zlib, in `compat/zlib/`, not used on Unix unless requested
*   Tcl headers, in `compat/tcl-*/`, used only for private stubs
*   autosetup, in `autosetup/`, used only to build

`extsrc/pikchr.wasm` and `extsrc/pikchr.js` are precompiled from `pikchr.c`
with Emscripten. If your policy requires everything to be built from source,
see [Building WebAssembly Components](./build.wiki#wasm).


## Patches and Problems

We love to receive build and test fixes. Post to
[the forum](https://fossil-scm.org/forum), saying which check-in you are
building, and attach `config.log`.

If you patch Fossil in a way that users might notice, please say so in your
package's documentation, and ask users to report problems to you first.
