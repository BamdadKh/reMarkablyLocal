# Server

Replaces reMarkable's sync and sign-in with your own machine, and keeps every earlier version of your
library. Needs Node 24 or newer; no packages.

Status: the desktop app and a tablet (OS 3.29.1) have paired, synced and seen each other's changes through a
Cloudflare tunnel (2026-12-07); large files are slow when the server's own upload is slow. On networks that block UDP, add `--protocol http2`
to the `cloudflared tunnel run` command.

## Run

All commands are run in this folder.

```powershell
node src/main.ts serve
```

Run like this, the server and the tunnel stop with the terminal. To have them start with the computer, see
[Keep it running](#keep-it-running-windows).

The first run creates `~/reMarkablyLocal-server/` (change with `RML_DATA`) holding `config.json`, the
signing secret, the database and every file. **Back that folder up, and never commit it.**

In `config.json` set `publicHost` to the name your devices will use.

Run the tests with `npm test`.

## Administer (on the server machine only)

| `node src/main.ts …` | What |
|---|---|
| `password` | set the password of the web site (signs out every browser) |
| `import <folder>` | fill an empty server from a library folder |
| `code` | one-time pairing code for the desktop app |
| `approve <code>` | let in a tablet that shows a code |
| `devices` / `revoke <id>` | list or unpair devices |

## Web site

The server also serves a web site of its own, at `https://<publicHost>/` (or <http://localhost:8484/> on the
server machine). Set its password first with `node src/main.ts password`. The site has:

- the library: recent documents, folders, favourites and trash, and every page of a notebook drawn from its
  handwriting. A PDF or EPUB opens in the browser, and its pages show only what was written on them,
- changing files: new folders, import, move, rename, trash and restore (below),
- devices and apps: a one-time code for a tablet or the desktop app, approving a tablet that shows a code
  (the link a tablet gives, `/pair?code=…`, opens this page), and unpairing.

The page is in [../site/](../site/). It is our own code, laid out like reMarkable's account pages and web app.
To use reMarkable's fonts, run `node site/setup.js` from the repository root after `node desktop-app/tools/setup.js`: it copies them from your installed app into
`site/vendor/` (git-ignored). Without them it uses your system fonts.

Sign-ins are limited to 5 failures per address in ten minutes, the session cookie lasts 7 days, and a new
password signs out every browser. Typed text and pictures in notes are not drawn yet.

### Changing files on the web site

In My files or a folder, **New folder** makes one there and **Import** takes PDF and EPUB files (narrow screens
show just their icons). Each folder and document has a **⋯** menu to
rename it, move it, or move it to the trash; in the trash, **Restore** puts it back in the folder it came from,
or in My files if that folder is gone. Nothing can be deleted for good from the web site.

Each change is a new state, written like a device writes one and announced to your devices. It is in the
[time machine](#time-machine) under the device `web`, so it can be undone. Only the files that must change are
written: renaming or moving rewrites that one item's `.metadata`. If a device syncs at the very same moment, the
change is refused and you are asked to try again.

- A PDF gets a page list made from its page count. An encrypted one, or one whose pages cannot be counted, is
  imported without it.
- An EPUB is imported without pages, because they depend on how it is laid out. The tablet should make them when
  it opens the book; until then the desktop app and the web site show none.
- Imports from the web site have not been tried on a real tablet yet.
- A file can be up to `maxBodyBytes` (200 MB). A Cloudflare tunnel on the free plan stops requests over 100 MB.

## Time machine

Every sync that changes something is recorded, and nothing is thrown away. `<when>` is a generation number
from `history`, a date, or `"2026-12-07 14:30"`. A `<document>` is a name, `folder/name` or the start of an id.

| `node src/main.ts …` | What |
|---|---|
| `history [document] [--all]` | what changed, and from which device |
| `show <when>` | the documents as they were then |
| `restore <when>` | bring back the whole library |
| `restore <when> <document>` | bring back one document or folder; `--copy` puts it beside the current one, `--page <n>` brings back only the writing on that page |
| `export <when> <folder> [document]` | write it to a folder, leaving the server as it is |
| `pack` / `stats` | store older versions compactly now / space used |

A restore is itself a new state, so it can be undone, and paired devices pick it up like any other change.

The desktop app shows the same history inside an open document (the clock button, or "Version history" in a
document's menu). It lists one version for each sitting: syncs from one device less than 5 minutes apart
count as one.

How often a state is made is up to the devices. The desktop app saves a fraction of a second after an edit
and syncs right after. When the tablet syncs is decided by the tablet.

### Space

The current state is stored as received. A little after a change, the version it replaced is rewritten as the
difference to the newer one (zstd), and read back to check it before the full copy is removed. In the tests,
61 versions of a 200 KB page next to a 500 KB PDF take under 1.4 MB instead of over 12 MB. The data folder
still only grows.

## Handwriting conversion

"Convert to text" on the tablet can be answered by the server, using
[Claude Code](https://claude.com/claude-code) installed and signed in on the server machine. It is off unless
`config.json` says:

```json
"handwriting": "claude",
"claudePath": "claude",
"handwritingModel": "sonnet"
```

The server draws the strokes into a picture and has Claude read it, with no tools and nothing saved. **The
writing you convert is sent to Anthropic**, and counts against your Claude plan. Restart the server after
changing the setting. If conversion stops working, look for `handwriting conversion failed` in the log: an
expired sign-in is renewed with `claude auth login`, and `claude setup-token` gives a longer-lasting one.

## Sharing from the tablet

**Send by email** uses your own mail account. On the server machine, run this and answer the questions; it
sends you a test message and saves the settings only if that works. Restart the server afterwards.

```powershell
node src/main.ts mail
```

With Gmail the server is `smtp.gmail.com`, port 465, and the password is an
[app password](https://myaccount.google.com/apppasswords). It is stored as typed in `config.json` in the data
folder. Your provider limits how large an attachment can be (often about 25 MB).

**Share as a link** puts a picture of the page at `https://<publicHost>/s/…` for 30 days. **Anyone who has the
link can see the page.** `node src/main.ts shares` lists them and `unshare <link>` removes one. It needs no
mail account.

## Screen share

The server only introduces the two sides (`/screenshare/v1`, answered on the notification socket): the tablet opens a
room, the app joins it, and they swap WebRTC offers. The picture and the pen go straight from the tablet to the app,
encrypted, and never pass the server or the tunnel.

So it works when the two can reach each other, which in practice means the same Wi-Fi (without "client isolation",
common on guest and school networks). Away from home a STUN server may be enough for some pairs of networks; the rest
need a TURN relay. A Cloudflare Tunnel cannot be that relay, since it does not carry this traffic. None is set up; to
use one you have, list it in `config.json` and restart:

```json
"iceServers": [
  { "url": "stun:stun.example.com:3478" },
  { "url": "turn:turn.example.com:3478?transport=udp", "username": "me", "credential": "secret" }
]
```

Every paired device is given this list. The entry names are the ones the desktop app reads; that the tablet reads the
same has not been checked.

## Reach it from outside (Cloudflare Tunnel)

Replace the name with your own. The domain must already be on Cloudflare.

```powershell
winget install --id Cloudflare.cloudflared
```

```powershell
cloudflared tunnel login
```

```powershell
cloudflared tunnel create remarkablylocal
```

```powershell
cloudflared tunnel route dns remarkablylocal sync.example.com
```

```powershell
cloudflared tunnel run --url http://localhost:8484 remarkablylocal
```

The server listens only on this machine; the tunnel is the only way in.

## Keep it running (Windows)

On the server machine, as an administrator, with Node and cloudflared installed and the tunnel created:

```powershell
powershell -ExecutionPolicy Bypass -File server\deploy\windows-service.ps1 -Credentials $env:USERPROFILE\.cloudflared\<tunnel id>.json
```

This adds two scheduled tasks, `reMarkablyLocal server` and `reMarkablyLocal tunnel`, that start at boot
without anyone signing in and restart their program if it exits. Logs are in `logs/` beside `server/`. The
tunnel gets its own `~/.cloudflared/remarkablylocal.yml`, so other tunnels on the machine are untouched.
`-Uninstall` removes the tasks.

Run it from a `git clone` of the repository and it also adds `reMarkablyLocal update`: every five minutes
it fetches `main`, runs the new version's tests, and only if they pass moves the checkout to it and restarts
the server (`logs/update.log`). Anyone who can push to the repository you cloned can therefore run code on
this machine. If `windows-service.ps1` itself changes, run it again.

To move the server to another computer, copy the data folder and the tunnel's credentials file there with
the old server stopped, clone the repository and run the command above. Never run a second server on the
same tunnel: requests would be split between two different libraries.

## Updates for your devices

The server machine can build the desktop app and the tablet program itself and offer them to your devices, so a
change pushed to `main` reaches them with nothing to do. Once, on the server machine (Windows, with reMarkable's
own app installed; a few GB from Python, Qt, Rust and Zig):

```powershell
powershell -ExecutionPolicy Bypass -File server\deploy\build-tools.ps1
```

From then on the update task builds whatever changed and publishes it (`logs/build.log`). The builds contain
reMarkable's files: the server only gives them to your paired app and to a tablet holding your key.

- **App.** Nothing else to do: it has to be paired with this server and started once from a normal build.
- **Tablet.** Save the output of `node src/main.ts update-keys` to a file and install the proxy with
  `RML_UPDATE_CONF=<that file>` ([tablet](../tablet/README.md#6-replacing-the-cloud)). It checks every ten
  minutes, checks the signature, and keeps the previous program: a new one that does not reach the server is
  put back. For the interface files to be built too, copy your tablet's original QML files that
  `tablet/reconstructed/patches` change into `%USERPROFILE%\reMarkablyLocal-tools\tablet-originals`, keeping
  their paths. They are only swapped after ten minutes without the pen or a finger, which restarts the
  tablet's interface, and are put back if it does not stay up.

Anyone who can push to the repository can therefore run code on the server machine, your computers and, as
root, your tablet.

## Desktop app

Until you do this the app stays on reMarkable's cloud, and shows no version history. Start it once with your
host name, then pair with a code from `code`:

```powershell
.\dist\reMarkablyLocal.exe --server sync.example.com
```

The address is remembered; `--server official` goes back to reMarkable. Each server keeps its own login.
After a change of server the library and the server are merged: nothing is removed, and documents that
differ get a "(conflict)" copy.

## Tablet

[The proxy](../tablet/README.md#6-replacing-the-cloud) points a tablet at this server. Read the warning there about
the tablet unpairing itself.

## Not done yet

- On the web site: typed text, pictures and templates on pages; PDF pages under the writing; deleting for good.
- Types are not checked: Node strips them without checking.
- Starting the server and tunnel at boot on Linux or macOS.
- The replies to `check-files` and `missing` are inferred from the tablet's programs, and `/gentree/v1` is
  missing (the tablet did not need it).
- Sharing is tested against made-up requests, not yet from a tablet.
- Integrations, search. Requests for them are logged
  as `not implemented`.
