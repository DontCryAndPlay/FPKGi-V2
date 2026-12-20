# Configuration

On the console everything lives in `/user/data/FPKGi/` (shared with FPKGi 1.x):

| Path | What |
|---|---|
| `config.json` | Settings (created at first start; unknown keys are kept when the app saves it; if it cannot be parsed it is left untouched). Keys are case-insensitive. |
| `ContentJSONs/*.json` | Local catalogs, see [CATALOG-FORMAT.md](CATALOG-FORMAT.md). |
| `meta/` | Game metadata cache and filter data, see [METADATA-DB.md](METADATA-DB.md). Safe to delete. |
| `Downloads/` | Default download folder (`downloadPath`). |
| `download_options.txt`, `download_profiles.txt` | Optional tuning (see below) and the per-host profile learned by the adaptive download tuner. |
| `gpu_start.txt`, `video_gl_start.txt` | Short-lived markers the GPU renderer and the trailer player leave while starting, so that a start which crashed is not repeated (the next start uses the CPU path). Created and removed by the app. |
| `/data/FPKGi/fpkgi-v2.log` | Log, only written with debug mode on (Settings, Advanced); the previous one is kept as `fpkgi-v2.old.log` once it passes 4 MB at start. |
| `/data/FPKGi/update.pkg` | A self-update package while it is being downloaded and checked; deleted afterwards. |
| `/data/FPKGi/device.key` | Secret generated for the optional PKG portal. Never share it. |

## config.json

```json
{
  "FILTERING": {
    "CONTENT": "all",
    "SORT": {"type": "name", "ascending": true},
    "REGIONS": ["Asia", "Europe", "Japan", "USA"]
  },
  "PREFERENCES": {
    "DOWNLOADS": {
      "directDownload": true, "downloadPath": "/user/data/FPKGi/Downloads/",
      "installAfter": true, "deleteAfter": true, "cleanupAfter": true, "deleteOnCancel": false,
      "installMethod": "bgft"
    },
    "APPLICATION": {
      "populateViaWeb": false, "hideInstalled": false, "enableUpdates": true,
      "uiStyle": "classic", "language": "auto", "renderer": "gpu", "debugLog": false,
      "usePortal": true, "portalHost": "",
      "selfUpdate": false, "updateUrl": null,
      "storeMetadata": true, "metadataUrl": null
    },
    "CONTENT_URLS": {"games": null, "updates": null, "DLC": null, "apps": null}
  }
}
```

| Key | Values / meaning |
|---|---|
| `FILTERING.SORT.type` | `name`, `size`, `region`, `titleid` |
| `FILTERING.CONTENT` | FPKGi 1.x's selected tab; kept in the file, not used by V2. |
| `FILTERING.REGIONS` | Regions shown (`Asia`, `Europe`, `Japan`, `USA`, plus any other code your catalogs use). Edited in Settings, Content, Regions or here; at least one must stay selected. Entries with no region or `ALL` are always shown. |
| `DOWNLOADS.directDownload` | Download inside the app (otherwise the console's background downloader is used). |
| `DOWNLOADS.installAfter` / `deleteAfter` | Install when the download finishes / delete the `.pkg` afterwards (default on, frees space). |
| `DOWNLOADS.cleanupAfter` | After a confirmed install, delete the leftover `download0.dat` files of the console's downloader (Settings, "Clean up after install"). |
| `DOWNLOADS.installMethod` | `bgft` (default) or `appinst` (experimental). |
| `APPLICATION.uiStyle` | `classic`, `ps4`, `ps5`. |
| `APPLICATION.language` | `auto` (console language) or one of `en es fr de it pt-PT pt-BR ru pl nl tr ja ko zh-Hans zh-Hant`. |
| `APPLICATION.renderer` | `gpu` (Piglet / OpenGL ES 2, falls back to the CPU renderer if it cannot start) or `cpu`. Read at start. |
| `APPLICATION.hideInstalled` / `enableUpdates` | Hide installed packages in the lists / allow update checks (also the signed self-update). |
| `APPLICATION.debugLog` | `true` writes the log file (Settings, Advanced, "Debug mode"). Default `false`. |
| `APPLICATION.welcomeShown` | Set when the first-run help screen is closed. |
| `APPLICATION.populateViaWeb` | Load catalogs from `CONTENT_URLS` instead of only local files. |
| `APPLICATION.portalHost` / `usePortal` | Optional PKG portal, see [PORTAL.md](PORTAL.md). |
| `APPLICATION.selfUpdate` / `updateUrl` | Signed self-update from the GitHub releases (default) or your own manifest URL, see [SELF-UPDATE.md](SELF-UPDATE.md). `selfUpdate` is off by default. |
| `APPLICATION.storeMetadata` | `true` (default): the details page may ask the PlayStation Store for missing fields. `false`: the store is never contacted. |
| `APPLICATION.metadataUrl` | Base URL of a metadata database (`<base>/<TITLE_ID>.json`, `<base>/index.json`), `null` = off. See [METADATA-DB.md](METADATA-DB.md). |
| `APPLICATION.insecureCatalogs` | HTTPS certificates are always checked against the CA list shipped in the package. For a catalog on a server with a self-signed certificate, list its `CONTENT_URLS` key here (for example `["games"]`): requests to that catalog's host are then not checked. Absent or empty by default; never applies to the portal host, GitHub or the update URL. |

FPKGi's own keys (`background_uri`, `backgroundMusic`) are kept when the app saves the file, even though V2 does
not use them.

## download_options.txt

Optional `key=value` lines in `/user/data/FPKGi/download_options.txt`, read at start. They are for diagnostics and
tuning, not needed normally, and not a stable interface; the download engine adapts connections and buffers per
host by itself. Examples: `curl_buffer_kb=512`, `http_test=1` (download over plain http, to measure TLS cost),
`gpu_draw=cpu` (GPU present, UI drawn on the CPU), `gpu_sys_mb` / `gpu_video_mb` / `gpu_flex_mb` (GPU memory pools),
`video=sdl` (SDL's video output instead of the app's own), `avplayer_*` (trailer player: `avplayer_frames`,
`avplayer_mem`, `avplayer_zerocopy`, `avplayer_sync=none`...). The reasoning behind each is in
[DECISIONS.md](DECISIONS.md).

## Install paths

Install paths the app checks (installed state, update evaluation): `/user/app/<id>/app.pkg` (game),
`/user/patch/<id>/patch.pkg` (update), `/user/addcont/<id>/<label>/ac.pkg` (DLC), also under `/mnt/ext0`; the
installed version is read from the console's `appmeta` `param.sfo`.
