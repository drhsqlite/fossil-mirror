# JSON API: Hacker's Guide
([&#x2b11;JSON API Index](index.md))

Jump to:

* [Before Committing Changes](#before-committing)
* [JSON C API](#json-c-api)
* [Reporting Errors](#reporting-errors)
* [Getting Command Arguments](#command-args)
* [Creating JSON Data](#creating-json)
    * [Creating JSON Values](#creating-json-values)
    * [Converting SQL Query Results to JSON](#query-to-json)

This section will only be of interest to those wanting to work on the
Fossil/JSON code. That said...

If you happen to hack on the code and find something worth noting here
for others, please feel free to expand this section. It will only
improve via feedback from those working on the code.

---

<a id="before-committing"></a>
# Before Committing Changes...

Because this code lives in the trunk, there are certain
guidelines which must be followed before committing any changes:

1.  Read the [checkin preparation list](/doc/trunk/www/checkin.wiki).
2.  Clients depend on the replies as they are. Do not rename or remove a
    key, or change the type of a value, except to correct an error. The
    file `test/json-shape.txt` has every key of every reply, and the type
    of its value, and `make test` compares the replies with it. See
    [`test/README.md`](/doc/trunk/test/README.md) for how to change it.
3.  Several `src/json_*.c` handlers now call shared repository cores in
    other files, including `src/branch.c`, `src/browse.c`, `src/finfo.c`,
    `src/tag.c`, and `src/timeline.c`. A change in those cores can affect
    CLI, HTML, and `/json` together. Formatters and reply keys still live
    in the JSON handlers. `src/json.c` also writes the JSON of other
    pages and commands, such as `fossil timeline --json`. When in doubt,
    create a branch and post a request for a review.
4.  The Golden Rule is: *do not break the trunk build*.


<a id="json-c-api"></a>
# JSON C API

All JSON in Fossil is written and read by the
[JSON functions of SQLite](https://sqlite.org/json1.html), through a small
set of functions at the start of [`src/json.c`](/finfo/src/json.c). *Do
not write JSON with `printf()`-style functions, or read it with your own
code.* That is how errors in quoting and escaping get in.

The functions use a database connection of their own, not the one for the
repository. Thus an error can be reported as JSON even if there is no
repository, or if it is locked or damaged.

A JSON document is written from start to end into an object of type
`Json`. `json_finish()` and `json_print()` are the only ways to get the
finished text. They check that it is valid JSON, and stop Fossil with an
error if not. They also make sure that it is valid UTF-8: old repositories
can have text in other encodings, and each byte that is not part of a
UTF-8 character is read as ISO 8859-1.

Input must be JSON as defined by RFC 8259. JSON5, which SQLite can also
read, is refused. `json_members()` gives the members of an object as a
list of `JsonMember`, with the type of each value. If a key is repeated in
the input, the first counts.



<a id="json-commands"></a>
# Architecture of JSON Commands

In order to consolidate CLI/HTTP modes for JSON handling, this code
foregoes fossil's conventional command/path dispatching mechanism. Only
the top-most "json" command/path is dispatched directly by fossil's
core. The disadvantages of this are that we lose fossil's conventional
help text mechanism (which is based on code comments in the
command/path's dispatcher impl) and the ability to write abbreviated
command names in CLI mode ("json" itself may be abbreviated, but not the
subcommands). The advantages are that we can handle CLI/HTTP modes
almost identically (there are a couple of minor differences) by unifying
them under the same callback functions much more easily.

The top-level "json" command/path uses its own dispatching mechanism
which uses either the path (in HTTP mode) or CLI positional arguments to
dispatch commands (stopping at the first "flag option" (e.g. -foo) in
CLI mode). The command handlers are simply callback functions which
get a `Json` and write the "payload" of the response to it. If they write
nothing then the response has no payload. On error these callbacks set the
internal JSON error state (detailed in a subsection below) and return. The
top-level dispatcher then creates a response envelope and sends it with the
"payload" from the command (if any) to the caller. If a callback sets
the error state, the top-level dispatcher takes care to set the error
information in the response envelope. In summary:

-   The top-level dispatchers (`json_page_top()` and `json_cmd_top()`)
    are called by fossil's core when the "json" command/path is called.
    They initialize the JSON-mode global state, dispatch the requested
    command, and handle the creation of the response envelope. They
    prepare all the basic things which the individual subcommands need
    in order to function.
-   The command handlers (most are named `json_page_something()`)
    implement the `fossil_json_f()` callback interface (see
    [`src/json_detail.h`](/finfo/src/json_detail.h)). They are
    responsible for permissions checking, setting any error state, and
    writing a payload (if needed - not all commands have a
    payload). It is strictly forbidden for these callbacks to produce
    any output on stdout/stderr, and doing so effectively corrupts the
    out-bound JSON and HTTP headers.

There is a wrench in all of that, however: the vast majority of fossil's
commands "fail fast" - they will `exit()` if they encounter an error. To
handle that, the fossil core error reporting routines have been
refactored a small bit to operate differently when we are running in
JSON mode. Instead of the conventional output, they generate a JSON
error response. In HTTP mode they exit with code 0 to avoid causing an
HTTP 500 error, whereas in CLI mode they will exit with a non-0 code.
Those routines still `exit()`, as in the conventional CLI/HTTP modes, but
they will exit differently. Because of this, it is perfectly fine for a
command handler to exit via one of fossil's conventional mechanisms
(e.g. `db_prepare()` can be fatal, and callbacks may call `fossil_panic()`
if they really want to). One exception is `fossil_exit()`, which does
_not_ generate any extra output and will `exit()` the app. In the JSON
API, as a rule of thumb, `fossil_exit()` is only used when we *want* a
failed request to cause an HTTP 500 error, and it is reserved for
allocation errors and similar truly catastrophic failures. That said...
the functions that write JSON exit on such errors themselves, so the
command handlers need not check for them.

<a id="reporting-errors"></a>
# Reporting Errors

To report an error from a command callback, one abstractly needs to:

-   Set g.json.resultCode to one of the `FSL_JSON_E_xxx` values
    (defined in [`src/json_detail.h`](/finfo/src/json_detail.h)).
-   *Optionally* set `g.zErrMsg` to contain the (dynamically-allocated!)
    error string to be sent to the client. If no error string is set
    then a standard/generic string is used for the given error code.
-   Clean up any resources created so far by the handler.
-   Return. The dispatcher discards whatever was written to the payload,
    even if it is incomplete, and does not include it in the error response.

That normally looks something like this:

```
if(!g.perm.Read){
  json_set_err(FSL_JSON_E_DENIED, "Requires 'o' permissions.");
  return;
}
```

`json_set_err()` is a variadic printf-like function, and can use the
printf extensions supported by mprintf() and friends (e.g. `%Q` and `%q`)
(but they are normally not needed in the context of JSON). If the error
string is NULL or empty then `json_err_cstr(errorCode)` is used to fetch
the standard/generic error string for the given code.

When control returns to the top-level dispatching function it will check
`g.json.resultCode` and, if it is not 0, create an error response using
the `g.json.resultCode` and `g.zErrMsg` to construct the response's
`resultCode` and `resultText` properties.

If a function wants to output an error and exit by itself, as opposed
to returning to the dispatcher, then it must behave slightly
differently.  See the docs for `json_err()` (in
[`src/json.c`](/finfo/src/json.c)) for details, and search that file
for various examples of its usage. It is also used by fossil's core
error-reporting APIs, e.g. `fossil_panic()` (defined in [`src/main.c`](/finfo/src/main.c)).
That said, it would be "highly unusual" for a callback to need to do
this - it is *far* simpler (and more consistent/reliable) to set the
error state and return to the dispatcher.

<a id="command-args"></a>
# Getting Command Arguments

Positional parameters can be fetched usinig `json_command_arg(N)`, where
N is the argument position, with position 0 being the "json"
command/path. In CLI mode positional arguments have their obvious
meaning. In HTTP mode the request path (or the "command" request
property) is used to build up the "command path" instead. For example:

CLI: `fossil json a b c`

HTTP: `/json/a/b/c`

HTTP POST or CLI with `--json-input`: /json with POSTed envelope
`{"command": "a/b/c" …}`

Those will have identical "command paths," and `json_command_arg(2)`
would return the "b" part.

Caveat: a limitation of this support is that all CLI flags must come
*after* all *non-flag* positional arguments (e.g. file names or
subcommand names). Any argument starting with a dash ("-") is considered
by this code to be a potential "flag" argument, and all arguments after
it are ignored (because the generic handling cannot know if a flag
requires an argument, which changes how the rest of the arguments need
to be interpreted).

To get named parameters, there are several approaches (plus some special
cases). Named parameters can normally come from any of the following
sources:

-   CLI arguments, e.g. `--foo bar`
-   GET parameters: `/json/...?foo=bar`
-   Properties of the POST envelope
-   Properties of the `POST.payload` object (if any).

To try to simplify the guessing process the API has a number of
functions which behave ever so slightly differently. A summary:

-   `json_getenv()` and `json_getenv_TYPE()` search the so-called "JSON
    environment," which is a superset of the GET/POST/`POST.payload` (if
    `POST.payload` is-a Object).
-   `json_find_option_TYPE()`: searches the CLI args (only when in CLI
    mode) and the JSON environment.
-   The use of fossil's `P()` and `PD()` macros is discouraged in JSON
    callbacks because they can only handle String data from the CLI or
    GET parameters (not POST/`POST.payload`). (Note that `P()` and `PD()`
    *normally* also handle POSTed keys, but they only "see" values
    posted as form-urlencoded fields, and not JSON format.)
-   `find_option()` (from `src/main.c`) "should" also be avoided in
    JSON API handlers because it removes flag from the g.argv
    arguments list. That said, the JSON API does use `find_option()` in
    several of its option-finding convenience wrappers.

For example code: the existing command callbacks demonstrate all kinds
of uses and the various styles of parameter/option inspection. Check out
any of the functions named `json_page_SOMETHING()`.

<a id="creating-json"></a>
# Creating JSON Data

<a id="creating-json-values"></a>
## Creating JSON Values

This handler writes the payload
`{"name":"trunk","isLeaf":true,"counts":[1,2]}`:

```c
static void json_page_example(Json *pPay){
  json_open_object(pPay, 0);
  json_add_str(pPay, "name", "trunk");
  json_add_bool(pPay, "isLeaf", 1);
  json_open_array(pPay, "counts");
  json_add_int(pPay, 0, 1);
  json_add_int(pPay, 0, 2);
  json_close(pPay);
  json_close(pPay);
}
```

The second argument is the key. It is 0 for an element of an array, and
for the document itself. The keys of an object must differ.

-   `json_add_str()` *omits the key* if the string is NULL. Use
    `json_add_str_or_null()` to get `null` instead.
-   `json_add_strf()` takes a format and arguments, as `mprintf()` does. Do
    not give `json_add_str()` text that is a format, or `json_add_strf()`
    text that is not.
-   Use `json_add_bool()` for Booleans. SQLite has no Boolean type, so a
    Boolean column of a query would otherwise become 0 or 1.
-   `json_add_int()` takes 64-bit integers. JavaScript only has 53 bits of
    precision.
-   `json_add_json()` adds another `Json` as a value.

A command other than `fossil json` uses `json_init()` first, and
`json_print()` last. There are no error codes for it: it calls
`fossil_fatal()` as usual, before it prints anything.


<a id="query-to-json"></a>
## Converting SQL Query Results to JSON

Prefer a query that already returns JSON.  `json_add_sql()` runs one
SELECT whose first column is a JSON value, repairs UTF-8 the same way
`json_finish()` does, and adds that value under the given key.  A list
or object from the repository is usually `json_group_array()` or
`json_group_object()`:

```c
json_add_sql(pPay, "branches",
  "SELECT json_group_array(name) FROM ("
  "  SELECT name FROM tag WHERE ..."
  ")");
```

This SQLite returns `[]` and `{}` for an empty `json_group_array` or
`json_group_object`.  That matches endpoints that always send an array
or object.  When the reply omits the key instead, return SQL NULL for
no rows: `json_add_sql()` leaves the document unchanged on NULL.

`json_object()` keeps a NULL value as JSON `null`.  Several handlers
omit a key instead, the same way `json_add_str()` does.  Optional keys
use `json_patch()`:

```c
json_patch(json_object('name', name),
  CASE WHEN uuid IS NULL THEN '{}'
       ELSE json_object('uuid', uuid) END)
```

A Boolean stays a Boolean only if the SQL produces JSON true or false.
`json(iif(isLeaf,'true','false'))` is one way.  A 0 or 1 would change
the reply type.  `json_object()` cannot hold a BLOB, so cast repository
values with `CAST(value AS TEXT)`.

When the rows of a prepared statement are the payload, use
`json_add_stmt_rows()`.  `/json/query` and `/json/report/run` do that
because the column list is not known in advance:

```c
Stmt q = empty_Stmt;
db_prepare(&q, "SELECT a AS a, b AS b, c AS c FROM foo");
json_add_stmt_rows(pPay, "rows", &q, 1, 0, 0);
db_finalize(&q);
// side note: if db_prepare()/finalize() fail (==they exit())
// then a JSON-format error reponse will be generated.
```

The fourth argument is true when each row is an object whose keys are
the column names, and false when each row is an array of values.  A
positive fifth argument stops after that many rows.  The last argument
makes an empty result JSON `null` instead of `[]`.

`json_add_row()` adds the current row as an object.
`json_add_column()` adds a single column. Numbers stay numbers, and NULL
becomes `null`. A BLOB is read as text, up to its first zero byte. **The
moral of this story is:** *do not use these functions to fetch binary
data*. JSON doesn't do binary.

**Note the seemingly superfluous use of the "AS" clause in the above
SQL.** Having them is actually significant! If a query does *not* use AS
clauses, the row names returned by the db driver *might* be different
than they appear in the query (this is documented behaviour of sqlite3).
Because the JSON API needs to return stable field names, we need to use
AS clauses to be guaranteed that the db driver will return the column
names we want. Note that the AS clause is often used to translate column
names into something more JSON-conventional or user-friendly, e.g.
"SELECT cap AS capabilities...".
