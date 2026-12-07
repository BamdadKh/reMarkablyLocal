# Server

Replaces reMarkable's sync and sign-in with your own machine. Needs Node 24 or newer; no packages.

Status: the desktop app pairs, syncs and receives pushed changes, locally and through a Cloudflare
tunnel (tried with made-up notes; large files are slow when the server's own upload is slow). **Nothing
has been tried with a tablet.** On networks that block UDP, add `--protocol http2`
to the `cloudflared tunnel run` command.

## Run

```powershell
npm start
```

The first run creates `~/reMarkablyLocal-server/` (change with `RML_DATA`) holding `config.json`, the
signing secret, the database and every file. **Back that folder up, and never commit it.**

In `config.json` set `publicHost` to the name your devices will use.

Run the tests with `npm test`.

## Administer (on the server machine only)

| Command | What |
|---|---|
| `npm start -- import <folder>` | fill an empty server from a library folder |
| `npm start -- code` | one-time pairing code for the desktop app |
| `npm start -- approve <code>` | let in a tablet that shows a code |
| `npm start -- devices` / `revoke <id>` | list or unpair devices |
| `npm start -- history` / `restore <generation>` | go back to an earlier state |

Nothing is ever deleted from the data folder, so it only grows.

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

## Desktop app

Start it once with your host name, then pair with a code from `code`:

```powershell
.disteMarkablyLocal.exe --server sync.example.com
```

The address is remembered; `--server official` goes back to reMarkable. Each server keeps its own login.
After a change of server the library and the server are merged: nothing is removed, and documents that
differ get a "(conflict)" copy.

## Not done yet

- reMarkable's hosts are not blocked: that happens when the tablet moves over.
- Types are not checked: Node strips them without checking.
- The tablet: a Rust proxy on the device, then checking sign-in and sync against the real thing. The
  replies to `check-files` and `missing` are inferred from its programs, and `/gentree/v1` is missing.
- Screen share, handwriting conversion, email, integrations, search. Requests for them are logged
  as `not implemented`.
