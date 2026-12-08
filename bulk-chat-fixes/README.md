# fossil(1) /chat fixes with tests

Fixes for Fossil chat.js. Original proposal from Karl Lehenbauer, corrected by Dan Shearer and submitted here for Stephan's review. The last patch is a
modification to Preview, can be discarded without affecting the bugfixes.

## Workflow

Apply the patches in number order from small-fixes branch.

All apply from the root with:

  patch -p1 --fuzz=0 --no-backup-if-mismatch < "bulk-chat-fixes/$p.patch" 

Review each patch with `fossil diff` and run the checks in [`test/`](test/). 

No new files created.

Don't forget to remove `fossil rm --hard bulk-chat-fixes/` and commit that separately.

## What the patches cover

* **You have to click the input field again after closing a view (01).**
* **Back leaves `/chat` when the search view is open (02).**
* **A reload loses the message you were writing (03).**
* **The search button uses up the message you were writing (04).**
* **The Preview button can open a preview but not close it (05).** This one
  is a design change.

## Testing

[`test/run-chat-test.sh`](test/run-chat-test.sh) takes a fossil binary and
the number of the last patch built into it, or 0 for none:

```sh
sh bulk-chat-fixes/test/run-chat-test.sh ./fossil 5
```

It creates a new repository in a temporary directory, serves it on the
loopback interface, and runs
[`test/chat-test.mjs`](test/chat-test.mjs), which drives `/chat` in a
headless Chromium through the DevTools protocol. It needs `chromium` and
`node` 22 or later. Each check prints `pass` or `fail`, and `expected` or
`UNEXPECTED` for a binary with that many patches, so the same script shows
the faults in trunk and the result of each patch.

The script was run against six builds: trunk, and trunk with patches 01 to
N for each N from 1 to 5. All 20 checks gave the expected result on every
build, and the page raised no uncaught JavaScript exceptions.

Not tested: any other browser, a touch device, and the single-line and
multi-line text input fields (the checks use the default `contenteditable`
field).

## The patches

### 01: focus doesn't return to the input field

**Location:** `src/fossil.page.chat.js:2600-2601,2651-2676`.

After "Close Preview", "Close Search", "Clear results" or the search button,
you have to click the input field before you can type a search term or go on
with a message. The handlers for those four switch views with
`setCurrentView()` and don't call `inputFocus()`. The patch adds the call to
each.

On a touch device, focusing the field probably opens the on-screen keyboard.

Checks, all `fail` on trunk and `pass` from patch 01 on:

* search button puts focus in the input field
* "Close Search" puts focus in the input field
* "Clear results" puts focus in the input field
* "Close Preview" puts focus in the input field

Suggested commit message: In /chat, return focus to the input field after
the search button, "Close Search", "Clear results" and "Close Preview".

### 02: Back leaves /chat when the search view is open

**Location:** `src/fossil.page.chat.js:632-647,1190-1202`.

With the search view open, the browser's Back button goes to the page you
were on before `/chat`.
The search view is a `div` that `setCurrentView()` shows and hides, with no
history entry of its own, and `window.onpopstate` handles only numtag jumps.

The patch makes `setCurrentView()` push a history entry when the search view
opens. Back from that entry closes the search view, and Forward to it opens
the search view again with its results. When the search view closes any other
way, `setCurrentView()` removes the entry with `history.back()` and
`onpopstate` ignores that one event, so you don't need an extra Back press to
leave `/chat`.

The numtag click handler pushes history entries too, but trunk doesn't emit
`data-numtag` markup (`MKDT_NUMTAG` in `src/markdown.c:48` is unused), so
that handler doesn't run and the patch leaves it alone. If numtags come back,
a click on one inside a search result has to replace the search view's
entry, not push a new one after it, because `history.back()` runs
asynchronously.

The entry's state object survives a reload. After a reload with the search
view open, the page shows the messages while the browser is still on the
search entry, and the next search reuses that entry.

Checks:

* Back closes the search view and stays on /chat: `fail` before, `pass`
  from patch 02 on
* Forward after that Back reopens the search view: `fail` before, `pass`
  from patch 02 on
* "Close Search" then Back leaves /chat: `pass` on every build
* "Clear results" then Back leaves /chat: `pass` on every build
* search opened and closed twice, then Back leaves /chat: `pass` on every
  build

Suggested commit message: In /chat, give the search view a history entry, so
that the browser's Back button closes it and Forward reopens it.

### 03: a reload loses the message you were writing

**Location:** `src/fossil.page.chat.js:311-324,2193-2195,2581-2589`.

If you reload `/chat`, the message you were writing is gone. The text exists
only in the input element, and the default `contenteditable` field comes back
empty after a reload.

The patch adds `saveDraft()`, which stores the input field's text in
`sessionStorage` on every `input` event and every time `inputValue()` writes
the field. At startup the stored text goes back into the field if the field
is empty. Sending the message removes it. `sessionStorage` is per tab, so two
`/chat` tabs have separate drafts, and the storage name starts with
`F.storage.storageKeyPrefix`, so two repositories on one host do too.

`saveDraft()` does nothing while the search view is open, because the field
contains search terms then. So when the search button uses your text as a
search term and clears the field (`submitSearch()`, line 2845), the stored
copy stays, and a reload brings the text back.

The other result of that rule: a search term you type in the message view is
stored like any other unsent text. It returns after a reload until you send a
message or type something else. A term you type while the search view is open
isn't stored. If `sessionStorage` is unavailable or full, nothing is
stored and nothing is reported.

Checks:

* unsent text is in the input field after a reload: `fail` before, `pass`
  from patch 03 on
* text used as a search term is in the input field after a reload: `fail`
  before, `pass` from patch 03 on
* a sent message is not in the input field after a reload: `pass` on every
  build
* a term typed in the search view is not there after a reload: `pass` on
  every build

Suggested commit message: In /chat, store the unsent text of the input field
in sessionStorage and put it back when the page loads.

### 04: the search button uses up the message you were writing

**Location:** `src/fossil.page.chat.js:2127,2649-2676`.

The message field is also the search field. If you click the search button
with a message in it, the message becomes the search term and the field is
cleared. The text is then only in the "Searching for ..." line, which the
results replace.

The patch adds a "Restore to input" button to the search view's button bar.
It appears when the search button was clicked with text in the field. It puts
that text back in the field and closes the search view. Sending a message or
"Clear results" discards the remembered text and hides the button. "Clear
results" also calls `saveDraft()`, so that the discarded text doesn't return
on the next reload.

This patch needs patch 03, for `_rawInputValue()` and `saveDraft()`. The
remembered text is a variable in the page, so the button doesn't survive a
reload. Patch 03's stored draft covers that case.

Checks:

* "Restore to input" returns the text and closes the search view: `fail`
  before, `pass` from patch 04 on
* the restored text is in the input field after a reload: `fail` before,
  `pass` from patch 04 on
* no restore button when search opens with an empty input field: `fail`
  before (there is no button to test), `pass` from patch 04 on
* after "Clear results" a reload leaves the input field empty: `pass` on
  trunk and with patches 01 and 02, `fail` with patch 03 as the last patch,
  `pass` from patch 04 on

Suggested commit message: In /chat, add a "Restore to input" button to the
search view, which puts back the text that the search button used as its
search term.

### 05: the Preview button toggles the preview

**Location:** `src/fossil.page.chat.js:2602-2646`.

This is a design change, and nothing is broken without it. On trunk, the
Preview button with unchanged text fetches and renders the same preview
again, and with an empty field it shows an empty preview. The preview closes
only with "Close Preview" or with Shift-Enter in an empty field.

With the patch, the Preview button closes the preview if the field's text is
the text on display, or if the field is empty. Changed text renders again.
Shift-Enter goes through the same button, so it toggles too. After a preview
request fails, the button sends the request again and doesn't close the
view.

Checks:

* the Preview button closes a preview of unchanged text: `fail` before,
  `pass` with patch 05
* the Preview button renders changed text again: `pass` on every build
* the Preview button retries after a failed request: `pass` on every build

Suggested commit message: In /chat, make the Preview button close the
preview when the input text hasn't changed since the preview was rendered.
