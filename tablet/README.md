# Tablet side

Tools to pull apart, modify and redeploy the software of a reMarkable Paper Pro ("Tatsu", OS **3.29.1.0**).
The goal is to change any part of it and run it with **self-hosted storage instead of reMarkable's cloud**.
No reMarkable software is included: the scripts extract it from your own tablet.

What talks to the cloud and where to cut it: [docs/cloud-endpoints.md](docs/cloud-endpoints.md).

**You can brick or wipe your tablet with these scripts. Back up first, read each script before running it,
and never modify the signed kernel.** Developer mode is required, and enabling it factory-resets the tablet.

---

## 1. The tablet

| | |
|---|---|
| Model / SoC | reMarkable Paper Pro ("Tatsu"), NXP i.MX93, aarch64, hostname `imx93-tatsu` |
| OS | 3.29.1.0, Codex Linux 6.0.112 (Yocto), Qt 6.10.3, systemd, busybox userland (`head -n N`, no `paste`, `strings`, `blockdev`) |
| Access | SSH as `root` over USB (`10.11.99.1`) or Wi-Fi (the password and IP are in the tablet's Settings, under copyright notices). Turn Wi-Fi SSH off with `rm-ssh-over-wlan off` |
| Partitions | `mmcblk0p2` = root_a, `mmcblk0p3` = root_b (A/B, ~440 MB ext4, mounted **read-only, no dm-verity**: `mount -o remount,rw /` works). `p4` = encrypted swap. `/home` is LUKS-encrypted by a TEE key (`/dev/mapper/home-encrypted-disk`) |
| Volatile | `/etc`, `/var/lib`, `/var/cache`, `/srv`, `/var/spool` are overlays on tmpfs: **changes there vanish at reboot**. Persistent changes go into the rootfs (`/usr/...`) or `/home` |
| Boot | `secboot=unlocked` (developer mode). Kernel is a signed `fitImage.ahab`: **never modify it**. Slot switch: `rootdev --active / --inactive / --switch / --next-boot` (uses `mmc bootpart enable`). Per-slot error counters in `/sys/devices/platform/lpgpr` |
| User data | Notebooks in `/home/root/.local/share/remarkable/xochitl/`: **the UI reads them live; never edit/delete without a backup**. Auth tokens in `/home/root/.local/share/remarkable/user-auth/*/credentials.json`: sensitive, not read or copied |
| Our files on the tablet | `/home/root/.local/share/localremarkable/` (shim, override.rcc, `enable-<unit>` switches) |

### Reaching it from a Windows PC
The scripts run in WSL:
- `bash tablet/tools/wsl-ssh-setup.sh <tablet-ip> [key]` (once) defines the SSH host alias **`rm`**.
- Then `wsl -- ssh rm '<cmd>'`. To run a whole local script on the tablet: `wsl -- bash tablet/tools/rm-run.sh script.sh`.
- From Git Bash, prefix with `MSYS_NO_PATHCONV=1`. Write multi-line remote commands to a file and pipe it
  (`ssh rm 'sh -s' < file`): inline `$vars` otherwise get expanded by the local shell.

---

## 2. Folder layout (`tablet/`)

Only `deploy/`, `proxy/`, `tools/`, `docs/`, `rootfs-overlay/` and `reconstructed/{preload,tools,patches,build.sh}` are in the
repository. Everything else is generated on your machine (section 7) and git-ignored.

| Path | What | Origin |
|---|---|---|
| `firmware/` | `root_a.img.gz`, `root_b.img.gz` (raw slot dumps), `rootfs-live.tar.gz`, `device-info.txt` | `tools/pull-firmware.sh` (git-ignored: large) |
| `rootfs/` | the unpacked live root filesystem (365 MB) | `tools/unpack-rootfs.sh` |
| `bin/` | the 32 proprietary binaries (xochitl, rm-sync, user-authenticator-cli, mdm-agent, libqsgepaper.so, …) | copied from `rootfs/` |
| **`src/`** | **everything that already is source, copied verbatim** (1291 files): `src/xochitl/resources/` (the whole QML/JS UI, 974 files out of 92 embedded resource trees), `src/rm-sync/resources/`, `src/system/` (reMarkable's shell scripts, systemd units, D-Bus policies, configs), `src/webui/` (USB web interface), `src/share/` | `tools/collect-source.sh`, `tools/qrc_extract.py` |
| `qrc/` | raw per-tree extraction output of the embedded Qt resources (with `_qrc_manifest.tsv`) | `tools/run-qrc.sh` (`tools/`) |
| `moc/<bin>/` | recovered Qt class declarations: `metaobjects.json`, `headers/*.h` (signals, slots, properties, enums), `qml_types.json`. xochitl 432 classes (131 QML-exposed), rm-sync 82 | `tools/run-moc.sh` → `moc_extract_elf.py` |
| `decompiled/<bin>/` | Ghidra 12.2 pseudo-C of each binary, by address (`_global/<addr>.c`) and namespace | `tools/decompile.sh` |
| **`decompiled-by-source/<bin>/`** | the same pseudo-C **regrouped into the original source files** (e.g. `xochitl/src/xofm/libs/http/src/transaction.cpp`), `INDEX.txt` lists them | `tools/group_by_source.py` |
| `analysis/` | `source-files.txt` (the 452 original source paths of the xochitl repo), `api-paths.txt`, `cloud-hosts-by-file.txt`, `proprietary-elfs.txt`, `rust-crates.txt` (exact crate versions of the Rust programs) | `tools/*.sh` |
| `docs/` | `cloud-endpoints.md` (cloud surface + seams) | written |
| **`reconstructed/`** | things you build: `preload/qrc_override.c` (UI override shim), `tools/rcc_pack.py` (writes .rcc files), `patches/` (small QML changes), `overrides/xochitl/` (**your QML edits**, generated from `patches/` on first build, git-ignored), `build.sh`, `out/` | written |
| **`rootfs-overlay/`** | files to lay over the OS when flashing (mirrors `/`) | written |
| `proxy/` | the program that sends the tablet to your own server (section 6) | written |
| `deploy/` | `proxy.sh`, `deploy-ui.sh`, `revert-ui.sh`, `disable-telemetry-ota.sh`, `flash-rootfs.sh` | written |
| `tools/` | every regeneration script (below) | written |

Original source tree layout (from `__FILE__` strings): `xochitl/src/{xofm/{libs,modules,bundles},entry,worker,notifications,updates,…}`,
vcpkg ports (`vcpkg-user-authenticator/crates/…`), see `analysis/source-files.txt`.

---

## 3. Editing the UI (the main workflow)

xochitl's UI is QML compiled into the binary as Qt resources. We don't patch the binary. An `LD_PRELOAD` shim
(`reconstructed/preload/qrc_override.c`) hooks `qRegisterResourceData` and registers **our** `override.rcc`
before xochitl's own resources. Qt returns the first match, so any file in the override wins and everything else stays stock.
`QML_DISABLE_DISK_CACHE=1` makes Qt use the QML source instead of the precompiled copies.

**Anything we add to the interface must match the existing theme as closely as possible:** use the components,
fonts and icons that the surrounding screen already uses.

1. Copy the file you want from `src/xochitl/resources/<path>` to `reconstructed/overrides/xochitl/<same path>` and edit it.
   (The path is the qrc path: `qt/qml/xofm/modules/homescreen/qml/NavigatorWindow.qml` is `qrc:/qt/qml/xofm/.../NavigatorWindow.qml`.)
2. `wsl -- bash tablet/deploy/deploy-ui.sh`: builds the shim (zig cc → aarch64 glibc 2.34) and `override.rcc`,
   verifies the .rcc by resolving every file the way Qt does, copies both to the tablet, installs the systemd drop-in, and restarts xochitl.
   - default: the drop-in goes into `/etc` (volatile), so a **reboot returns to stock**
   - `--persist`: drop-in written into the rootfs
3. Undo: `wsl -- bash tablet/deploy/revert-ui.sh` (or just reboot after a volatile deploy).

Debugging: xochitl's log handler **drops QML `console.log/warn`**. To prove code ran, write a file:
`QML_XHR_ALLOW_FILE_WRITE=1` is set, so `var x=new XMLHttpRequest(); x.open("PUT","file:///tmp/x"); x.send("hi")` works.
`reconstructed/patches/examples/` has demonstration patches, including such a probe; they are not built
unless moved up into `patches/`.
Logs: `ssh rm 'journalctl -u xochitl -b | grep qrc_override'` should say `registered … ok`.
Verified on the tablet 2026-12-06.

Recovering C++ logic: find the class in `moc/xochitl/headers/`, the source file in `analysis/source-files.txt`,
and its decompiled body in `decompiled-by-source/xochitl/<path>.cpp`. C++ changes need either a re-implementation
of that component (e.g. a replacement daemon, as for rm-sync) or a binary patch; there is no compilable xochitl source.

---

## 4. Turning off telemetry, crash upload, MDM and OTA

`wsl -- bash tablet/deploy/disable-telemetry-ota.sh [--persist | --revert]`

Adds a drop-in to 15 units (memfaultd + memfault-*, crashuploader, mdm-agent, mdm-software-force-restart,
swupdate.service/.socket/-progress, battery-status/nm/remarkable-counter/slumber metrics) making them
`ConditionPathExists=/home/root/.local/share/localremarkable/enable-<unit>`: they're skipped unless that file exists.
A skipped condition is not a failure, so dependents (update-engine needs swupdate) keep working.
Not `systemctl mask`, because `/etc` doesn't survive a reboot.
Default writes `/run` (until reboot); `--persist` writes the rootfs.
**swupdate matters most**: an OTA rewrites the other slot and switches to it, discarding all rootfs changes.
xochitl's in-app analytics (`ping.remarkable.com/analytics`) is separate: it's in QML/C++ (see cloud-endpoints.md).
Runtime mode tested 2026-12-06: all 15 units inactive, xochitl and rm-sync fine.

## 5. Flashing a modified OS (A/B, with fallback)

`wsl -- bash tablet/deploy/flash-rootfs.sh [--reboot] [overlay dir]` (default overlay `tablet/rootfs-overlay/`)

On the tablet: dd the active slot to the inactive slot, e2fsck, extract the overlay into it, write `/etc/localremarkable-build`,
`rootdev --switch`. The running slot is never modified, so it stays the fallback.
Go back: `ssh rm 'rootdev --switch && reboot'`. `boot/` in an overlay is refused (signed kernel).
The default overlay contains the xochitl override drop-in and all the telemetry/OTA-off drop-ins, so
flashing it is the "persistent" version of sections 3 and 4. Put any other rootfs file you want changed into the overlay.

Restoring an original slot image: `firmware/root_{a,b}.img.gz` are byte-exact dumps
(`gunzip -c root_a.img.gz | ssh rm 'dd of=/dev/mmcblk0p<inactive> bs=4M'`, inactive slot only).

---

## 6. Replacing the cloud

**Back up first:** `wsl -- bash tablet/tools/backup-library.sh` copies the notebooks to
`~/remarkable-backups/<date>/` and checks every file against the tablet. To see that a backup opens, point
the desktop app at a copy of its `files/xochitl` folder with `RM_LIBRARY_DIR` (sync stays off).
Restoring means stopping `xochitl`, moving the tablet's folder aside, unpacking `xochitl.tar` in its place
and starting `xochitl` again. **Restoring has not been tried on a tablet.**

### The proxy
Our server is in [../server/](../server/README.md). A small program on the tablet ([proxy/](proxy/), Rust)
answers reMarkable's names and forwards to your server; the install script also blocks the telemetry, retail,
MDM and update names.

Tried on the tablet (OS 3.29.1, 2026-12-07), installed without `--persist`: it accepted the certificate, paired
and synced both ways with `/sync/v3`, with its 98 items intact. It insists on a checksum header on every sync
reply, which our server sends.

**The tablet unpairs itself if it ever reaches reMarkable while paired with your server:** reMarkable refuses
your server's login with "401" and the tablet throws the login away. It then neither sends nor receives, with no
clear message. This happened when an earlier install script removed the redirects for a moment with the
interface running. The script now stops the interface first; it ran cleanly on the tablet on 2026-12-08.
A reboot (without `--persist`) or an OS update removes the redirects too. With `--persist` the tablet stayed paired through a reboot (2026-12-08). To recover: install again if the
redirects are gone (`status` shows them), then pair the tablet again.

Build it in WSL (needs rustup with the `aarch64-unknown-linux-gnu` target, and zig):

```powershell
wsl -- bash tablet/proxy/build.sh
```

Install, with your server's address. Without `--persist` a reboot undoes it, and unpairs the tablet. `--persist` also writes the changes into the running slot's root filesystem (`/etc` below its temporary layer, and the unit in `/usr/lib/systemd`); `revert` undoes both:

```powershell
wsl -- bash tablet/deploy/proxy.sh install --server https://sync.example.com
```

```powershell
wsl -- bash tablet/deploy/proxy.sh status
```

```powershell
wsl -- bash tablet/deploy/proxy.sh revert
```

It refuses to install without a backup. It makes your own certificate authority, limited to reMarkable's names,
whose private key stays on your computer in `~/.config/reMarkablyLocal-proxy`. The tablet then has to be
paired with your server. Its documents stayed and merged without conflicts when tried, but back up first.

### Live sync
Left alone (OS 3.29.1), the tablet sends what you write only once the notebook is closed, and it writes a page to
disk about 10 seconds or more after the pen lifts. Two changes get it sent while the notebook stays open:

- `reconstructed/patches/DocumentView.patch` has the interface write queued ink every 2 seconds
  (install with `deploy/deploy-ui.sh`, section 3).
- The proxy, started with `--sync-on-save` (the install script does this), asks `rm-sync` to sync when a page
  is saved. Asking it over D-Bus uploaded an open notebook, about a second after the save.

So expect a few seconds, not instant. Edits from the desktop app show in an open notebook after a few seconds.
Timed on the tablet on 2026-12-08 with both: each stroke reached the server 2 to 4 seconds after the pen lifted
(the page is written within 2 seconds, and the upload takes about 1.5 seconds). Before them it took about 18 seconds.

### Moving the tablet over: checklist
Done up to step 5 on 2026-12-07; of step 6, pairing, sync both ways, version history and live sync work. Step 7 (`--persist`) done on 2026-12-08. Stop at the first
step that fails.

1. Back up, and check that a copy of the backup opens.
2. Turn off updates (section 4).
3. Run the server and give it an HTTPS name (a Cloudflare tunnel): the desktop app needs HTTPS to pair.
4. Fill the server from a **copy** of the library (`import`), pair the desktop app, and check that it syncs.
5. Install the proxy without `--persist`, pair the tablet, and approve its code on the server.
6. Test: pairing and token refresh, a full sync, edits both ways, notifications, time machine and restore, and
   that nothing reaches reMarkable. Note whether it uses `/sync/v3` or `/gentree`.
7. Only then `--persist`.

Only sync, sign-in and version history are replaced. **With reMarkable's hosts redirected or blocked, expect
screen share, handwriting conversion, email, integrations and search to stop working** until our server has them.
`proxy.sh revert`, or a reboot after an install without `--persist`, undoes the redirect. Pairing with your server
replaces the tablet's reMarkable login, which neither of those restores: pair it with reMarkable again.

### The seams
See [docs/cloud-endpoints.md](docs/cloud-endpoints.md). We took the host seam. In short:
- **D-Bus seam (preferred):** xochitl never talks to the sync API; it calls the `rm-sync` daemon over the system bus,
  name `no.remarkable.sync`, whose introspection XML is embedded in the rm-sync binary (`Q_CLASSINFO` of its adaptor)
  (7 methods, 9 signals). A replacement daemon owning that name can sync the xochitl folder to any self-hosted store.
  rm-sync's own logic: `decompiled-by-source/rm-sync/`, classes in `moc/rm-sync/headers/`.
- **Host seam (rmfakecloud):** redirect hosts to a self-hosted server. rmfakecloud (as of 2026-12) doesn't implement `/gentree/v1` or the OAuth device-code endpoint, and only claims compatibility up to 3.20.
- Pairing (from the desktop work): `GET internal.cloud…/discovery/v1/endpoints` → `POST https://<webapp>/token/json/2/device/new`
  `{code, deviceDesc, deviceID}` → device token (plain text); `POST /token/json/2/user/new` (Bearer device token) → user JWT
  (claims auth0-profile, tectonic, level); logout `POST /token/json/3/device/delete`. Desktop implementation:
  `desktop-app/src/backend/{session,authentication}.cpp`, `RM_CLOUD_HOST` points it at one host.

---

## 7. Regenerating everything

All run in WSL from the repo root (`wsl -- bash …`). The toolchain installs into WSL `~/re-tools`.

| Step | Command | Output |
|---|---|---|
| tools (JDK 25, Ghidra 12.2, zig 0.17.1) | `bash tablet/tools/install-re-tools.sh` | `~/re-tools` |
| ssh alias | `bash tablet/tools/wsl-ssh-setup.sh` | `~/.ssh/config` host `rm` |
| dump slots + live rootfs | `bash tablet/tools/pull-firmware.sh` | `tablet/firmware/` |
| unpack | `bash tablet/tools/unpack-rootfs.sh` | `tablet/rootfs/` |
| copy binaries | `bash tablet/tools/pull-bins.sh` (+ cp from rootfs) | `tablet/bin/` |
| embedded QML/resources | `bash tablet/tools/run-qrc.sh` (uses `tablet/tools/qrc_extract.py`) | `tablet/qrc/` |
| verbatim source tree | `bash tablet/tools/collect-source.sh` | `tablet/src/` |
| Qt metaobjects | `bash tablet/tools/run-moc.sh "xochitl rm-sync …"` | `tablet/moc/` |
| Ghidra (slow: xochitl takes hours) | `bash tablet/tools/decompile.sh <bin>…` | `tablet/decompiled/` |
| regroup by source | `python3 -I tablet/tools/group_by_source.py tablet/decompiled/<bin> tablet/decompiled-by-source/<bin> [tablet/moc/<bin>/metaobjects.json] --elf tablet/bin/<bin> [--repo vcpkg-user-authenticator]` | `tablet/decompiled-by-source/` |
| analysis | `tablet/tools/{survey,endpoints,source-paths,rust-crates}.sh` | `tablet/analysis/` |

Notes: Ghidra needs JDK **25**; its demangler binaries need `chmod +x` (the installer does it). PIE image base in Ghidra is `0x100000`.
`decompile.sh` reuses `desktop-app/tools/ghidra/DecompileAll.java`.
`moc_extract_elf.py` classifies by **section**, because `.rodata` lives in the R+X segment.
`group_by_source.py --elf` resolves path labels through `R_AARCH64_RELATIVE` relocations (needed for Rust panic locations).

