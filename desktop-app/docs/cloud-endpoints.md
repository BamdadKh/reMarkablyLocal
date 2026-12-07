# reMarkable desktop app 3.29.0: cloud endpoints

Source: strings in `original/reMarkable.exe` plus the decompiled HTTP and sync libraries
(`extracted/decompiled_by_source/src/xofm/libs/{http,network,sync}`).
The tablet side is in [../../tablet/docs/cloud-endpoints.md](../../tablet/docs/cloud-endpoints.md).

## Hosts

| Host | Used for |
|---|---|
| `internal.cloud.remarkable.com` | Main API: tokens, sync v3/v4, gentree, notifications, screenshare, handwriting |
| `<region>.tectonic.remarkable.com` (string `.tectonic.remarkable.com`) | Regional "tectonic" backend; the region is chosen after auth |
| `auth.remarkable.com/tectonic` | Tectonic auth |
| `my.remarkable.com` | Web account pages, one-time pairing code |
| `methods.remarkable.com` | "Methods" integration (navigation `SourceType::Methods`) |
| `errors.cloud.remarkable.com` | Error / crash reporting |
| `get-updates.cloud.remarkable.engineering/…/appcast.xml` | WinSparkle auto-update (registry `HKCU\Software\remarkable\desktop`, `UpdateUUID`) |
| `dev.` / `qa.` / `stage.internal.cloud.remarkable.com`, `development.` / `qa.` / `staging.my.remarkable.com` | Non-production environments, selectable at runtime |

## Paths

| Path | Purpose |
|---|---|
| `/token/json/2/device/new` | Register the device (desktop) with a one-time code → device token |
| `/token/json/2/user/new` | Exchange the device token for a short-lived user token |
| `/token/json/3/device/delete` | Log out / unregister |
| `/v1/endpoints`, `/v1` | Service discovery |
| `/sync/v3/root`, `/sync/v4/root` | Read or update the root hash plus generation (optimistic concurrency) |
| `/sync/v3/files/<hash>` | Content-addressed blob GET/PUT (index files, `.content`, `.metadata`, `.rm` pages, PDFs) |
| `/sync/v3/` + `missing`, `check-files` | Batch existence checks |
| `/sync/reports/v1` | Sync telemetry |
| `/gentree/v1/` + `GetEntries`, `GetFiles`, `GetFile`, `PutFile`, `DeleteEntry`, `EntrySession` | Newer "gentree" sync protocol (`rmsync::gentree::*` jobs) |
| `/notifications/ws/json/1` | WebSocket push: tells other clients that the root changed |
| `/screenshare/v1` | Screen-share broker (WebRTC through `datachannel.dll` / `juice.dll`) |
| `/convert/v1/handwriting`, `/v1/handwriting` | Handwriting recognition (cloud) |

## Client-side sync architecture (from moc metadata)

- `xofm::libs::syncinterface::ISynchronizerProxy` is the seam between the app and sync.
  `SynchronizerInProcess` is the real implementation; there is also a
  `NoRemarkableSyncSynchronizerInterface` (a built-in "no sync" mode).
- `rmsync::Synchronizer` is a state machine of actions:
  `LoadPreviousTree → BuildLocalTree → RequestServerRootHash → BuildServerTree → ResolveTree →
  TransfersAndRemoval → UpdateServerRoot{Hash,Schema} → SavePreviousTree → Finished`.
  The jobs are `DownloadRootHash`, `DownloadSchema`, `DownloadBlob`, `UploadBlob`,
  `UploadRootHash` and `CheckMissingFiles`.
- `rmsync::gentree::*` mirrors that pipeline for `/gentree/v1`.
- Local store: `%APPDATA%\remarkable\desktop\<uuid>.{metadata,content,pagedata,pdf,epub,local}`,
  `<uuid>/` (pages), `<uuid>.thumbnails/`, and a `.tree` sync cache. This is the same
  xochitl format as the tablet's `/home/root/.local/share/remarkable/xochitl`.
