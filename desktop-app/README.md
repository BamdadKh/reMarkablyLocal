# Desktop app

A rebuild of the reMarkable desktop app 3.29.0. The interface (QML, icons, fonts, templates) comes from
your installed copy of the official app; the C++ behind it is written here. Setup and build instructions
are in the [top-level README](../README.md).

## Layout

| Path | What |
|---|---|
| `src/backend/` | Our implementations: login, cloud sync, library, rendering, editing, search, export |
| `src/qml/` | Interface parts of our own (changes to the original QML are patches in `CMakeLists.txt`) |
| `src/stubs/`, `tools/gen_stubs.js` | Placeholders generated for every class that has no implementation yet |
| `tools/setup.js` | Extracts `resources/` and `reference/` from your installed app (both git-ignored) |
| `tools/rcc_extract.js`, `tools/moc_extract.js` | Extract embedded Qt resources and class metadata from a Windows binary |
| `tools/mock_sync_server.js` | Local stand-in for the sync service, for testing |
| `tools/ghidra/`, `tools/group_by_source.js` | Optional: decompile and group the result by original source file |
| `docs/cloud-endpoints.md` | Hosts, API paths and sync design of the official app |

To replace a placeholder with a real class, add its name to `RM_STUB_EXCLUDE` in `CMakeLists.txt`, put the
code in `src/backend/` and register it in `src/main.cpp`.

## New interface elements

**Anything we add must match the existing theme as closely as possible.** Use the app's own controls, colours,
fonts and icons (`ark.controls`, `Colors`, `Values`, `StyledText`), put it where the original would put it,
and compare a screenshot with the screen around it. Prefer working inside the current page over opening a new
screen.

## Status

Works:
- login and two-way sync with the reMarkable cloud (or a server you point it at). Changes go both ways at
  once, also into a page that is open. Edits made on both sides are merged (see below),
- calls itself reMarkablyLocal where it names the app, so you can tell it from the official one,
- library: folders, favourites, tags, trash, PDF/EPUB import, password-protected PDFs,
- notebooks, PDFs and EPUBs: viewing, selection editing, typed text (input methods included), layers, links,
- pen drawing (our own addition, the official app has none): the pen button in an open document's top bar
  brings out a panel with ballpoint, fineliner, pencil, mechanical pencil, marker, calligraphy pen, highlighter
  and eraser, colours and three sizes. A stylus or the left mouse button draws on the page, fingers still scroll
  and zoom, and a stylus's eraser end erases. Strokes are written into the page as the tablet writes them and
  sync like any other edit; Ctrl+Z undoes them. The eraser removes whole strokes,
- images in notes: paste one from the clipboard, click it to select, move, resize, copy or delete it,
- page overview: select, add, duplicate, cut, copy, paste, delete and tag pages. PDF pages can be pasted into
  another notebook or PDF, which the original does not allow (not into an EPUB),
- interface language: English, German, Spanish or French,
- search inside a document (typed, PDF and EPUB text, not handwriting),
- export to PDF, PNG, SVG and bundle,
- version history, with your own server only: the clock button in an open document, or "Version history" in its
  menu. Earlier versions of each page are shown in place; restore one over the current document or as a copy,
- screen share: watch the tablet's screen live (uses the WebRTC library, `datachannel.dll`, from your installed
  official app; set `RM_DATACHANNEL_DLL` if it is elsewhere),
- device recovery: runs the official app's `rm_recover.exe`, which re-flashes the tablet. **Never tried on a
  tablet.** "Factory reset" erases what is on the device.

Copying PDF pages between documents uses `pdfium.dll` from the official app (`RM_PDFIUM_DLL` overrides).

Not there yet:
- handwriting conversion: reMarkable's service rejects our requests. We will not pursue that; our own server
  will do the conversion,
- erasing part of a stroke (the eraser removes whole strokes), and drawing on pages of the old v3/v5 format.

## When both sides change the same thing

The app merges notebook pages item by item and typed text character by character, so both sides' additions
stay. If both changed the very same item, the server's version wins; a deletion beats a change. Undo history
of an open page is cleared when the other side's edits arrive. Only a PDF or EPUB file that differs on both
sides still makes a "(conflict)" copy. This covers what this app does: when the tablet sends its changes, and
how it merges them, is up to the tablet.

Live changes were checked with a program standing in for the tablet and your own server on one computer: its
changes reached the open notebook in about 0.1 s, and typing in the app was announced to it within 0.5 s.

With a real tablet and reMarkable's cloud (OS 3.29.1, 2026-12-07), both with the same notebook open:
- app to tablet: shows on the tablet after a few seconds,
- tablet to app: **only after the notebook is closed on the tablet.** The app takes it in once the tablet has
  sent it; making the tablet send sooner is open (see [../tablet/](../tablet/README.md#6-replacing-the-cloud)).

With your own server (same day): app and tablet edits reach each other; tablet to app took about 18 seconds with
the notebook open and a helper asking it to sync. Edits arriving in the app leave the view where it is, and
version history shows the open page at once while older versions load.

## Your own server

`reMarkablyLocal.exe --server <host>` saves the address of a [server](../server/README.md) and
`--server official` goes back to reMarkable's cloud. Logins and sync state are kept apart per server, so
switching never signs you out of the other one or deletes documents.

## Testing

| Environment variable | Effect |
|---|---|
| `QT_QPA_PLATFORM=offscreen` | Run without a window (copy `qoffscreen.dll` into `platforms/`) |
| `RM_LIBRARY_DIR=<dir>` | Use another library folder; sync is off unless `RM_CLOUD_HOST` is also set |
| `RM_CLOUD_HOST=<host>` | Use another server for this run (overrides `--server`), e.g. `http://127.0.0.1:8099`, or a host name for HTTPS (see [../server/](../server/README.md)). Pairing needs HTTPS |
| `RM_SETTINGS_DIR=<dir>` | Keep settings and the saved login in another folder |
| `RM_SCREENSHOT=<file.png>`, `RM_SCREENSHOT_MS` | Save the window and quit |
| `RM_RENDER_PAGES="<docId>:<page>:<out.png>:<width>"` | Render pages to images |
| `RM_TEST_JS="<js>;;<js>"` | Run steps inside the interface |
| `RM_RECOVER_EXE=<file>` | Stand-in for the recovery tool; use it for any test of that screen |
| `QT_LOGGING_RULES=rm.pen.debug=true` | Log where the pen draws, and which part of the interface stopped it |

`RM_TEST_JS="PenTool.active = true;;PenTool.testStroke(null, [Qt.point(-300, 300), Qt.point(0, 400)])"` draws a
stroke on the page on screen, as a press, moves and a release would.

Test against a **copy** of a library, never the original. Set `RM_SETTINGS_DIR` whenever you test against
another server: a server that rejects your saved login makes the app delete it.
