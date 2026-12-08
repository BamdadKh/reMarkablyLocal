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
| [server/](server/) | Self-hosted sync and sign-in (TypeScript). Works with the desktop app; keeps every earlier version. A tablet has synced with it through the proxy, so far only until its next reboot |
| `tools/watch-updates.js` | Reports new reMarkable releases and what changed in the official app |

## Quick start: desktop app (Windows)

You need:
- the official **reMarkable desktop app 3.29.0** installed (other versions will probably not work),
- **Qt 6.10.3** for MinGW 64-bit with the *Qt PDF* and *Qt WebSockets* modules, and its MinGW 13.1 compiler,
- **CMake** 3.21+, **Ninja** and **Node.js**.

Put Qt, MinGW, CMake and Ninja on your `PATH`, then run from the repository root:

```powershell
node desktop-app/tools/setup.js
```

```powershell
cmake -S desktop-app -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
```

```powershell
cmake --build build
```

```powershell
windeployqt --release --qmldir desktop-app/resources --no-translations build/reMarkablyLocal.exe
```

```powershell
build\reMarkablyLocal.exe
```

`setup.js` reads `C:\Program Files\reMarkable\reMarkable.exe`; pass another path as an argument if yours
is elsewhere.

## Using it

1. On first start, log in with a one-time code from <https://my.remarkable.com/device/browser/connect>.
   The app registers itself as a desktop client on your account.
2. Your library syncs both ways. The local copy is in `%APPDATA%\reMarkablyLocal\reMarkablyLocal\library`.
   **This is unofficial software writing to your account: back up anything you care about first.**
3. Browse, import PDF/EPUB (drag and drop), organise, annotate, draw with a pen or the mouse, type text, insert images, search inside
   documents and export, as in the official app.

See [desktop-app/README.md](desktop-app/README.md) for what works, what doesn't, and the test hooks.

## Quick start: tablet

Read [tablet/README.md](tablet/README.md) first. It needs developer mode (which factory-resets the
tablet) and can leave the device unusable if you are careless.

## Quick start: server

See [server/README.md](server/README.md). Until you point the app at it, the app uses reMarkable's cloud.

## License

[MIT](LICENSE) for the code and documentation in this repository. It grants no rights to reMarkable's
software, fonts, artwork or trademarks.
