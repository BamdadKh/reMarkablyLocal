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
signing secret, the database and every file. **[Back that folder up](#backups), and never commit it.**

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

- the library: recent documents, folders, favourites and trash, and every page as it looks on the tablet:
  template, PDF page, typed text, inserted pictures and handwriting. The PDF itself also opens in the browser,
- changing files: new folders, import, move, rename, trash and restore (below),
- devices and apps: a one-time code for a tablet or the desktop app, approving a tablet that shows a code
  (the link a tablet gives, `/pair?code=…`, opens this page), and unpairing.

The page is in [../site/](../site/). It is our own code, laid out like reMarkable's account pages and web app.
To use reMarkable's fonts and page templates, run `node site/setup.js` from the repository root after
`node desktop-app/tools/setup.js`: it copies them from your installed app into `site/vendor/` (git-ignored).
Run it on the server machine, or copy that folder there. Without them the site uses your system fonts and draws
plain versions of the common templates.

How pages are drawn:

- Each page is one SVG picture, so the page's strict content policy stays as it is. Pictures, and the fonts
  for any text, are inside it.
- A PDF page is rasterized by the renderer built into Windows (`Windows.Data.Pdf`, called from
  [src/pdfpage.ps1](src/pdfpage.ps1)); there is no PDF library to install or ship to the browser. Each page takes
  about a second the first time and is then kept in `page-cache/` in the data folder, which is safe to delete.
  On Linux or macOS these pages show the writing only.
- An EPUB is shown from the PDF the tablet makes of it; one that has not been opened on a tablet has none.

Sign-ins are limited to 5 failures per address in ten minutes, the session cookie lasts 7 days, and a new
password signs out every browser.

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

## Integrations

The tablet can browse a folder on the server machine, import from it and export to it, show your meetings, and
send a page as a message. Name each in `config.json` and restart the server:

```json
"integrations": [
  { "name": "Shelf", "provider": "folder", "path": "C:/Users/you/Documents/Shelf" },
  { "name": "Work", "provider": "ics", "url": "https://calendar.example.com/private-abc/basic.ics" },
  { "name": "Home", "provider": "caldav", "url": "https://dav.example.com/calendars/you/home/",
    "user": "you@example.com", "password": "an-app-password" },
  { "name": "To myself", "provider": "email" }
]
```

An entry that is incomplete is left out, and the server's log says why. None of these needs an app
registration.

**Folder** (`path`, absolute). PDF, EPUB and `.rmdoc` files are listed. Exports arrive as new files and never
replace one. Nothing outside the folder can be reached, and links inside it are not followed. Do not name a
folder that holds anything you would not hand to a paired device.

**Calendar.** `ics` is the address of a calendar file, such as Google Calendar's "secret address in iCal format"
or an Outlook published calendar. `caldav` is the address of one calendar, not of the account (there is no
discovery), with a user name and an app password. The address and password are secrets and stay in
`config.json`; they are not logged. The tablet gets the events from yesterday to 30 days ahead, with repeating
meetings written out, and each meeting's title, description, place, times and the addresses invited. It shows
your own answer to an invitation if your address is the account's, the mail account's or the entry's
`"email"`. The calendar is read each time the tablet asks, and never written to.

**Email** (messaging). A page sent from the tablet arrives as a PNG attached to a mail with the notebook's name
as subject. It needs the mail account ([Share by email](#share-by-email)), and goes to `"to"` (an address or a
list of them), or to yourself without it. The tablet offers no choice of recipient, so make one entry per
destination.

Google Drive, Dropbox, OneDrive, Slack and Teams are not built: each first needs an app that you register
yourself. Storage would be one more `StorageProvider` in [src/integrations.ts](src/integrations.ts).

The requests were read from the tablet's programs and **have not yet been tried with a tablet**. To check:

- Folder: that it appears in the sidebar; browsing into subfolders; importing each file type; exporting (the
  program appears to send `POST …/files/<folder>?name=…&fileType=pdf` with the file as the body); and what the
  tablet shows for thumbnails, which are sent empty.
- Calendar: that the calendar icon appears and lists the meetings; all-day events; times after a clock change.
- Email: that the entry appears in the Share menu, sends one page, and reports success. The tablet appears to
  send only one page at a time, and what it expects back could not be told (the server answers `{}`).

## Backups

The server can copy its data folder somewhere else while it runs. There is no destination until you choose
one in `config.json`, so **nothing is backed up until you do**:

```json
"backup": { "to": "E:/reMarkablyLocal-backups", "keep": 7 }
```

Choose another disk or another machine. **A backup holds every secret the server has** (the signing secret,
update keys, mail password) and all your notes, unencrypted, so only you should be able to read the folder.
On Windows, a new folder on a second drive can usually be read by every account on the computer. A folder
that looks public or synced (OneDrive, Dropbox, …) is refused unless you add `"allowSynced": true`.

| `node src/main.ts …` | What |
|---|---|
| `backup` | make one now |
| `backups` | list them |
| `recover <backup> [folder]` | copy one into an empty data folder, and check all of it |

Each backup is a `backup-<time>` folder that is a whole data folder. A file unchanged since the one before is
a hard link to it (where the disk allows: NTFS does, FAT does not), so keeping several costs little. It also
means they share that file: damage to it on the backup disk is in all of them. The newest state is read back
before a backup counts, and only then are the oldest removed.

On Windows, `windows-service.ps1` adds the task `reMarkablyLocal backup`, daily at 03:30 (`-BackupAt`),
logging to `logs/backup.log`. Look there now and then: a failed backup only shows there and as the task's
last result. For a destination on another machine (`//nas/backups/remarkably`) run the script with
`-BackupToShare`, each time you run it.

### Getting the library back

Stop the server (on Windows, run the script with `-Uninstall`), move the damaged data folder aside, and run:

```powershell
node src/main.ts recover E:/reMarkablyLocal-backups/backup-<time>
```

Then start the server again (run the script again). Anything synced after that backup is not in it.

## Search

The tablet keeps its own search index and searches it offline; the server tells it what to put in: the
names and tags of documents and folders, and the text typed on their pages, with only what changed since
the last time. It works with no setting. **Handwriting is not indexed**, so searching does not find
handwritten words, and nothing is sent anywhere for it.

A user token carries the `hws` scope, without which the tablet does not ask; one issued before this change
lasts up to 3 hours. The exchange was worked out from the tablet's programs
([cloud-endpoints](../tablet/docs/cloud-endpoints.md#search)) and has not been tried on a tablet. If
nothing turns up, look in the log for `search delta` and `the tablet reports`.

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

## Gentree (off)

reMarkable's programs also hold a second, newer sync protocol, `/gentree/v1`. The server can answer it over the
same library if `config.json` says `"gentree": true` (then restart). **Leave it off.** No tablet or app is known
to use it, nothing the server sends switches one to it, and it has never met a real client:
[what is known and guessed](../tablet/docs/gentree.md).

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

- On the web site: deleting for good; PDF pages under the writing on a server that does not run Windows.
- Types are not checked: Node strips them without checking.
- Starting the server and tunnel at boot on Linux or macOS.
- The replies to `check-files` and `missing` are inferred from the tablet's programs.
- `/gentree/v1` is untested against a real client (see above).
- Sharing, screen share, integrations and search are tested against made-up requests, not yet from a tablet.
- Search in handwriting ([plan](docs/handwriting-search.md)). Requests for anything not built are logged as
  `not implemented`.
