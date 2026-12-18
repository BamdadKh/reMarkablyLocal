# reMarkablyLocal

An open rebuild of the reMarkable desktop app, tools for modifying the software on a reMarkable
Paper Pro, and a server of your own. The long-term aim is to run both without reMarkable's cloud.

> Not affiliated with, endorsed by or supported by reMarkable AS. "reMarkable" is their trademark.
> **No reMarkable software is included in this repository.** The build extracts what it needs from the
> official app you installed yourself, and the tablet tools extract from your own tablet. Don't
> redistribute those extracted files or builds that contain them. Use at your own risk.

| Folder | What |
|---|---|
| [desktop-app/](desktop-app/) | A rebuild of the desktop app 3.29.0 (Qt/C++): its original interface on top of our own backend |
| [tablet/](tablet/) | Extract, modify, redeploy and flash the tablet software (OS 3.29.1) |
| [site/](site/) | The server's web site: your library in the browser, and pairing devices |
| [server/](server/) | Your own server (TypeScript): sync, sign-in, every earlier version, and some of reMarkable's online features. Works with the desktop app, and with a tablet through the proxy |
| `tools/watch-updates.js` | Reports new reMarkable releases and what changed in the official app |

## How the parts fit together

You can use each part on its own, or all of them together:

- **Desktop app only.** Build it, log in, and it syncs with reMarkable's cloud like the official app,
  with a few additions such as pen drawing.
- **Your own server.** Run the server on a computer you control and give it an HTTPS address (a Cloudflare
  tunnel is the easiest way). Then point the desktop app at it instead of reMarkable's cloud. You get every
  earlier version of your library back, and a web site to browse it.
- **Tablet on your server.** Install the proxy on a Paper Pro so it syncs with your server too. This is the
  most experimental part: read the warnings in [tablet/README.md](tablet/README.md) first.

The sections below go in that order of setting things up: server, tunnel, desktop app, tablet. If you only
want the desktop app on reMarkable's cloud, skip to [Desktop app](#desktop-app-windows).

## Server

The server replaces reMarkable's sync and sign-in, keeps every earlier version of every document, and serves
a web site for your library. It needs **Node.js 24 or newer** and installs no packages. Full details are in
[server/README.md](server/README.md).

### What it does for the tablet

| Feature | State |
|---|---|
| Sync, pairing, version history | used with a real tablet |
| Handwriting to text ([setup](server/README.md#handwriting-conversion)) | used with a real tablet; off until you turn it on |
| Send by email, share as a link ([setup](server/README.md#sharing-from-the-tablet)) | new, not yet tried from a tablet |
| Screen share to the desktop app ([details](server/README.md#screen-share)) | new, not yet tried; needs both on one network, or a relay of your own |
| Folder, calendar and email integrations ([setup](server/README.md#integrations)) | new, not yet tried from a tablet |
| Search by names, tags and typed text | new, not yet tried from a tablet; handwriting is [only planned](server/docs/handwriting-search.md) |
| Backups of the server's data ([setup](server/README.md#backups)) | new; off until you name a destination |

### Start it

Run these from the `server/` folder:

```powershell
cd server
```

```powershell
node src/main.ts serve
```

The first run creates a data folder, `~/reMarkablyLocal-server/` by default. Set the `RML_DATA` environment
variable before starting to keep it somewhere else. That folder holds `config.json`, the signing secret, the
database and all your files, so **back it up and never commit it**.

The server listens only on `127.0.0.1:8484`. Stop it, open `config.json` in the data folder and set
`publicHost` to the name your devices will reach it by (for example `sync.example.com`, see
[the tunnel](#reach-it-from-outside-cloudflare-tunnel) below), then start it again.

To start it (and the tunnel) with the computer on Windows, see
[server/README.md](server/README.md#keep-it-running-windows). `npm test` runs the tests.

### Administer it

Every other command is run on the server machine, from the `server/` folder:

| `node src/main.ts …` | What it does |
|---|---|
| `password` | Sets the password of the web site (and signs out every browser) |
| `code` | Makes a one-time pairing code for the desktop app, valid for 10 minutes |
| `approve <code>` | Lets in a tablet that shows that code |
| `devices` / `revoke <id>` | Lists paired devices / unpairs one |
| `import <folder>` | Fills an empty server from a library folder, such as a tablet backup |
| `mail` | Sets the mail account that "send by email" uses |
| `shares` / `unshare <link>` | Lists pages shared as links / removes one |
| `history`, `show`, `restore`, `export` | The time machine: see and bring back earlier versions |
| `pack` / `stats` | Stores older versions compactly now / shows the space used |

Run `node src/main.ts` with no command for the full usage. The time machine commands are explained in
[server/README.md](server/README.md#time-machine).

### The web site

The server also serves a web site, written from scratch in [site/](site/): your library (recent documents,
folders, favourites, trash, and every page with its template or PDF page, typed text, pictures and
handwriting) and a page for devices, where you can make pairing codes, approve a tablet and unpair devices. You can
also make folders, import PDF and EPUB files, move, rename, move to the trash and restore; your devices pick the
change up like one made on another device ([details](server/README.md#changing-files-on-the-web-site)).

1. Set its password: `node src/main.ts password`.
2. Open <http://localhost:8484/> on the server machine, or `https://<publicHost>/` from anywhere once the
   tunnel is running.

Optionally, to use reMarkable's own fonts and page templates, first build the desktop app's resources (step 1 of
[the desktop app](#desktop-app-windows)), then run from the repository root:

```powershell
node site/setup.js
```

It copies both from your installed app into `site/vendor/`, which is git-ignored. Without them the site uses
your system fonts and draws plain lines, grids, dots and checklists of its own; planners and other templates
stay blank. The PDF under your writing is drawn by the renderer built into Windows, so on a server running
anything else those pages show the writing only. Restart the server after changing anything in `site/`.

### Reach it from outside (Cloudflare Tunnel)

The desktop app needs HTTPS to pair, and the tablet needs to reach the server from wherever it is. A
Cloudflare tunnel gives the server a public HTTPS name without opening any port. You need a domain that is
already on Cloudflare; replace `sync.example.com` with a name on it.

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
cloudflared tunnel --protocol http2 run --url http://localhost:8484 remarkablylocal
```

`--protocol http2` makes the tunnel use TCP. Without it, cloudflared tries QUIC (over UDP) first, and on
networks that block UDP the tunnel never connects. You can leave it out where QUIC works.

The same [Windows setup](server/README.md#keep-it-running-windows) starts the tunnel at boot.

## Desktop app (Windows)

A rebuild of the official desktop app 3.29.0. Its interface comes from your own installed copy of the official
app; the code behind it is written here. Only a Windows build with MinGW is supported. What works and what
doesn't is listed in [desktop-app/README.md](desktop-app/README.md).

### What you need

- the official **reMarkable desktop app 3.29.0** installed (other versions will probably not work),
- **Qt 6.10.3** for MinGW 64-bit with the *Qt PDF* and *Qt WebSockets* modules, and its MinGW 13.1
  compiler (both from the Qt online installer),
- **CMake** 3.21 or newer, **Ninja**, and **Node.js**.

Put Qt's `bin` folder, MinGW, CMake and Ninja on your `PATH`.

### Build it

Run each step from the repository root.

1. Extract the interface files from your installed app into `desktop-app/resources/` and
   `desktop-app/reference/` (both git-ignored). It reads `C:\Program Files\reMarkable\reMarkable.exe`; pass
   another path as an argument if yours is elsewhere.

   ```powershell
   node desktop-app/tools/setup.js
   ```

2. Configure:

   ```powershell
   cmake -S desktop-app -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
   ```

3. Build:

   ```powershell
   cmake --build build
   ```

4. Copy the Qt libraries next to the program, so it runs outside the build environment:

   ```powershell
   windeployqt --release --qmldir desktop-app/resources --no-translations build/reMarkablyLocal.exe
   ```

5. Start it:

   ```powershell
   build\reMarkablyLocal.exe
   ```

The `build/` folder contains files extracted from reMarkable's app: keep it to yourself and don't share it.
After you pull new changes, steps 2 to 4 are usually enough; run step 1 again when the official app changes.

### Updates

With [your own server](server/README.md#updates-for-your-devices) the app updates itself: it checks every half
hour, downloads in the background and swaps the new files in when you close it. The Account menu has the
switch (on unless turned off).

### Log in

- **reMarkable's cloud** (the default): on first start, log in with a one-time code from
  <https://my.remarkable.com/device/browser/connect>. The app registers itself as a desktop client on your
  account.
- **Your own server:** start the app once with the server's name. It is remembered afterwards.

  ```powershell
  build\reMarkablyLocal.exe --server sync.example.com
  ```

  Then log in with a code from `node src/main.ts code` on the server, or from the devices page of the web
  site. `--server official` goes back to reMarkable's cloud. Each server keeps its own login, and switching
  merges the library with the server without deleting anything.

**This is unofficial software writing to your account: back up anything you care about first.**

### Use it

Your library syncs both ways. The local copy is in `%APPDATA%\reMarkablyLocal\reMarkablyLocal\library`.
You can browse, import PDF and EPUB files (drag and drop), organise, annotate, type text, insert images,
search inside documents and export, as in the official app. Additions of our own:

- **Pen drawing.** The pen button in an open document's top bar opens a panel with the tablet's pens, the
  highlighter and an eraser, in several colours and three sizes. Draw with a stylus or the left mouse button;
  fingers still scroll and zoom, a stylus's eraser end erases, and Ctrl+Z undoes. Strokes sync to the tablet
  like any other edit. The eraser removes whole strokes.
- **Version history** (with your own server): the clock button in an open document, or "Version history" in
  its menu, shows earlier versions of each page and restores them.
- **Copying PDF pages** between notebooks and PDFs from the page overview.

Environment variables for testing (another library folder, another server, screenshots, scripted steps) are
listed in [desktop-app/README.md](desktop-app/README.md#testing).

## Tablet

Tools for a reMarkable **Paper Pro on OS 3.29.1**: extract its software, change its interface, turn off
telemetry and updates, flash a modified OS with the original kept as fallback, and point it at your own
server. **Read [tablet/README.md](tablet/README.md) before running anything.** It needs developer mode,
which factory-resets the tablet, and careless use can leave the device unusable.

The scripts run in WSL on Windows. In short:

1. Turn on developer mode on the tablet, then set up SSH once with
   `wsl -- bash tablet/tools/wsl-ssh-setup.sh <tablet-ip>`.
2. Back up your notebooks: `wsl -- bash tablet/tools/backup-library.sh`.
3. Turn off automatic updates, which would undo any change:
   `wsl -- bash tablet/deploy/disable-telemetry-ota.sh`.
4. To sync with your server, build the proxy (`wsl -- bash tablet/proxy/build.sh`, needs Rust and zig) and
   install it with `wsl -- bash tablet/deploy/proxy.sh install --server https://sync.example.com`. Then pair
   the tablet and approve the code it shows, with `node src/main.ts approve <code>` or on the web site.

Without `--persist` a reboot removes the proxy, and the tablet then unpairs itself. Follow
[the checklist in the tablet README](tablet/README.md#moving-the-tablet-over-checklist) step by step and
only make it permanent once everything works.

Changing the tablet's interface (QML overrides loaded at start) and flashing a modified OS are described in
sections 3 and 5 of the [tablet README](tablet/README.md).

## Keeping up with reMarkable's updates

```powershell
node tools/watch-updates.js
```

reports a newer version in reMarkable's release notes, and, after you install a new official desktop app,
which of its hosts, API paths and interface files changed. The first run records a baseline outside the
repository; `--accept` takes the current state as the new baseline.

## License

[MIT](LICENSE) for the code and documentation in this repository. It grants no rights to reMarkable's
software, fonts, artwork or trademarks.
