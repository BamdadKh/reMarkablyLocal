# Cloud surface of the tablet (reMarkable "Tatsu", OS 3.29.1.0)

Everything on the tablet that talks to reMarkable's servers, and what a self-hosted
replacement has to cover. Desktop-app findings: [../../desktop-app/docs/cloud-endpoints.md](../../desktop-app/docs/cloud-endpoints.md).

Raw data: `tablet/analysis/cloud-hosts-by-file.txt` (hosts per binary/file),
`tablet/analysis/api-paths.txt` (API paths per binary). Regenerate with
`tablet/tools/survey.sh` and `tablet/tools/endpoints.sh`.

## Components

| Component | Kind | Talks to | Role | Self-hosting action |
|---|---|---|---|---|
| `xochitl` | Qt6 C++ UI | `internal.cloud`, `<region>.tectonic`, `my.`, `retail.cloud`, `ping.`, `errors.cloud` | UI; integrations, search, share, screenshare, handwriting conversion, analytics, retail | Discovery + host redirect; disable analytics/retail in QML |
| `rm-sync` | Qt6 C++ daemon, D-Bus `no.remarkable.sync` | `/sync/v3`, `/sync/v4/root`, `/gentree/v1`, `/sync/reports/v1`, `/discovery/v1/endpoints` | Document sync engine | **Replace** (see below) or point at a server that speaks `/sync/v3` + `/gentree/v1` |
| `user-authenticator-cli` | Rust | `auth.remarkable.com` (`/token/oauth/device/code`, `/tectonic`, `/subscription`, `/mdm`) | Pairing (OAuth device-code flow) and token refresh; stores `~/.local/share/remarkable/user-auth/<uuid>/credentials.json` | Point at self-hosted auth, or have the replacement sync bypass it |
| `mdm-agent` | Rust | `enterprise.cloud`, `/mdm/v1/instruction` | Enterprise device management | Disable (`systemctl mask mdm-agent`) |
| `crashuploader` | C++ | `backtrace-proxy.cloud.remarkable.engineering` | Crash dumps | Disable |
| `memfaultd` (+ `memfault-*`, `*-metrics` units) | Rust/shell | `device.cloud.remarkable.com` (Memfault) | Telemetry, logs, coredumps; **also feeds OTA config to swupdate** | Disable |
| `swupdate` (suricatta) + `fakeupdateengine_service` | C | via memfaultd config | Over-the-air updates. An OTA replaces the rootfs slot and wipes our changes | Disable to pin the version (`systemctl mask swupdate swupdate.socket`) |
| `remarkable-counter-metrics`, `slumber-metrics`, `nm-metrics`, `battery-status-metrics` | C++/shell | memfault | Metrics | Disable |
| `/usr/share/remarkable/webui` | JS | none (local USB web UI at 10.11.99.1) | USB file transfer | Keep |

## Hosts

| Host | Used by | Purpose |
|---|---|---|
| `internal.cloud.remarkable.com` (also `dev.`, `qa.`, `stage.`) | xochitl, rm-sync | Main API: sync, discovery, tokens |
| `<region>.tectonic.remarkable.com` (`eu.`, …) | xochitl, rm-sync, mdm-agent | Regional storage cluster ("tectonic"); the region comes from the user token |
| `auth.remarkable.com` (+ `auth-dev`, `auth-stage`) | user-authenticator-cli, rm-sync, xochitl | OAuth device code, token claims (`/tectonic`, `/subscription`, `/mdm`) |
| `my.remarkable.com` (`development.`, `qa.`, `staging.`) | xochitl, rm-sync | Pairing page, account links |
| `ping.remarkable.com` | xochitl | Connectivity check |
| `retail.cloud.remarkable.com` | xochitl | Store/demo-mode content |
| `errors.cloud.remarkable.com` | all | Error-type URIs in responses (identifiers, not called) |
| `enterprise.cloud.remarkable.com` | mdm-agent | MDM |
| `backtrace-proxy.cloud.remarkable.engineering` | crashuploader | Crashes |
| `device.cloud.remarkable.com`, `device.memfault.com` | memfaultd | Telemetry + OTA |

## API paths (tablet)

**rm-sync** (the core of "cloud storage"):
- `GET /discovery/v1/endpoints`: service discovery (returns hosts for the other services)
- `POST /token/json/2/device/new`, `POST /token/json/2/user/new`, `POST /token/json/3/device/delete`
- `GET /sync/v4/root`, `GET/PUT /sync/v3/root`: root hash + generation (optimistic concurrency)
- `GET/PUT /sync/v3/files/<sha256>`: content-addressed blobs (`.docSchema` index files and document files)
- `POST /sync/v3/check-files` (CheckMissingFilesJob), `GET /sync/v3/missing` (DownloadMissingHashesJob)
- `/gentree/v1/…`: newer "generation tree" protocol: GetEntries, GetFiles, GetFile, PutFile, DeleteEntry, EntrySession
- `POST /sync/reports/v1`: sync telemetry

**xochitl** (beyond sync): `/notifications/ws/json/1` (websocket push of "sync complete"),
`/screenshare/v1`, `/convert/v1/handwriting` (MyScript HWR), `/search/v1`, `/share/v1/email`, `/share/v1/link`,
`/integrations/v2/{instances,storage,messaging}`, `/v2/calendars/{id}/events`, `/analytics/v2/events`, `/analytics/session`.

**user-authenticator-cli**: `/token/oauth/device/code` (RFC 8628 device-code grant), JWT claims under `https://auth.remarkable.com/{tectonic,subscription,mdm,created_at}`.
Environment override: `RM_USER_AUTH_BASEPATH`.

**mdm-agent**: `/mdm/v1/instruction`, `/mdm/v1/instruction/status`, `/mdm/devices/v0/instruction`.

## What the binaries show about redirecting (not tried on the tablet)

- rm-sync has its hosts built in: `<tectonic claim>.tectonic.remarkable.com`, else
  `internal.cloud.remarkable.com`. A hosts-file entry alone cannot reach a server under another name,
  so something on the tablet has to accept TLS for these names and forward.
- `user-authenticator-cli` uses OpenSSL (native-tls), so it should trust a certificate authority added
  to the system store. It requests `/oauth/device/code`, `/oauth/token` and `/oauth/revoke` with
  form-encoded bodies. The userauth module in rm-sync reads `XOFM_USERAUTH_BASE_PATH`.
- `POST /sync/v3/check-files` sends `{"files": [hashes], "filename", "reason"}`. The reply field is
  probably `missingFiles`; `/sync/v3/missing` probably answers `{"hashes": [...]}`.
- The change notification event is `SyncComplete`.
- Still unknown: whether this tablet uses `/sync/v3` or `/gentree/v1`, and what it does with local
  files when a new server's tree differs.
- What the programs show about `/gentree/v1`, and what our server does with it (off by default), is in
  [gentree.md](gentree.md). The message "Gentree is not in production" in rm-sync is not itself a switch.

## Seen on the tablet against our server (OS 3.29.1, 2026-12-07)

- It uses `/sync/v3` and `/sync/v4/root` (schema `hashOfHashesV3`); gentree was not needed.
- rm-sync refuses a sync reply without `x-goog-hash: crc32c=<base64>`.
- The host for user tokens comes from discovery. Without the redirect that is
  `webapp-prod.cloud.remarkable.engineering`; a "401" from `/token/json/2/user/new` makes xochitl log out and
  discard the device token.
- rm-sync gets its login from xochitl. Without one it logs "No user id set, aborting sync execute".
- "Sync everything": `busctl --system call no.remarkable.sync /Synchronizer no.remarkable.sync.Synchronizer
  execute '(asasasb)' 0 0 0 false`.
- xochitl writes a page 10 s or more after the pen lifts; `sceneController.requestDeferredCompleted()` writes it
  at once.

## Search

Read from xochitl (`libs/search`, partly decompiled by address); **not yet seen on a tablet**. The index is
local (SQLite FTS5, `rm-search-index.db`); queries never leave the tablet.

- Only with the token scope `hws` (`FeatureToggles`), and the QML also wants a subscription.
- `GET /search/v1/settings` answers `{"searchEnabled": bool, "language"?}`. The same body is sent to change it
  (method number 5 in its program; which verb that is, is not confirmed).
- `GET /search/v1/delta` with `If-None-Match: <generation>` and `rm-expect-version: 2`. 304 = up to date, else
  `{"version": 2, "generation", "latest": bool, "changed": [{"generation", "entryId", "pageId"?, "deleted"}]}`.
  Ids must be 36 characters. One bad entry rejects the whole delta.
- For each change not deleted, `GET /search/v1/<entryId>[/<pageId>]`:
  - document or folder: `{"type": "DocumentType" | "CollectionType", "metadata": {"title", "tags": [{"name", "pageId"?}]}}`
  - page: `{"digital": [{"id", "content"}], "handwritten"?, "authorMap"?}`. Only the first `digital` entry is
    read. A key that is present must not be empty, and a page needs words.
- Handwriting, if it is ever offered: `"handwritten": {"content", "mainStrokes": {"resolution": "WORD",
  "strokes": [[range, ...], ...]}}`, where each range names strokes of the page. The range format is
  not worked out.
- `POST /search/v1/error`: error reports.

## The seams (where to cut)

1. **D-Bus seam, the cleanest.** xochitl never talks to the sync API itself. It calls the `rm-sync` daemon over
   the system bus (`no.remarkable.sync`, interface `no.remarkable.sync.Synchronizer`, exact XML in
   `tablet/reconstructed/rm-sync/dbus/no.remarkable.sync.Synchronizer.xml`). A replacement daemon that owns that
   bus name and implements those 7 methods / 9 signals can sync `/home/root/.local/share/remarkable/xochitl`
   to any storage (own server, WebDAV, rsync, git), with no reMarkable protocol, no tokens and no xochitl patch.
   systemd: `rm-sync.service` is `BindsTo=xochitl.service`; replace its `ExecStart` with a drop-in.
2. **Discovery/host seam (the rmfakecloud approach).** Redirect the hosts above to a self-hosted server
   (`/etc/hosts` + local CA + TLS proxy). The server must speak the same protocols. Note that **rmfakecloud
   (2026-12-04 HEAD) has no `/gentree/v1` and no OAuth device-code endpoint**, and its changelog claims compatibility
   only up to 3.20. 3.29.1 on this tablet may need those added, depending on which protocol flag the server
   advertises (`setProtocolFlag(u)` in the D-Bus API selects v3 vs gentree).
3. **Telemetry/OTA**: disable the units listed above. Masking `swupdate` matters most: an OTA would
   overwrite the modified rootfs slot.
