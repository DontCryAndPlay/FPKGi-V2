<!-- Design notes and decisions of FPKGi V2, kept from the development log. Paths such as /user/data/FPKGi are on the console. -->

# FPKGi V2 (native) — decisions and limitations

PS4 app in C++11 + SDL2 (software renderer) + stb_truetype (formerly SceFreeType) + libcurl/polarssl,
without Unity (the sandbox escape is our own, `src/sandbox.cpp`). It installs over FPKGi: TITLE_ID `PKGI13337`, CONTENT_ID
`ED1633-PKGI13337_00-0000000000000000`, version 2.00.

## Building

- `./build.sh`: `make` in docker (`uob-prx-builder:1`, 4 CPUs, nice) → `eboot.bin`; then on the host
  `param.sfo`, `create-gp4`, `PkgTool.Core pkg_build` and `pkg_validate` (fails if anything other than OK
  is reported).
- `./build.sh clean` cleans up. Output: `ED1633-PKGI13337_00-0000000000000000.pkg`.
- `tests/run_tests.sh`: host tests of the update evaluation (portal-shaped data in
  `tests/updates_eval_case.json` + `tests/games_case.json`).
- `tests/hostsmoke/run.sh`: builds the real UI against the host's SDL2 (docker image
  `fpkgiv2-hostsmoke:1`, console APIs stubbed), drives it with scripted buttons and leaves a screenshot
  of every screen in `tests/hostsmoke/out/`.

## Modules (`src/`)

- `download.cpp`: the engine of `UnityOrbisBridge/plugin/source/download.cpp` almost verbatim (ranged
  pieces, ordered writer, `.resume` as prefix, probe, single-connection fallback, per-host profiles in
  `download_profiles.txt`, `download_options.txt`). Changes: state in atomics, no dialogs, returns bool,
  records the last HTTP >= 400, and `cancelDownload` is reset by the task worker.
- `tasks.cpp`: a single worker; download and install always in sequence. Per-phase timing log. Checks
  free space before downloading and the `\x7FCNT` magic before installing.
- `installer.cpp`: BGFT like the plugin, but `package_size` = file size (not
  `sceAppInstUtilAppGetSize`, which failed for games not installed: the "downloads but doesn't install"
  bug). Uninstall on conflict 0x80990088/0x80990015 only if the pkg is a base app (`is_app`), never for
  patches/DLC. Optional AppInstUtil method (`sceAppInstUtilAppInstallPkg`) with BGFT as fallback.
  AppInstUtil/BGFT/SysUtil are resolved with `sceKernelLoadStartModule` + `sceKernelDlsym` (they are not
  load-time dependencies of the eboot: if they fail, the app still starts and logs it).
- `updates_eval.cpp`: pure function (required FW = max(min_fw, `[x.yy]` tag), duplicates by
  title+version+tag, cumulative patches → only the latest version, build chosen by the base game's tag).
  Verdicts: Needed / Recommended / Installed / Not needed / Backport (not needed) / Duplicate /
  Not for your FW (blocked). "Install needed updates" queues Needed + Recommended (at most one per game).
- `portal.cpp`: headers `X-FPKGi-Device` (HMAC-SHA256 of the OpenPSID), `X-FPKGi-Key`
  (`/data/FPKGi/device.key`, 32 bytes from `/dev/urandom`) and User-Agent `FPKGi/2.00 (FW x.yy)`, sent
  **only** to the host in `config.json` `PREFERENCES.APPLICATION.portalHost` (the key is secret: it is never
  sent to other servers). No host is built in: with `portalHost` empty (the default) there is no portal
  and the "Use PKG portal" setting is hidden. Portal 403 errors are shown on screen and logged; error
  tokens are matched in English (`missing_identification`, `pending`, `revoked`, `key_mismatch`,
  `invalid_link`) and the portal's older tokens by FNV-1a hash. A pkg link answering 403 → the JSON is
  requested again and the download retried with the new URL (matched by the stable part of the signed
  path).
- Content: portal (setting "Use PKG portal", on by default when a host is configured) → `CONTENT_URLS` if
  `populateViaWeb` → local `ContentJSONs/*.json`. If the portal doesn't answer or refuses, it isn't waited
  on again during that load.
- `config.cpp`: same `config.json` as FPKGi (case-insensitive keys); the whole document is kept when
  saving and `installMethod`, `usePortal` and `portalHost` are added (FPKGi 1.x ignores them). If the JSON
  can't be read, it is not overwritten.
- UI (`ui.cpp`, `gfx.cpp`, `covers.cpp`): tabs Games/Updates/DLCs/All, game view grouped by title_id,
  details, downloads, settings, storage, credits. Background pre-darkened once; redrawn only when
  something changes. Glyphs cached as textures per (size, character). Covers fetched and scaled on a
  worker thread, LRU cache (300 thumbnails, 24 large).

## Controls (same in all three themes; also in Settings › Controls & credits)

- X: install (list) / open game (Updates, DLCs).
- Square: details; in the game view, install the needed updates / all DLC.
- Triangle: Search & filters (Games / Updates / DLCs / All lists); details in the game view.
- OPTIONS: Settings (again: close). Formerly Triangle.
- TOUCHPAD: download queue (formerly OPTIONS); also in Settings › Downloads.
- L1/R1 tab · d-pad/stick navigates · L2/R2 or left/right page · Circle back, double press exits; in the
  lists with a search or filter active, Circle first clears them (footer: "Clear filters").

## UI themes (`APPLICATION.uiStyle`: classic | ps4 | ps5; classic by default)

Only drawing and geometry (visible rows) change; navigation is the same.
- Classic: the original V2.
- PS4: blue wave background generated when the theme is chosen (periodic in X) and scrolled ~24 px/s
  (≈25 fps; 15 fps with active downloads), large card on the left with the cover and data of the focused
  item, list on the right, focus with a bright frame, eased scale and movement, tabs with icons, real
  ✕ ◯ ▢ △ glyphs in colour.
- PS5: clean gradient, rounded cards, minimal top bar with pill tabs, monochrome glyphs.
- The glyphs come from `assets/fonts/DejaVuSans-Glyphs.ttf` (DejaVu Sans subset, licence in
  `LICENSE-DejaVu.txt`) as a fallback font for NotoSans, which lacks them.
- Screenshots of the three themes: `tests/hostsmoke/out/{classic,ps4,ps5}_*.png`.

## Signed self-update (off by default)

- Feasible with the toolchain: polarssl 1.3 has no ed25519, so it is **ECDSA P-256 + SHA-256**
  (`pk_parse_public_key` + `pk_verify`).
- Enabled with `APPLICATION.selfUpdate: true` (still off by default) and honours `enableUpdates`. Source:
  `APPLICATION.updateUrl` when set, else the latest GitHub release's signed manifest,
  `https://github.com/DontCryAndPlay/FPKGi-V2/releases/latest/download/manifest.json` (`SELF_UPDATE_DEFAULT_URL`;
  github.com redirects to the release-asset host, libcurl follows up to 10 redirects; no API call, no token). The
  release workflow attaches `manifest.json` (signed by tools/sign_update.sh with `pkg_url` =
  `…/releases/download/v<VERSION>/FPKGi-V2_<VERSION>.pkg`, also a redirect, followed by the download engine).
  No release yet = HTTP 404 = "Update check failed". Settings: "App updates (signed)" (shows the URL in use) and
  "Check for app update now" (always shown).
- Manifest (JSON):
  `{"version":"2.01","pkg_url":"https://…/x.pkg","sha256":"<64 lowercase hex>","size":<bytes>,"notes":"…","signature":"<base64>"}`
- Signature: ECDSA P-256, base64 DER, over SHA-256 of the exact bytes
  `"FPKGi-V2-update\n<version>\n<pkg_url>\n<sha256>\n<size>\n<notes>\n"` (the notes the update dialog shows are signed). Generated with
  `tools/sign_update.sh <pkg> <version> <pkg_url> <private_key.pem> [notes] > manifest.json`.
- Public key embedded in `src/selfupdate.cpp`:
  ```
  -----BEGIN PUBLIC KEY-----
  MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEpbTL3jGRjUTM9+7siyZMfreMWeBK
  gKLNUDJ5DqSGMpu9sp00b5bE7F+Z3HeqHgxgPqm0Jwx2jU0iPf7vzAtPmg==
  -----END PUBLIC KEY-----
  ```
  The private key is kept outside the repository (mode 600). Guard it: whoever has it can sign updates.
- Flow: if the manifest doesn't verify, it is ignored (logged). If the version is greater than 2.00, the
  app asks. It downloads with the engine to `/data/FPKGi/update.pkg` (always direct, never BGFT web) and
  checks size, magic, content id `ED1633-PKGI13337_00-…` and sha256 against the signed manifest. If
  anything fails, it deletes the file and doesn't install. If everything passes, it installs with the
  configured method and deletes `update.pkg`.
- Test: `tests/run_tests.sh` verifies a manifest signed with openssl (accepted) and a tampered one
  (rejected), with mbedtls 2.28 and the polarssl 1.3 API (`compat-1.3.h`).
- Risk: it hasn't been tested that BGFT installs over the app while it is running (homebrew stores do
  it); the final message asks to restart FPKGi V2.

## Limitations / risks

- Console-specific parts (sandbox escape, BGFT, AppInstUtil, `_fstatfs`, OpenPSID) follow the plugin's
  code, which worked; the UI has also been driven on the host with stubs.
- PS4 only (the plugin's PS5/etaHEN paths are not ported).
- BGFT `user_id` = 0 as in the plugin (the foreground user is obtained and logged).
- The AppInstUtil method is experimental: it's unclear whether `sceAppInstUtilAppInstallPkg` blocks;
  progress is followed with `sceAppInstUtilGetInstallProgress(content_id)`.
- Installed version for "Installed" in updates: `APP_VER` from `/system_data/priv/appmeta/<TID>/param.sfo`
  (or `/user/appmeta`); if it can't be read, nothing is marked as installed.
- Disk health: free/total space only (the PS4 doesn't give SMART data to apps). No defragmentation.
- UI texts in English (portal errors too).
- Regions: Settings > Content > Regions (checklist, see "Settings layout"); stored in `config.json` (FILTERING.REGIONS).

## Start-up and diagnostics (after the first hang on console)

- `main` order: signal handlers → jailbreak (sandbox.cpp) → config → SDL_Init/window/renderer → splash
  (background + icon0 + bar, text once the font is loaded) → system services (foreground user, network,
  AppInstUtil/BGFT) → portal → catalog → task worker → UI. Every step leaves `Step: …` in the log; after
  SDL_Init, the window, the renderer, the splash and the first frame there is an "ok" line.
- Log: sent to klog and stderr. Whatever is logged before /data can be opened is kept in memory and
  flushed once out of the sandbox. On a fatal signal (SEGV/BUS/ILL/FPE/ABRT) the current step is written.
  Uncaught C++ exceptions are logged too.
- `sceUserServiceInitialize` is no longer called (SDL's port does it; calling it earlier breaks its
  controller init). `curl_global_init` is no longer called at start-up: it runs under a mutex on the
  first request, without `std::call_once` (the last console log stopped right before that call).
- Portal v2: names arrive without `[UPD vX] `/`[DLC] `/`[APP] `. The type comes from the endpoint and the
  update evaluation doesn't depend on the name (the test checks it). On screen the prefix is removed if
  present (old JSONs), and in the game view each update shows as "Update v1.18 (backport)". Downloaded
  files keep FPKGi 1.x naming (`[UPD v1.18] Game`, `[DLC] Pack`) even when the JSON has no prefix, so that
  game, update and DLC don't share a name.

## Second hang on console (CE-34878-0 in "catalog + task worker")

- `/app0` is no longer reachable after `jbc_set_cred` (real root): background, icon and fonts are read
  into memory **before** the jailbreak (`assets.cpp`) and used from memory.
- The toolchain's `SDL2_image` **has no PNG or JPEG** (`IMG_LoadPNG_RW`/`IMG_LoadJPG_RW` return NULL and
  `IMG_Init` gives 0). Images are decoded with `stb_image` (`include/stb`) in `DecodeImage()`, and
  `-lSDL2_image` is no longer linked. This applies to covers too.
- Threads: no more `std::thread`. All use libkernel's `pthread_create` with an explicit stack, in
  `threads.cpp`, logged on creation and start. `ReadWholeFile`'s 64 KB buffer moved to the heap. After
  the jailbreak there is a self-test: it writes to /data and /user/data and logs from another thread.
- Fatal faults: besides `signal()`, `sceKernelInstallExceptionHandler` (SEGV/BUS/ILL) writes the current
  step to klog and to the log without taking the log mutex, and ends the process.
- Docker: the `uob-prx-builder:1` and `fpkgiv2-hostsmoke:*` images were rebuilt (ubuntu 22.04 +
  clang-12/lld-12 + make; host SDL2/mbedtls).

## Third hang on console (exception 10 / SIGBUS in "UI: main loop", while fetching apps.json)

- Stack of every thread: 4 MB (`kThreadStackBytes` in `threads.hpp`); 512 KB was too small.
- Covers: a single thread (formerly 3). `HttpFetch` is serialised with a global mutex (catalog, portal,
  covers, self-update); the download engine keeps its parallel connections, like the plugin.
- Splash icon: read from `assets/images/icon0.png` (copy in the pkg), then `/app0/sce_sys/icon0.png` and,
  once out of the sandbox, `/user/appmeta/PKGI13337/icon0.png`; size and decode/texture errors are logged.
- libkernel crash handler: the log fd is opened (`sceKernelOpen`) as soon as the file works and stays
  open; the handler only does `sceKernelWrite` + `fsync` and reports the result to klog. As this hook's
  context layout is unknown, it dumps its first 64 qwords and lists those that look like code as offsets
  from `&LogFmt` (address in the ELF = LogFmt from `nm` + offset). The thread is named from an own table
  (`RegisterCurrentThread`; main included): "unregistered" = an SDL/curl thread.
- Fourth hang (SIGSEGV in main before the first frame): the first catalog load runs on the main thread
  during the splash (`SplashLoadCatalog` → `LoadCatalogSync`, the splash is redrawn before every
  request), before the UI, the cover thread and the task worker exist; the UI starts on the lists. A
  reload from Settings still runs on a joinable thread. The first 8 steps of the loop and of `Render`
  leave a `trace[n]` line in the log.
- Fifth hang (dies on the first request, no crash line): the toolchain's `MSG_NOSIGNAL` is Linux's value
  (0x4000), not FreeBSD's, so a SIGPIPE (server closing) kills the process without any handler. Now:
  `signal(SIGPIPE, SIG_IGN)` at start, `SO_NOSIGPIPE` (0x0800) on every curl socket, and `HttpFetch` with
  the options of the plugin's `http.cpp` (no `CURLOPT_NOSIGNAL`, no progress callback). The first 4
  requests log every step, and the first portal request is preceded once by one without custom headers
  (User-Agent only) to tell a header problem apart. `curl_global_init` is kept: the plugin calls it too
  (`download.cpp`, with `call_once`).
- Sixth hang (the UI stops at the header's first `m_font.Draw`): text no longer uses SceFreeType. The
  toolchain's `proto-include.h` declares `FT_FaceRec`/`FT_GlyphSlotRec` by hand, and reading metrics and
  bitmaps with that layout gave garbage. `stb_truetype` (from `include/stb`) is used on the fonts already
  in memory: same scale as `FT_Set_Pixel_Sizes` (em = size px), same glyph cache and the same fallback
  font. The FREETYPE_OL module is no longer loaded and `-lSceFreeType` no longer linked. The first 12
  glyphs are traced in the log.
- Seventh crash (SIGSEGV in musl's `alloc_rev`, heap corruption): musl only locks malloc/free, the
  open-file list and `__lock` users when `libc.threads_minus_1 != 0`, and only musl's own
  `pthread_create` raises it. With libkernel threads it stays 0 (nothing in the eboot writes it), so
  malloc ran unlocked from the UI, cover, task, curl and SDL threads. Fix: `src/libc_locks.cpp` +
  `--wrap` in the Makefile for malloc/free/calloc/realloc/posix_memalign, fopen/fdopen/fclose/fflush and
  `__cxa_atexit` (recursive spinlocks; every caller, including libc++/SDL/curl, goes through them, checked
  with objdump). `localtime_r`/`strftime` in `LogFmt` run under the log mutex (musl's tz state is also
  unlocked). The hostsmoke run is clean under ASan+UBSan and TSan
  (`SANITIZE="-fsanitize=address,undefined" tests/hostsmoke/run.sh`, or `-fsanitize=thread`).
- Crash handler: in this hook the FreeBSD mcontext starts at ctx[8] (trapno [24], addr [25], err [27],
  rip [28], rsp [31]); it prints rip as ELF address (`__text_start` is 0 in the ELF) and offset from
  LogFmt, plus the eboot code pointers found on the stack.
- Eighth hang (everything stops when the 8 download connections start; no crash line, no watchdog line):
  the first `libc_locks.cpp` spun with `scePthreadYield`, which never lets a lower-priority holder run on
  the same core, so the heap lock could stay taken forever and every thread (log and watchdog included)
  froze behind it. The locks are now libkernel `pthread_mutex` (sleeping; zero initialiser, initialised
  lazily by libkernel with its own allocator) with recursion counted on top. The UI watchdog writes to klog
  first with no locks or malloc, naming the holders of the heap and file locks. The thread-name table frees
  its slots when a thread ends. `WorkerMain` logs init/options/first piece/end per connection, and the
  buffer allocation logs free flexible memory.
- Covers: 4 worker threads; `HttpFetch` allows 4 requests at once (counting slot, polled) instead of the
  global mutex; decode/scale stays one at a time. When the lists arrive the next page's covers are queued
  before the first frame (the queue is LIFO, so the visible rows still load first).
- Launch screen: the system shows `sce_sys/pic1.dds` (pic1 is the splash, pic0 the home-screen
  background = `assets/images/background.png`). Plain DXT1 bands visibly on the dark gradient, so both
  `.dds` are built with `tools/dither_dds.py`: Floyd-Steinberg down to RGB565, ImageMagick DXT1
  (cluster fit, no mipmaps), header of the previous system-accepted file kept. The `.png` files stay in
  the pkg too.

## Speed, input and UI polish round

- Download speed: every thread logs its CPU mask and priority at start (main's too, plus `sceKernelGetCpumode`);
  a thread whose mask is a single core or differs from main's gets main's mask (0x3F if main's is a
  single core), and all but "cover"/"ui watchdog" get main's priority (`scePthreadSetaffinity` is declared
  without arguments in the toolchain header, so it is called through a typed pointer). The heap lock counts
  how often it was already taken; each download ends with a "Download stats" line (MB, s, MB/s, heap lock
  taken/waited). CPU time isn't logged: libkernel exposes no per-process CPU counter here. The PS4 theme's
  waves redraw at 10 fps while downloading (25 fps otherwise); classic redraws every 250 ms and sleeps.
- Speeds are shown only in MB/s.
- D-pad: the PS4 SDL port sends a button and a hat event for the same press; once a d-pad button event is
  seen, hat events are ignored, and the same direction within 40 ms is dropped. hostsmoke pushes both
  events like the console.
- Covers: downloaded bytes are cached by URL (LRU, 300 images / 64 MB), so another size (list → details)
  is decoded without the network; while it is scaled the size already loaded is drawn stretched. A result
  for a key that already has a texture is dropped (no leak when a request was dropped and asked again).
- Spinner (`DrawSpinner`): 270° arc fading to its tail, 30 pre-rendered rotation frames per size (pixels,
  no `SDL_RenderCopyEx`), one turn per second. On the splash during the catalog load (the loader is a
  joinable thread again and the splash is redrawn at ~30 fps), on the loading screen and on pending large
  covers; while one is on screen the UI redraws at ~30 fps.
- UI polish (all texts in English, no jargon outside Settings › Advanced and the log):
  - progress line "Downloading 45% • 85.2 MB/s • 2 min left" / "Installing 30%" in the mini status and the
    downloads screen; results "Ready to play" (games), "Updated", "Installed"; installer errors in plain
    words with the code, details in the log.
  - row badges: Installed, Update available (installed game with a needed update), Downloading NN% with a
    mini bar, Installing NN%, In queue.
  - game view (Updates/DLCs → a game): a big "Install everything needed" button on top, focused first:
    the game if it isn't installed (latest version in an allowed region), its needed updates and all its
    DLCs, minus what's already queued. Square keeps "needed updates only" / "all DLCs". Shown only when it
    adds something beyond the single row.
  - downloads screen: card with cover, big bar, the progress line and "x of y", then "Up next" and
    "Finished".
  - toast "Added to downloads: …"; confirmations only where something is lost or for batches.
  - 160 ms fade-in on screen changes, skipped while a task runs.
  - Settings: everyday rows first; "Advanced settings" (hidden by default) reveals direct download,
    partial-file handling, install method, portal, web lists and app updates.
  - first-run help (`APPLICATION.welcomeShown`, V2 only), closed with X or Circle, never shown again.
  - default `deleteAfter` is now true when config.json doesn't set it (frees the space once installed).
- hostsmoke captures the splash with the spinner (`00_splash_spinner`), the welcome screen, the game view
  with the main button and the advanced settings in the three themes.

## Heap and anti-aliasing (after the 10.6 MB/s download with 2.2 M heap lock takes)

- Heap, second try: the system allocator (`libSceLibcInternal`) removed the contention but its memory is
  slow for the CPU in this process (console: an opaque 1080p copy took 39 ms ≈ 200 MB/s, downloads fell
  below 1 MB/s), probably uncached/GPU-type mappings; the 1.x PRX used it inside Unity's process, which sets
  it up differently. It is now only a debug option (`heap=system` in download_options.txt, switched after
  SDL's video exists; its blocks carry a 32-byte header with their own magic).
- Default heap: musl (normal memory) with a per-thread cache in front (`TcacheInit()`, first thing in
  `main`). Blocks up to 64 KB use 44 size classes (16..128 by 16, then 4 steps per power of two); each
  thread keeps up to ~64 KB per class in a free list (pthread key, flushed to the global pools when the
  thread ends) and refills/flushes in batches from per-class global pools (one mutex each, ~2 MB cap per
  class, the rest goes back to musl); only batch refills and blocks above 64 KB take musl's lock. The word
  at p-8 tells free where a block came from: the cache's magic + class, the system allocator's magic, or
  anything else = a plain musl block (musl's chunk size is always there, also for mmapped chunks).
  Host benchmark (`tests/heaptest`, 8 threads, random sizes up to 4 KB): 2.1 M malloc+free/s behind the
  lock vs 33 M/s with the cache. The heap test can't run under TSan/ASan (their allocators have no
  readable word before each block, which the tagging relies on; musl always has one).
- The static layer is created in the window surface's pixel format (host: RGB888 vs the ARGB8888 used
  before), so the per-frame copy is a row memcpy instead of a per-pixel conversion; the format is logged.
- The download stats line says whether the download finished, failed or was cancelled, and adds cache
  refills from musl and pool lock waits.
- Every allocation is counted by thread name and size bucket; each download logs "Allocations during the
  download" next to the speed line. `tests/heaptest/run.sh` (part of `run_tests.sh`) checks the switch with
  blocks made before it, realloc across it, aligned blocks and 8 threads at once; glibc stands in for musl
  and a canary-checked allocator for the system one, so a block freed by the wrong allocator aborts.
- Anti-aliased drawing: the PlayStation symbols (✕ ◯ ▢ △) are signed-distance shapes rasterised once per
  size into white alpha textures and tinted (classic: on an anti-aliased dark disc); rounded rectangles
  (fill and outline) use anti-aliased corner textures instead of per-row rectangles; the spinner is 4x4
  supersampled. `FULLRES=1 tests/hostsmoke/run.sh` keeps 1920x1080 screenshots to inspect edges.

## Drawing speed (software renderer)

- SDL2 on PS4 only has the software renderer, and its present (`PS4_UpdateWindowFramebuffer`, read in
  the binary) clears the whole 1080p video buffer, copies the window surface into it and waits for the
  flip: ~16 MB of memory traffic per frame before anything is drawn. A GPU backend (Piglet/GLES2) was not
  chosen for now: it means precompiled shaders and a second drawing path for everything, with no console
  to test on; the software path was made cheaper instead.
- Static layer: background, list/card panels and (PS4/PS5) the idle row frames of the browse list are
  composed into one target texture and copied opaque each frame; it is rebuilt only when its key (theme,
  screen, visible rows, wave offset, background textures) changes. Falls back to drawing everything if
  render targets fail. The focus frame is drawn over the baked frame of the selected row.
- PS4 waves only drift when idle (no input for 1.5 s, nothing animating, no dialog), at 15 fps (10 while
  downloading); during navigation the layer is reused as is.
- Covers without transparent pixels are drawn with `SDL_BLENDMODE_NONE`.
- The UI thread runs 100 priority steps above the workers (700 → 600), so the download connections can't
  starve it; every other thread keeps 700.
- `Render:` log line every 10 s: frames, layer rebuilds and per-frame ms of layer, copy, content and
  present, to see on the console where the time goes.

## Download diagnostics and PS4 background (console: 8.6 MB/s, no heap contention left)

- Every 5 s the writer logs, per connection: MB/s, write-callback calls and average bytes per call, % of
  the time inside `curl_easy_perform` and % waiting for a free piece buffer; and for itself: MB written,
  MB/s while writing (ms per MB of `pwrite`), % idle waiting for the next piece, free buffers left.
- 1 in 1000 malloc/calloc/realloc calls from "download connection" threads records its return address;
  the download stats print the 5 most frequent as ELF addresses (`__text_start` is 0 in the ELF).
- download_options.txt diagnostics: `http_test=1` (https:// → http:// for the download, to measure TLS),
  `ui_idle=1` (about 1 UI frame per second while downloading and untouched), `dl_prio=N` / `ui_prio=N`
  (thread priorities, 256..767). `curl_buffer_kb` now defaults to 512 (curl's maximum, as in the good
  tests); `0` gives curl's 16 KB. The options file is read line by line (a non-numeric value no longer
  stops the parsing).
- PS4 background: the wave texture is pre-blended once with the panel colour and with the row-frame colour
  (all in the window's pixel format, BGR888 on the console); each frame copies the plain waves to the whole
  screen and the pre-blended variants into the panel, card and browse row rectangles, all scrolled by the
  wave offset, so no layer is rebuilt when the waves move and nothing is alpha-blended for the background.
  PS5 and classic keep the static layer (it is only rebuilt when the screen or the list changes). The
  backgrounds are created in the window format too.

## Memory speed check (console: 1.3 MB/s per connection, writer 18-20 MB/s, copy 12 ms)

- `src/membench.cpp` runs once after SDL's video: write / read-sum / memcpy MB/s of 4 MB buffers in .bss,
  malloc, a thread stack (2x128 KB), anonymous mmap and direct memory (WB_ONION), and AES-128-GCM decrypt
  MB/s in .bss, malloc and direct memory.
- If malloc memory reads at less than half the .bss speed and direct memory is clearly faster, blocks
  above 64 KB (piece buffers, curl buffers, textures) come from direct memory (64 KB granularity, header
  with a magic word so free/realloc route them back). `big_heap=direct|musl` in download_options.txt forces
  either; the log says which is used and why.
- Per connection the stats now include the number of new connections (each one a TLS handshake on https)
  and their average connect+handshake time: the most frequent malloc caller in the connections was
  PolarSSL's `mpi_grow` (bignum, i.e. handshakes), so connection reuse is in question.
- Log lines can be 4 KB (the per-connection line was cut at 1 KB).
- PS4 waves follow a monotonic clock (no jump when switching tabs, no idle delay); pending thumbnails show
  the spinner too.

## PolarSSL at -O2 (the real download bottleneck)

- `http_test=1` gave ~25 MB/s per connection on the console against 1.3 MB/s over HTTPS, with 2.5-3 s
  TLS handshakes and AES-128-GCM at 24 MB/s in the start-up benchmark, while memory itself is fast (all
  buffers 4-5 GB/s). The toolchain's `libpolarssl.a` (and `libcurl.a`) were compiled at **-O0** (every
  variable spilled to the stack; AES-NI and PCLMUL are compiled in and detected).
- `tools/build_polarssl_o2.sh` downloads PolarSSL 1.3.9 (sha256-checked; the toolchain's headers are the
  same except an IPv6 guard in config.h), rebuilds the computational objects (AES/GCM/bignum/RSA/ECP/
  SHA/cipher/ssl/x509...) at -O2 with the toolchain's clang flags and keeps the toolchain's platform objects
  (net, timing, entropy_poll, threading, platform...). The exported symbols are identical.
  `lib/libpolarssl-o2.a` is linked instead of `-lpolarssl`; build.sh builds it if missing. Host proxy:
  GCM 114 → 291 MB/s from -O0 to -O2 with AES-NI. libcurl is still -O0 (rebuild it if the per-callback cost
  shows up next).
- Logged: AES-NI / PCLMULQDQ support at start-up, and the negotiated TLS version and ciphersuite once per
  download.
- `SDL_GetTicks` barely advances on the PS4 port (spinners and waves looked frozen, waves moved only on tab
  changes): spinner frames and the wave offset use the monotonic clock (`NowMs`); a start-up line compares
  both clocks.

## clock_gettime ids (the per-record latency)

- The toolchain's headers are musl's (Linux clock ids) but `clock_gettime` is libkernel's (FreeBSD ids):
  `CLOCK_MONOTONIC` (1) was FreeBSD's `CLOCK_VIRTUAL`, the process's user CPU time. Our `NowMs` and
  libcurl's `Curl_now` saw time stand still while waiting (console: SDL_Delay(100) measured 0 ms), so
  curl's wait/backoff and timeouts misbehaved on every TLS record. `src/clock_fix.cpp` + `--wrap=clock_gettime`
  maps the Linux ids to FreeBSD's (MONOTONIC→4, PROCESS_CPUTIME→15, THREAD_CPUTIME→14, coarse→fast,
  BOOTTIME→UPTIME). The start-up clock check compares the wrapped monotonic clock, SDL_GetTicks,
  sceKernelGetProcessTime and the old CLOCK_VIRTUAL over SDL_Delay(100). (The earlier "SDL_GetTicks is
  frozen" note was wrong: it was our monotonic clock.)
- Per connection the 5 s stats add the time in `select` (curl's waits), `read` (PolarSSL's net_recv, with
  average bytes per call) and `ssl_read`, via `--wrap` (`src/net_trace.cpp`, only for threads that register).
- The TLS version/ciphersuite line is logged from the first write callback (after the transfer, curl has
  parked the connection and CURLINFO_TLS_SSL_PTR returns nothing).

## Window-bound connections, head-of-line rescue, left stick

- Console with the clock fixed: ~4.5 MB/s per connection, 78% of the time in `select`, i.e. bound by the
  TCP window (~256 KB at ~55 ms RTT), not CPU. The tuner's steps now go up to 24 connections and 4 MB
  receive buffers (profiles saved with the old top steps get the new ones); `connections=` accepts up to 24.
  The effective SO_RCVBUF is logged before connect (default, requested, result) and after connect.
  `rcvbuf_kb=0` leaves it unset, which is the only way FreeBSD auto-tunes the receive window.
- With 16 connections the download was bursty: the writer sat idle (76%) waiting for one slow in-order piece
  while every buffer held later pieces. Now: piece buffers = 2 x connections (at least connections + 4),
  bounded by free flexible memory minus 64 MB; and a connection that can't start a new piece (no free
  buffer, or none left) splits the slowest unfinished range of the earliest piece the writer still needs:
  it takes the second half (64 KB aligned, at least 1 MB left, up to 8 shares per piece) and the slow
  connection stops at the split point (its write callback ends the transfer there). The piece is ready when
  all its shares are. `tests/dltest/run.sh` (in `run_tests.sh`) runs the real engine against a local range
  server whose every 4th piece trickles and checks the file byte for byte (48 MB, 8 connections, rescues
  logged in the stats line).
- Left stick = d-pad: engages past 50% travel, releases under 30%, only the dominant axis counts (changing
  direction needs the other axis clearly dominant), holding repeats like the d-pad; other axes (right
  stick, triggers) are ignored. hostsmoke pushes stick noise + one push + right-stick motion and expects
  exactly one row of movement.

## Writer and read path (console: ~65 MB/s, writer at ~70 MB/s with 0% idle)

- Writer: while a download runs the task worker (the writer) goes to priority 600 (`writer_prio`, 0 =
  leave it), above the 16 connection threads; runs of consecutive finished pieces are written with one
  `pwritev` of up to `write_mb` MB (default 16, straight from the piece buffers, partial writes continued);
  a "Writer syscalls" line gives count, avg/min/max ms and MB per call every 5 s.
- Read path: PolarSSL reads each TLS record with two small `read()`s (header, then body: ~1.9 KB on
  average, one `select` + read per ~4 KB record), so CURLOPT_BUFFERSIZE had no effect. The connection
  threads' socket reads now go through a 64 KB read-ahead (`net_trace.cpp`): one `read()` fills it,
  PolarSSL's reads are served from it, and `select` reports the socket readable at once while it holds
  bytes (no syscall). `close` drops it. `read_ahead=0` turns it off. `tests/nettrace/run.sh` checks it with
  TLS-like records over a socketpair (3000 records: ~200 reads instead of ~6000, every byte in order, no
  stall). The effective SO_RCVBUF is logged before and after connect.

## Selection speed and the details page

- Moving the selection: the big card cover is no longer requested while the d-pad moves (each request
  was a decode + scale on a worker competing with drawing); whatever size of that cover is already
  loaded is stretched in, and the right size is asked for once the selection has rested 150 ms (a frame
  is scheduled for that moment). The enlarged selected thumbnail (PS4/PS5) reuses the normal thumbnail
  instead of asking for a second size per selection. With the d-pad held (auto-repeat) the focus frame
  snaps instead of easing, so repeats don't queue animation frames; the easing is also faster (0.5).
  Decoding was already off the UI thread (cover workers); textures are made on the UI thread from
  surfaces that are already scaled.
- Details page, store style in all three themes: big cover, title, "Game/Update/Add-on (DLC) • Europe",
  status badges (Installed, Update available, Needed/…, In queue, Downloaded), one main button
  (Download & install / Update / Install anyway / Installed / In download queue / Downloading NN% /
  Installing…; disabled ones explain themselves in a toast when X is pressed), then plain facts (size,
  version, version on the console, release date). Square toggles "Advanced info": title ID, type, region
  code, version, min FW (+ package tag), release, the update check's reasoning, file name and URL.
  Screenshots: `tests/hostsmoke/out/{classic,ps4,ps5}_03_details_game.png`, `_03b_details_advanced.png`,
  `_06_details_update.png`.

## Focus tween, background overdraw, details progress, self-update without URL

- Focus frame: a time-based ease-out of 80 ms from where it is to the new row (it lands on time at any
  frame rate; with the d-pad held it jumps). Animated frames are capped at ~60 fps.
- Present (~18 ms on the console) can't be cut with dirty rectangles: SDL's PS4 `UpdateWindowFramebuffer`
  clears the whole video buffer and copies only the first rectangle, so a partial update would blank the
  rest. What remains is cutting our own copies: the PS4 background now copies every pixel once (panel,
  card and row rectangles from their pre-blended variants, the rest band by band from the plain waves)
  instead of the full screen plus the rectangles on top (host: 1.8 → 1.2 ms).
- Pending covers drawn at another size than requested no longer show a spinner forever when the
  requested size failed (Failed() is checked on the size actually asked for).
- Render log line counts frames that were animating and frames with a spinner.
- Details page: when the entry is downloading or installing, a progress bar and the live progress line
  ("Downloading 45% • 61 MB/s • 2 min left") appear under the main button; ui_idle no longer slows the
  Details and Downloads screens.
- Self-update on with an empty or unusable `updateUrl`: nothing happens and nothing is shown at start;
  "Check for app update now" is hidden in Settings until a URL is set.
- The "Socket receive buffer after connect" line takes the socket from the read-ahead (curl's
  CURLINFO_ACTIVESOCKET returns nothing mid-transfer). Console: requested 1 MB → 512 KB effective
  (FreeBSD's cap).

## Own VideoOut present; 512 KB receive buffers

- Console: no SO_RCVBUF (FreeBSD auto-tuning) stayed at ~66 KB → 27 MB/s; 512 KB is the effective maximum
  (1 MB requested gives 512 KB). The receive buffer steps are now 512/1024/2048/4096 KB and 512 KB is the
  default (`rcvbuf_kb=0` still leaves it to the system).
- SDL's PS4 present cleared the whole framebuffer, copied the window surface and waited for the flip
  (~18 ms per frame on the console). `src/display.cpp` now opens VideoOut itself before SDL_Init (SDL is
  then initialised for the joystick only: its PS4 joystick driver sets up the user service on its own):
  three linear 1920x1080 A8B8G8R8 framebuffers in WC_GARLIC direct memory (as SDL's port does), the UI
  draws into a cached SDL surface in the same pixel format (BGR888 = XBGR8888), and each present is one
  memcpy into the next buffer plus `sceVideoOutSubmitFlip` without waiting; it only waits for a flip event
  when two flips are still pending. Drawing straight into the framebuffers was not done: they are
  write-combined, and every alpha blend reads the destination, which is very slow from WC memory.
  If any VideoOut step fails, or download_options.txt has `video=sdl`, SDL's video and window are used as
  before. The log has the output resolution and flip/wait counts.
- 1280x720: VideoOut buffers are registered with an explicit width/height, so 720p buffers can be tried,
  but whether this VideoOut scales them to the 1080p output is unverified, and the whole UI layout is in
  1080p coordinates (it would have to be scaled).
- GPU (Piglet / GLES2, not done): feasible in principle (libScePigletv2VSH loaded with
  sceKernelLoadStartModule, precompiled shader binaries), but it means a second drawing backend for
  rectangles, textured quads, glyphs and covers, plus GPU memory/context setup with no debugger: about
  1-2 weeks with the software path kept as fallback. (Done later as an option: "GPU renderer" below.)

## struct stat ABI, stick polling, progress smoothing

- The toolchain's `<sys/stat.h>` is musl's (Linux layout) but the kernel fills FreeBSD's struct stat:
  `st_size` read another field (a 7.95 GB package was registered with BGFT as 15,532,736 bytes →
  0x80990061) and `st_mode` too. Sizes now come from `lseek` (`FileSize`, `FdSize`: installer package_size,
  task checks, "already downloaded", the .resume base); file/dir tests use `sceKernelStat` with the FreeBSD
  amd64 layout (120 bytes, static_assert); the read-ahead detects sockets with `getsockopt(SO_TYPE)`. A
  start-up line compares lseek, FreeBSD stat and musl stat sizes of the log file. Audited: `struct statfs`
  in the toolchain is FreeBSD's (only `f_fsid` is 4 bytes short, which shifts the fs type name: cosmetic);
  `timespec` matches; `readdir` works. With sizes right, a finished .pkg in the download folder is found
  and installed without downloading again (the details button says "Install (already downloaded)").
- Left stick: polled with SDL_JoystickGetAxis every frame (the release event could be missing on the
  console, leaving a direction stuck and repeating); centre calibrated from the first reading, logged with
  the first raw values; background joystick events allowed (no focused SDL window with our own VideoOut).
  hostsmoke uses an SDL virtual joystick: a short push moves exactly one row.
- Progress = bytes received, updated live by the connections (not when the writer loops); speed is an
  exponential average with a ~2 s time constant over 250 ms samples; the "time left" text only grows after
  3 s (or a >30% speed drop) and only changes minute bucket 10 s past the boundary.
- During downloads a "1s:" line gives MB received in that second, connections that received anything,
  writer busy ms, free buffers and rescues.

## BGFT 0x80990061, pad read directly, i18n groundwork

- BGFT RegisterTaskByStorageEx answered 0x80990061 for a 7.95 GB game with the right size. On that code it
  is retried with the package hard-linked as `/user/data/pkg/<CONTENT_ID>.pkg` (no spaces/brackets) and
  the local default icon, then also with package_type "PS4GD"; if BGFT still refuses, AppInstUtil
  (`sceAppInstUtilAppInstallPkg`) is tried. The link is removed when the install ends.
- Left stick: read from libScePad (`scePadGetHandle` + `scePadReadState`, 0..255 centred at 128) because
  SDL's axis value could stay at the last pushed position; SDL's value only if the pad can't be read.
  For 2 s after a push every poll is logged (100 ms rate).
- i18n (in progress): `src/i18n.cpp` (T/TF/TN, CLDR plural categories, system language via
  sceSystemServiceParamGetInt, `APPLICATION.language` + Settings › Language), strings wrapped in the UI,
  tasks, installer, portal and catalog; `tools/i18n_extract.py` writes `assets/lang/en.json` (280 keys) and
  checks translations; the font takes an extra CJK face. Translations and CJK font subsets not done yet.
- Install, second try: the package path was "[CUSA25359] Farming Simulator 22.pkg"; the console's
  installers take the path as a URL, and brackets/spaces are the likely reason BGFT kept answering
  0x80990061 (the v1 PRX passed the same struct, byte for byte). Before installing, the task renames the
  package to "<CONTENT_ID>.pkg" in the same folder (rename, same filesystem; the hard link had failed) and
  renames it back if it is kept. AppInstUtil is asynchronous: an install only counts as done at 100%
  progress or when /user/app/<id>/app.pkg (game) or /user/patch/<id>/patch.pkg (update) has the package's
  size (the install percentage shown comes from either); otherwise the task fails as "not confirmed" and
  the package is not deleted (deleteAfter only runs after a confirmed install).

## Game metadata (details page)

The details page (2026-12-18 layout): cover 340 px on the left (related content block under it), on the right
the title, kind/region with the status badges on the same line, genre chips, the main button with up to 4
screenshot thumbnails right of it (Right moves the focus onto them, Left/Right between them, X opens a
full-screen viewer: Left/Right for the others, Circle/X back; the viewer shows the catalog's optional
`screenshots_large[i]` (same order as `screenshots`), else the image at `w=1280` when the URL has `w=480` (store
answers carry both), and falls back to the thumbnail's image if the big one fails; kept in a 3-entry LRU of the
cover cache). A screenshot whose fetch fails (e.g. image.api.playstation.com blocked by the console's DNS) is
hidden, the row closes up (no row when all fail) and that URL is not asked again in the session), the facts in three columns (size, version, released,
publisher, developer when different, age rating badge, players, users' star rating) and the description in all
the room left, the whole width once below the cover when there is no related block (Up/Down scroll it, Triangle
shows it over the whole page with the screenshots): the description, then in dim text the age rating's
descriptors ("PEGI 18: Violence, Language...") and the feature lines (online modes, PS4 Pro Enhanced, VR...).
A description with a `description_source` gets a credit line under it, always visible ("Source: Wikipedia,
CC BY-SA 4.0", translated; required by the licence of the DB's Wikipedia texts); store texts get none. Every
screenshot fetch is logged ("Screenshot: fetching / ready / failed"). Three sources, **first hit wins per field**: catalog entry →
metadata DB → PlayStation Store. Code: `src/metadata.cpp` (pure parts tested by
`tests/metadata_test.cpp`); UI in `ui.cpp` (`DrawDetails`, `DrawChips`, `DrawDescription`).

**Age rating badge**: the rating is drawn as a coloured badge with white text (details page: in the facts
column in place of the text value; full-description view: at the right end of the title line; list rows:
left of the size, compact text "ESRB M", only outside a game's own view and only when it fits in the 300 px
kept free right of the name). Colour by `AgeRatingTone` (metadata.cpp, tested): PEGI 3/7 and ESRB E/E10+
green, PEGI 12/16 and ESRB T orange, PEGI 18 and ESRB M/AO red, ESRB RP and anything unknown grey; other
age-number systems (USK, GRAC...) by their number (<12 green, 12-16 orange, 17+ red), CERO A green, B/C
orange, D/Z red. Rows never fetch: `MetaAgeRating` takes the catalog's `age_rating`, else
`/user/data/FPKGi/meta/ages.txt` ("TITLE_ID<TAB>rating" per line, one small file read when the first row
asks, rewritten when a fetched or cached details page brings a new rating). So a game's row gets its
badge once its details page was opened (or its catalog entry carries the rating).

1. **Catalog** (any content JSON, all fields optional, next to `title_id`, `name`...):
   `content_id` ("EP0114-CUSA05179_00-KFGAME0000000001", used for the store and the DLC installed
   check), `description` (+ `description_source` as in the DB), `genres`, `publisher`, `developer`,
   `screenshots_large` (optional, parallel to `screenshots`: bigger copies for the viewer), `release_date` (YYYY-MM-DD, or ISO date-time),
   `age_rating` ("PEGI 18"), `age_descriptors` (array: "Violence", "In-Game Purchases"), `star_rating`
   (number, average of 5) with `rating_count` (integer), `players` (offline players: "1", "1-4"),
   `features` (array of short lines: "Online play optional", "Co-op (2 players)", "PS4 Pro Enhanced",
   "PS VR required"), `screenshots` (array of image URLs, at most 4 used; keep them small, ~480 px).
   Text fields and lists may be a plain value or an object keyed by
   language code (the codes of `assets/lang`: `en`, `es`, `pt-BR`, `zh-Hans`...); `genres` is an array
   (or "A, B" text). Language pick: exact code, base language (`pt` for `pt-BR`), any `pt-*`, `en`, the
   first entry. HTML is stripped (`<br>`/`<p>`/`<li>` become line breaks, entities decoded), text capped
   at 3000 bytes, at most 4 genres (duplicates dropped). With every field present nothing is fetched.
2. **Metadata DB** (`APPLICATION.metadataUrl` in config.json, default null = off): `GET <base>/<TITLE_ID>.json`,
   the FPKGi-V2-metadata repo served raw (generator: Wikidata facts CC0, Wikipedia descriptions CC BY-SA 4.0, store
   star ratings/features). Schema (2026-12-18):
   ```json
   {"title_id": "CUSA25359", "content_id": "EP4399-CUSA25359_00-FARMINGSIMULAT22", "updated": "2026-12-18",
    "wikidata": "Q106764192",
    "genres": {"en": [..], "es": [..], "pt": [..], "pt-BR": [..]}, "publisher": "Giants Software",
    "developer": "Giants Software", "release_date": "2021-11-22", "age_rating": "PEGI 3",
    "age_descriptors": {"en": [..]}, "star_rating": 4.1, "rating_count": 2310, "players": "1",
    "features": {"en": ["Online play optional"]},
    "description": {"en": "..", "es": ".."},
    "description_source": {"en": {"source": "Wikipedia", "title": "..", "url": "https://en.wikipedia.org/wiki/..",
                                  "revision": 1381496188, "license": "CC BY-SA 4.0", "license_url": ".."}}}
   ```
   `features` are English only; `screenshots` are no longer published (the catalog/portal may still send them).
   Languages: `pt` serves Portuguese, `pt-BR` only where it differs; pt-PT → `pt`, pt-BR → `pt-BR` → `pt`, then
   English (`PickLanguageKey`). The credit is taken from `description_source` under the same key the description
   was picked from, and travels with the text through the merge and the cache (a cached part keeps it as a plain
   object). `wikidata` is not used. `content_id` is also used for the store lookup. Example (host tests):
   `tests/metadata/CUSA25359.json`. 404/410 = none.
3. **PlayStation Store** (Settings › "Fetch info from PlayStation Store", `APPLICATION.storeMetadata`,
   default on). Endpoint checked on 2026-12-17 from the PC: the store web site's GraphQL persisted query,
   public, no login:
   `GET https://web.np.playstation.com/api/graphql/v1/op?operationName=metGetProductById&variables={"productId":"<CONTENT_ID>"}&extensions={"persistedQuery":{"version":1,"sha256Hash":"a128042177bd93dd831164103d53b73ef790d56f51dae647064cb8f9d9fc9d1a"}}`
   with headers `content-type: application/json` (without it: CSRF refusal) and
   `x-psn-store-locale-override: <locale>`. Answer: `data.productRetrieve` with `descriptions[type=LONG]`,
   `combinedLocalizedGenres[].value`, `publisherName`, `releaseDate` (local midnight in UTC, rounded to the
   day), `contentRating.description` ("PEGI 18", "ESRB Mature"); `productRetrieve: null` + errors =
   not sold there. Also from that answer: `contentRating.descriptors[]/interactiveElements[].description`
   (localized descriptors), `compatibilityNotices` type NO_OF_PLAYERS (players), the localized
   `descriptions[type=COMPATIBILITY_NOTICE]` lines (features: "PS Plus required for online play",
   "Supports up to 12 online players with PS Plus", "Online play optional", "PS4 Pro Enhanced",
   "DUALSHOCK 4 vibration", "Remote Play supported"...; VR lines come the same way when the store lists
   them, not checked with a VR title), `media[role=SCREENSHOT]` (URLs; `?w=480` gives a 480x270 JPEG,
   ~35 KB instead of ~1 MB). No co-op field exists in the answer. Star rating: a second whitelisted
   query, `operationName=wcaProductStarRatingRetrive`, hash
   799fa113378f699281e0eda3154c54e03d763f6a98ad9a1378d58b1c2cb76cec (taken from the store page's own
   requests), `starRating.averageRating` / `totalRatingsCount`; only asked once the product was found.
   Arbitrary queries are refused ("Query not whitelisted"). Verified: EP0114-CUSA05179_00-KFGAME0000000001 (es-es, en-gb, en-se),
   EP9000-CUSA00556_00-THELASTOFUS00000 (es-es, fr-fr, de-de...), UP9000-CUSA00552_00-THELASTOFUS00000 and
   UP0115-CUSA02134_00-KFGAME0000000001 (en-us). EP4399-CUSA25359_00-FARMINGSIMULAT22 (the PS4 FS22) is
   **not** in the store any more (only the PS5 EP4399-PPSA02385_00-7246956082621505): a delisted content
   id simply gives nothing. The legacy chihiro API (`store/api/chihiro/...`) answers 404, and the
   product page HTML has no data for these ids. The persisted query hash may change when Sony redeploys
   the site: then every lookup fails ("unexpected answer" in the log) and only 1 and 2 work.
   - Locale = region of the content id + UI language: EP → es-es, fr-fr, de-de, it-it, pt-pt, nl-nl,
     pl-pl, ru-ru, tr-tr or en-gb, then en-gb, en-se (some EU products are not sold in the UK store); UP →
     en-us, es-mx, fr-ca, pt-br, then en-us, en-ca; JP → ja-jp; HP → en-hk, zh-hant-hk, zh-hans-hk,
     ko-kr, then en-hk, en-sg. At most 3 requests.
   - Content id: catalog `content_id`, DB `content_id`, the installed `/user/app/<id>/app.pkg` (also
     /mnt/ext0), a content id in the package URL, else the first 128 bytes of the package
     (`Range: bytes=0-127`, one small request; a server ignoring Range is cut at 64 KB).
   - Not looked up: content ids whose 16-character label is all zeros (`ContentIdLabelZero`: homebrew
     placeholders such as `UP0001-CUSA12345_00-0000000000000000`, never in the store). After one store request
     without any HTTP answer (connect/DNS/TLS failure, timeout) no more store lookups that session (one WARN
     line); those pages are not cached, so the next session asks again.
   - Not on the console yet: the TLS handshake with web.np.playstation.com (ECDHE-RSA/ECDSA AES-GCM,
     TLS 1.2; PolarSSL 1.3.9 has them).
- **When**: only when a details page opens (and again if the language or the setting changes there),
  one background thread ("metadata") with a queue of at most 4 pages (newest first); never for the list.
  DLC and themes don't fetch (catalog fields only).
- **Cache**: `/user/data/FPKGi/meta/<TITLE_ID>.<lang>.json` with `version` (3 since the DB credit and
  developer: other versions are fetched again), `fetched` (epoch s), `content_id`,
  `db_url`, `store_asked`, `db` and `ps_store` parts (catalog field names). Valid 30 days when something
  was found, 1 day when not (negative cache); a different `metadataUrl`, or the store switched on after
  a fetch without it, fetches again. Network failures (no answer) are not cached.
- **CJK**: the NotoSans{JP,KR,SC,TC}-UI subsets now also hold each language's common characters (kana +
  JIS X 0208 level 1, KS X 1001 Hangul, GB2312 level 1, Big5 frequent) so store/catalog descriptions
  render: 3.2 MB for the four instead of 0.24 MB (only the active language's is loaded).
- The star glyph (U+2605) was added to `DejaVuSans-Glyphs.ttf` (rebuilt from the system DejaVuSans with
  fontTools: the old glyphs + ★☆, no hinting tables).

## Installed DLCs, refresh after an install, faster install confirmation

- DLC installed = `/user/addcont/<TITLE_ID>/<LABEL>/ac.pkg` (or under /mnt/ext0) exists and isn't empty;
  LABEL = last 16 characters of the DLC's content id: catalog `content_id`, else a content id in the name
  or URL, else the header of the package if it is already downloaded (never downloaded for this). Per
  title one check per DLC label of the catalog (stat, not readdir: musl's readdir on the console isn't
  proven against the kernel's dirent layout), cached until the next list load or install. Used like
  games: "Installed" badge in the rows and on the details page, "Installed" (disabled) main action,
  Hide installed applies, "Install everything" / "Install all DLCs" skip installed ones.
  `InstalledDlcLabels` in install_paths.cpp, host test with a scratch addcont tree.
- After every finished install (game, update or DLC) the installed state is re-read (AppExists, appmeta
  APP_VER, DLC labels) and the views rebuilt, so the Updates tab badge/counter and the game view refresh
  at once; again 8 s and 30 s later, in case the console updates appmeta after the package is in place.
- BGFT confirmation: after 100%, the target package is checked every 2.5 s and accepted as soon as it
  is new, at least the downloaded package's size and unchanged on two checks in a row (`ApplyWatch` in
  install_paths.cpp, host-tested); the 20 min limit stays as the upper bound. Before, it waited a fixed
  60 s ("still listed, but patch.pkg is in place"). "Clean up after install" now also runs after such a
  verified install even if the console keeps the finished task listed (it stays in Notifications);
  still only with no other task of ours queued for that title id, never NPXS*.

## Related content (a game's update and DLCs)
- Selection is pure (src/related.cpp, host test tests/related_test.cpp): the update offered is the one the update
  evaluation marks Needed (else Recommended; the newest if several), never one marked Not for your FW, and none
  if an installable one is already queued. DLCs count once per content id (URL when unknown); one listed twice is
  installed / queued if any of its entries is; skipped when installed, queued or above the console's FW.
- Queueing a game (list or details, also after the "Firmware too low" / "Already installed" questions) goes through
  `Ui::QueueGame`: no dialog when nothing is related; otherwise [Game + update + all DLC] [Game + update]
  [Choose...] [Only the game] (only the ones that apply), each with its total size. Circle queues nothing.
  Queue order: game, update, DLCs. Choose... is a checklist (all ticked) with a running total and an
  "Add to queue" row; the confirm dialog got a list mode and a checklist mode (`Confirm::options` / `checks`).
- Details page of a base item with an update or DLC in the list: block under the cover (update status, "N DLCs
  available, M installed", buttons Add update / Add N DLCs / Choose...). Left moves the focus into it, Up/Down
  between its buttons, Right back to the main button; Up/Down on the main button still scroll the description,
  which then always stays in the right column. An installed game (main button disabled) opens with the focus on
  the first related button. The buttons queue only the related items (not the game).

## GPU renderer (Piglet / OpenGL ES 2), on by default

- Switch: config.json `PREFERENCES.APPLICATION.renderer` `"gpu"` (default since 2026-12-17) |
  `"cpu"`, Settings > Advanced settings > Renderer. Boot guard: a marker
  (`/user/data/FPKGi/gpu_start.txt`) is written before Piglet starts and removed after 10 s of GPU
  frames or a clean exit; if a start finds it, that session uses the CPU and says so (toast).
- Console numbers (PS4 theme, browse): GPU 0.6 ms content + 0.2 ms present per frame vs ~29 ms on the
  CPU path. "gde" changes the process budget: 768 MB direct memory (4608 with "gd"), 255 MB flexible.
  Read once at start: Piglet can be configured only once per process and owns the display, so a
  change applies at the next start. The CPU path (own VideoOut, SDL software renderer) is untouched
  and stays the default.
- Retail Piglet (`/system/common/lib/libScePigletv2VSH.sprx`) has no GLSL compiler: runtime
  compiling needs a devkit Piglet + libSceShaccVSH pair and binary patches (flatz), not an option.
  Shaders are precompiled Piglet blobs (magic `71 bc 91 e8`: GLSL source + compiled code) from
  ioq3-PS4 (GPL-2.0-or-later, compatible with this app's GPL-2.0), in `third_party/ioq3-shaderbin`
  and embedded as `src/gpu_shaders.inc` (`tools/make_gpu_shaders.py`): ioq3's "generic" program
  (MVP * position, texture * vertex colour; `u_VertColor` 1, `u_BaseColor` 0, `u_AlphaTest` 0) does
  everything; a plain blit for the CPU-drawn mode. The blobs of LightningMods' Store/Itemzflow
  (GPL-3) were not used for the licence. The system's WebKit set (libScePrecompiledShaders) is the
  fallback idea if these blobs are ever rejected (texture * opacity; colour via glBlendColor).
- param.sfo CATEGORY is "gde" (build.sh), as in every Piglet title: with "gd", eglGetDisplay
  returns EGL_NO_DISPLAY (seen on the console with M1; also reported by null-store-ps4). It applies
  to every build, whatever the renderer.
- `src/gpu.cpp` (console only): sceKernelLoadStartModule + sceKernelDlsym for every EGL/GL call (the
  eboot never depends on Piglet to start), `scePigletSetConfigurationVSH` (flags 0x8|0x80|0x60 as
  every PS4 port, process order 1; system 16 MB, video 96 MB, flexible 64 MB: the pools come out of the app's
  flexible memory, 416 MB free at that point, which musl's heap needs too; overridable with
  download_options.txt `gpu_sys_mb`, `gpu_video_mb`, `gpu_flex_mb`), EGL 1920x1080 RGBA8888,
  `eglSwapInterval(0)` (1 hangs the first swaps in other ports), no eglTerminate ever. The system
  splash stays up during the set-up (since 2026-12-18; hiding it first, as the samples do, showed ~0.5 s
  of black and a plain frame): a test frame (red checker quad) is drawn, read back and cleared, never
  swapped; the first swap is the app's splash and main.cpp hides the system splash right after it. If
  eglGetDisplay gives no display under the system splash, it is hidden and eglGetDisplay retried once
  (logged). Every step is logged with timings. Any failure: log, release surface/context, the
  session continues on the CPU path (own VideoOut) and the browse screen shows a toast once.
- `src/render.cpp` (console and host): the UI's drawing calls with SDL's signatures (`RRenderCopy`,
  `RCreateTextureFromSurface`, `RRenderFillRect`...). Only the main renderer draws on the GPU; any
  other renderer (the software renderer that composes the classic background into a surface) stays
  on SDL, so the dispatch is by renderer, and a GPU texture is a GL texture behind an SDL_Texture
  pointer (told apart by a magic). Textures <= 128x128 (glyphs, spinner frames, shape masks) go into
  1024x1024 atlas pages (shelves, 1 px transparent border, page reset when empty); page 0 has a
  white block, so solid fills batch with glyphs. Quads are batched as client-side arrays (no VBO,
  like PS4-Store), one glDrawElements per run of the same texture + blend mode. Render targets are
  refused, so the static layer is off and every frame draws everything (the UI's existing fallback).
  Alpha is cleared to 1 each frame and masked off for draws (in case the compositor uses it).
- download_options.txt `gpu_draw=cpu`: GPU present with the UI drawn on the CPU (the M1 path: one
  glTexSubImage2D of the frame per present), to compare.
- Log: "GPU: ..." set-up lines, "GPU frames: ..." every 10 s (draws, quads, flush, swap, uploads,
  texture MB, atlas pages) next to the usual "Render:" line.
- Host: `HOSTSMOKE_GPU=1 tests/hostsmoke/run.sh` draws the same runs through render.cpp on Mesa
  (EGL surfaceless + FBO, `tests/hostsmoke/host_gpu.cpp`), the shaders compiled from the GLSL inside
  the same blobs; screenshots match the CPU ones (only the wave animation phase and blend rounding
  differ).

## Search and filters (browse lists)

- Triangle in the Games / Updates / DLCs / All lists opens "Search & filters" (Settings-style screen, same in the
  three themes): Search (text), Genres (checklist), Minimum rating (Any, 2, 3, 3.5, 4, 4.5 stars), Age rating
  (Any, up to 3 / 7 / 12 / 16), Players / modes (checklist: single player, local multiplayer, online play, co-op,
  PlayStation VR), Clear all filters. X / Right changes or opens, Left steps back or clears that row, Square
  clears everything, Circle / Triangle back. The right column shows "<tab>: N of M" and "N without data".
  Filters apply to every tab at once (Updates / DLCs filter the games' groups by the game's data); the game view
  inside a group is not filtered. Changing a filter puts every list back at the top.
- In the list: the header shows the active filters on one line ("Filters: “fl” • Action • ★ 4+ • Age up to 12 •
  Online play • 2 without data"), the footer "◯ Clear filters"; Circle clears them all (toast), the next Circle
  presses are the usual exit. Empty result: "Nothing matches the search and filters".
- Matching (src/filters.cpp, pure part tested by tests/filters_test.cpp):
  - Text: every word of the query must appear in the shown name or the title id, after folding (lower case,
    Latin-1 / Latin Extended-A accents dropped, Cyrillic lower case, apostrophes removed, other punctuation =
    space): "spider man" finds "Marvel's Spider-Man", "pokemon" finds "Pokémon". CJK is matched as typed.
  - Genres: any of the ticked ones (case- and accent-insensitive). The checklist lists every genre the data knows
    for the titles in the lists, most common first, with the count.
  - Rating: users' average >= the step. Age: the rating's minimum age <= the step: PEGI/USK/... by their number,
    ESRB EC 3, E 6, E10+ 10, T 13, M 17, AO 18 (RP unknown), CERO A 0, B 12, C 15, D 17, Z 18.
  - Modes: every ticked one. Single player = offline players start at 1; local multiplayer = up to 2+ offline
    players (both from `players`, "1-4"); online / co-op / VR from `features` (index tokens or the store's
    localized lines, matched by keywords in the 14 languages: "online", "en línea", "онлайн", "オンライン"...;
    "co-op", "koop", "協力"...; the word "VR").
  - A title lacking the data an active filter needs is left out and counted as "without data" (unless another
    filter with data already rules it out).
- Data, first source wins per field: the catalog entry's own fields (same names as for the details page), the
  metadata DB's index, then `/user/data/FPKGi/meta/filters.txt` (written whenever a details page got metadata
  from the DB or the store, fetched or from its cache: "TITLE_ID<TAB>genre|genre<TAB>rating<TAB>age<TAB>
  players from<TAB>players to<TAB>feature bits"). Never a store query per title for the list.
- **Index** (`<APPLICATION.metadataUrl>/index.json`, e.g. the same GitHub repo served raw): downloaded at most once
  a day (on entering the lists or opening the filters, background thread "filter index", 30 s timeout, 8 MB cap),
  kept as `meta/index.json` + `meta/index.url`; a failed download keeps the cached copy; a different metadataUrl
  ignores it. Schema (for the CI generator; all fields optional, same language rules as the catalog):
  ```json
  {"version": 1, "updated": "2026-12-18",
   "titles": {
     "CUSA05179": {"genres": ["Action", "Shooter"] | {"en": [..], "es": [..]}, "rating": 4.32, "rating_count": 51309,
                   "age_rating": "PEGI 18", "players": "1-4", "features": ["online", "coop", "vr"]}}}
  ```
  `titles` may also be the whole document. Ids are title ids (upper-cased when read). `features` tokens:
  `online`, `online_required`, `coop`, `vr`, `vr_required` (free text lines work too). `rating_count` is not
  used by the filters yet. An empty `features` list counts as unknown. Example: tests/hostsmoke/store/index.json.
- Search keyboard: the system's (sceImeDialog via libSceCommonDialog + libSceImeDialog, resolved at run time; the
  parameter struct is redeclared with 16-bit characters because the toolchain header's wchar_t is 32-bit). While it
  is open pad input is ignored and it is polled once per frame. If any module/symbol is missing or
  sceImeDialogInit fails: the built-in keyboard (screen with 0-9, A-Z, ' - : &, Space / Delete / Clear / Done;
  X types, Square deletes, Triangle space, R2 done, Circle cancels and restores the previous search), filtering
  live as it types. 40 characters at most.
- The update check's reasons are translated now: `UpdateEval::reasonKey` + `reasonArgs` ("Latest update, same
  [{0}] build as the game") shown with `TFv`; `reason` keeps the English text for the log.

## Sandbox escape (src/sandbox.cpp, replaces ps4-libjbc)

- ps4-libjbc has no licence upstream, so it can't ship in a GPL-2.0 release: our own code instead (only the
  kernel facts are shared, the code is new). Needs the HEN's kexec (system call 11: GoldHEN, HEN, Mira), as
  libjbc did.
- One small function runs in kernel mode through kexec(fn, arg) (`fn(td, uap)`, uap[1] = our request): it
  follows td->td_proc and reads or writes the process's ucred (uid/ruid/svuid +4/+8/+0xC, rgid/svgid
  +0x14/+0x18, prison +0x30, Sony's auth id +0x58 and capabilities +0x60/+0x68) and filedesc (cdir/rdir/jdir
  +0x10/+0x18/+0x20). Root = uid/gid 0, init's (pid 1, found along allproc, p_pid +0xB0, p_ucred +0x40, p_fd
  +0x48) prison and root vnode for all three directories, auth id 0x3801000000000013, all capabilities. The
  function uses plain volatile loads/stores only (checked in the object: no calls, no stack protector).
- Unlike libjbc, the vnode / prison pointers are swapped without taking references (like the classic PS4
  jailbreak payloads): the originals keep theirs while the app runs as root and are put back at exit
  (`ExitToSystem`), so the counts end where they started. A crash leaves them unbalanced by one, which the
  system's root vnode and prison0 tolerate. Mira's socket copy path of libjbc is not reproduced (kexec is
  enough on every HEN). Log: "BreakFromSandbox: read cred 1 (uid ..., authid ...), root cred 1, set 1, free=1".
- BGFT entries without a catalog cover use our own icon (`assets/images/default_icon.png`, 512x512, preloaded
  as `ASSET_DEFAULT_ICON` and copied once to `/user/data/FPKGi/default_icon.png`, a path the system's
  downloader can read) instead of a stock-photo URL.

## System keyboard: enter button (param.sfo ATTRIBUTE)

- The IME dialog (search) confirmed with Circle on the console: common dialogs take their enter button from the
  app's param.sfo ATTRIBUTE, and build.sh wrote 0. Now ATTRIBUTE = 0x2, "Enter Button Assignment for the common
  dialog: Cross button" (psdevwiki PS4 Param.sfo; LibOrbisPkg's ParamSfo.cs names bit 1 the same). Not 0x20
  ("assigned by the system software"): on a console set to Circle the keyboard would then disagree with the app,
  whose own UI always confirms with Cross and goes back with Circle. SceImeDialogParam has no enter-button field
  (only `enterLabel`, the key's text, set to "Search").

## Trailers (details page + full-screen player)

- Catalog field `videos` (the portal, games and updates): `[{"url", "width", "height", "duration" (s), "size" (bytes)}]`,
  MP4 H.264 480p-1080p + AAC, signed URLs, Range + HEAD supported (403 = console revoked). `GameMeta::videos` (at most 4;
  the button plays the first). Details page: "▶ Trailer" button right of the main one (Right moves the focus onto it,
  then on to the screenshots), X opens the player.
- Player (`SCR_PLAYER`, src/video.cpp): X play/pause (play again at the end), L1/R1 or Left/Right -10 s / +10 s, Circle
  closes; title, state, progress bar and times shown while paused/loading and for 3 s after a button. OPTIONS /
  TOUCHPAD do nothing there. Closing stops everything (threads joined, AvPlayer closed, frame memory freed) and logs
  bytes read, requests, the frame-memory peak and the memory report.
- Decoder: the system's AvPlayer (`libSceAvPlayer.sprx`, sysmodule 0xA5, resolved with dlsym; structure layouts as
  documented by shadPS4, GPL-2.0+). Its file-replacement callbacks read the MP4 through our own HTTP Range requests
  (1 MB blocks, 8 kept, the next block prefetched by a thread; `HttpOptions::ownSlot` so the cover fetches can't starve
  it; size from the catalog, else from the first answer's Content-Range): AvPlayer never does HTTPS itself (its own
  HTTP needs libSceHttp/libSceSsl contexts in `sceAvPlayerPostInit`). Ordinary allocations from the heap; decoder
  frames ("texture" allocations) from direct memory, WB_ONION (CPU-cached: the CPU reads them for the upload;
  download_options.txt `avplayer_mem=garlic` switches to WC_GARLIC), mapped CPU+GPU read/write. 4 output frames.
- Sound: `sceAudioOut` main port, 1024 frames, 48 kHz s16 stereo; AvPlayer's PCM is taken to stereo (first two channels)
  and resampled linearly when it isn't 48 kHz. `sceAudioOutOutput` paces the thread.
- Frames are NV12 (Y plane `pitch x height`, then interleaved U/V at half size; crops logged with the first frame).
  AvPlayer has no RGB output, and retail Piglet has no shader compiler, so the GPU renderer converts with the existing
  generic program (texture x vertex colour) and blending in 8-bit render targets (src/yuv.cpp plans the passes,
  render.cpp runs them): Y and the U/V plane are uploaded as GL_LUMINANCE (U/V nearest-sampled at texel 2i / 2i+1);
  stage 1 at chroma size builds C' = 0.5 + c/2 (positive terms added first, negative ones subtracted after, a negative
  constant last: no partial sum leaves 0..1 for legal U/V); stage 2 at full size P = clamp(C' + yk·Y - pc) and
  N = clamp(pc - C' - yk·Y) (the target's clamp at 0 splits the rest of the formula into its two signs); the screen
  gets Y + 2P - 2N. BT.709 from 720 lines up, else BT.601; limited or full range from the frame. Errors at most 4/255
  (tests/yuv_test.cpp models the 8-bit passes against the formula; hostsmoke's GPU run converts a pattern through GL on
  Mesa at start-up and fails above 6). Needs glGenFramebuffers & co. and glBlendEquation (optional Piglet symbols);
  without them, on the CPU renderer, or on a GL error, frames are converted on the CPU (fixed point, nearest chroma)
  into an RGBA texture (logged: "frames drawn by CPU (...)").
- Host: `video.cpp` plays BT.709 colour bars with a moving bar (hostsmoke run "trailer": es PS5, en classic).

## Settings layout and Regions list

- Settings rows are grouped under section titles (never focused): Downloads (queue, Storage, delete partial file on cancel),
  Installation (install after download, delete after install, clean up), Appearance (UI style, Language), Content (Regions,
  hide installed, sort by/order, PlayStation Store info, Reload content), Advanced (a title that X folds / unfolds; Right
  unfolds, Left folds; unfolded: Renderer, Direct Download, Install method, PKG portal, lists from the web, app updates, check
  now, Debug mode), then "FPKGi V2" (Controls & credits, Exit). Row kinds (`ROW_*` in ui.cpp) fix how a value is drawn:
  On green / Off dim, other values accent; a row that opens a screen or a list ends with "›"; actions have no value; Left/Right
  step only through values (an action needs X). Value capped at 45% of the row (ellipsis), the label takes the rest; a section
  title is not left alone at the bottom; scrollbar. Every row has a help text (right panel).
- Regions: one row ("Europe, USA", "All", "Region free only" when config.json has none) opening a checklist (X ticks, Apply,
  Circle = Cancel) with at least one region ticked (`Confirm::minChecked`: unticking the last one and Apply with none are
  refused with a toast). Choices: Asia, Europe, Japan, USA plus any other region code found in the loaded catalogs and any
  other entry config.json already has (src/regions.cpp, tests/regions_test.cpp). Codes in the catalogs so far: ASIA, EUR, JAP,
  USA, ALL/UNK/??? (always listed). Aliases accepted when matching: EU, US, JPN, JP, AS. Applying saves config.json and rebuilds
  the lists.

## Trailer crash on the console (build b1) and the fixes

- Console log: AvPlayer ready, sceAvPlayerAddSource 0, then `sceAudioOutOpen` failed (0x809B0001, port handle negative) and the
  process died ~1 s later with no crash-handler lines. No "event" or "first frame" line was ever logged, so it died in the first
  file reads: the callbacks did HttpFetch (curl + PolarSSL) on an AvPlayer thread of unknown stack size, and the old prefetch thread
  had 256 KB (curl + PolarSSL overflowed 512 KB elsewhere: SIGBUS, no handler output). Not confirmed by a log yet.
- Reader now: all network work runs on the "video fetch" thread (default 4 MB stack, also the "video open" thread); AvPlayer's
  file callbacks only copy from the 8-block cache or register the block they need and wait for it (2 ms poll, 60 s limit,
  cancelled on close); three tries per block, then the read fails (-1). Read-ahead of the next block as before.
- Audio: the MAIN port takes SCE_USER_SERVICE_USER_ID_SYSTEM (0xFF), not the foreground user (likely the 0x809B0001). Tries
  (0xFF, grain 1024), (user, 1024), (0xFF, 256), (user, 256), each logged; a negative port is never used. With no port the
  video plays and AvPlayer's PCM is still pulled and dropped. A seek flushes the resample ring.
- Frame checks before any pixel is read: size 16..4096 x 16..2304, pitch >= width and <= 8192, 16-byte aligned data, and the
  planes (pitch x height x 3/2) must lie inside one block the decoder was given (texture memory or a heap block >= 256 KB).
  Else "frame rejected" is logged (5 times), then the player shows an error. Render side: sizes checked again.
- GPU conversion guard: `/user/data/FPKGi/video_gl_start.txt` exists from the first GPU-converted frame until 20 frames passed
  or the player closed; found at the next player: CPU conversion (logged; delete the file to try the GPU again).
- Breadcrumbs (LogFmt + LogStep): open, sceAvPlayerInit before/after, AddSource, file open/size/close and the first 12 reads
  (offset, length, result, ms), first 3 ranges (HTTP code, bytes, ms), every heap block >= 256 KB and every texture block,
  first frame data/size/pitch/crops before reading it, first frame to the renderer, GPU/CPU conversion of it, first draw, stop
  and close timings. The first line missing in the next log is where it dies.

## Trailer crash, second round (build b2 log: last line "file open", then silence)

- The last log line was our own open callback's LogFmt; the callbacks run on threads AvPlayer made, whose stacks we don't choose (LogFmt
  uses ~8.5 KB of stack: two buffers of 4 KB and strftime), and a stack overflow kills the app without a crash-handler line. The
  callbacks (file open/close/size/read, memory allocate/free/texture, player events) no longer format, log or write files: they
  copy memory, take small locks and call `Note()`, a lock-free ring of 512 records (kind, thread id, stack pointer, 3 numbers);
  the "video fetch" thread drains it every ~3 ms into `Video: [cb] ...` log lines (first thread record per callback thread:
  its stack address and size from `pthread_attr_get_np`, asked from our thread). Reads are logged for the first 24 and then 1 in 64.
- Two sources, `download_options.txt avplayer_src=`: `file` (default) downloads the MP4 in 1 MB ranges to
  the trailer cache (see "Trailer download and cache") and AvPlayer opens that path itself with no file-replacement callbacks; `stream` keeps the callbacks (tiny now) over our HTTP Range reads. The log says
  "Video: source mode ...". The temporary file is deleted when the player closes (kept for "play again" of the same trailer;
  a leftover after a crash is overwritten by the next one).
- `video_av_start.txt` (content "file" or "stream") is written before sceAvPlayerInit and deleted at a clean close. If it is there at
  the next open the log says the player stopped the app, and stream mode switches to file mode. File mode has no further fallback.

## Trailer: events, and streaming while it downloads (replaces the cache idea: the user wants to watch while it loads, nothing saved)

- Console log of file mode (b3): AvPlayer ran (init, AddSource 0, memory callbacks, audio port 0x20000007 opened with user
  0xFF), one event 0x1 (source 0), nothing else, and the UI said "finished" at once: `OnEvent` treated every 0x1 as the end and the
  UI stopped polling frames. AvPlayer's events: 0x01 stopped, 0x02 ready, 0x03 playing, 0x04 paused, 0x05 buffering, 0x20 warning
  (shadPS4). 0x1 is also the starting state: it now ends playback only after a 0x03 (or frames) was seen. Frames are polled
  whenever the state is loading or playing, whatever the events say.
- The player's thread that calls the file callbacks has a 16 KB stack (logged: "callback thread ... stack ... 16 KB"), which is what
  killed the first stream attempt (LogFmt alone needs ~8.5 KB, curl/PolarSSL far more).
- Stream mode is the default again (`avplayer_src=file` downloads first, then plays: the old diagnostic path; the temporary file is
  deleted when the player closes either way). Four "video fetch N" workers (default 4 MB stacks) fill `/user/data/FPKGi/tmp/trailer.mp4`
  with 1 MB Range blocks, pwrite out of order, per-block state (none / busy / done / failed). They take a block a callback waits for
  first, else the first missing block up to 24 blocks past the read position (so a seek, which makes AvPlayer read elsewhere, moves
  the prefetch). The callbacks (open/close/size/read) only look at the state and pread; a read waits (2 ms polls, 60 s limit,
  cancelled on close) for its blocks and records into the `Note()` ring; no formatting, no logging in them. Per-block retry 3 times,
  then the read returns -1. "Buffering... N%" (percent of the read-ahead window filled) is drawn over the last frame once a read has
  waited 300 ms. Circle closes; the temp file is deleted.
- After "ready" (or 1.5 s after the player exists if no ready event comes) the log lists the streams (type, size, duration:
  sceAvPlayerStreamCount / GetStreamInfo, layout of shadPS4's SceAvPlayerStreamInfo, 40 bytes) and enables the first video and audio
  stream. If nothing plays 800 ms after ready, `sceAvPlayerStart` is called. For the first 25 s the log has a state line per
  second (state, ready, play, IsActive, time, frame polls and frames). End: the stopped event after play, or the time at the
  duration with no frame for 1.5 s. Audio is pulled once the player is ready, before the first frame.

## Trailer: AvPlayer stopped because its audio decoder wasn't there (klog)

- klog (AvPlayer prints through the klog at debugLevel 3): "Received Event SCE_AVPLAYER_STATE_READY", the video stream (864x480) found,
  "AVC Decoder initialized" (Baseline 3.1), then "E/ Init [128]: Failed sceAudiodecInitLibrary: 0x807f0000" and "Cannot enable Audio
  stream (id: 1), 0x806a0002": with autoStart the player enables the first video and audio streams itself and stops (event 0x1,
  IsActive 0) when the audio one fails. The GARLIC frame memory types failed with ENOMEM (0x8002000D) in the memory trial that was run
  once; frames stay in WB_ONION, the heap from musl: the memory trial loop is gone.
- Fix: before the player module is loaded, `sceSysmoduleLoadModule` for AUDIODEC (0x88), AUDIODEC_CPU (0xBD) and AUDIODEC_CPU_M4AAC (0xC0)
  (ids from the toolchain's sysmodule.h), each result logged ("Video: sysmodule ..."). The video decoder needed nothing extra.
- Fallback (`PlayWithFallback`): attempt 1 = autoStart (success = playing event or a frame; failure = IsActive 0 for 500 ms or 12 s of
  silence); attempt 2 = autoStart off: on "ready" we enable the first video stream and the first audio stream (if the audio one is
  refused it logs "video only"), then sceAvPlayerStart. The sound thread keeps pulling audio data, which is simply empty without it.
- The "attempt N" / "streams" / "state" log lines and the klog show which path ran.

## Trailer: SIGSYS in the decoder thread (allocator callbacks), and the audio decoder

- Build 54287357 (video only): klog "SceAvPlayerVideoDec" killed with SIGSYS, "copyin: SceAvPlayerVideoDec has nonsleeping lock",
  backtrace through our AvAlloc into musl's memalign. The decoder thread calls the allocator callbacks inside a kernel non-sleeping
  section: any syscall there (musl's mmap for a big block, a contended heap lock, sceKernelMapDirectMemory) kills the thread.
- Memory callbacks now serve two arenas reserved from direct memory (WB_ONION, CPU + GPU read/write, 2 MB aligned) before
  sceAvPlayerInit by the open thread: "heap" (the decoder's buffers: ~26 MB for 864x480, ~45 MB for 1080p; reserved 48 / 80 MB) and
  "frames" (the texture callbacks: ~42 / ~123 MB; reserved 72 / 176 MB; "big" when the catalog's width x height is above 1280x720 or
  unknown). `Arena` (src/arena.hpp, tests/arena_test.cpp with random alloc/free under ASan/UBSan): first fit, blocks of 64 bytes aligned
  as asked, one spin flag (no syscall), tables of 512 used blocks / 513 free ranges so nothing is dropped; a request that doesn't fit
  returns NULL, is counted and shows as "Video: [cb] ... refused" from our events thread. Nothing in the callbacks logs, formats,
  mallocs or locks a mutex; AvPlayer's frees go back to the arena; both arenas are released after the player is closed ("arena ... peak ...
  refused" lines). Frame validation checks the planes lie inside the arenas. The event callback only uses atomics and Note().
  The file callbacks (demux thread, not in that context in the klog) still use std::mutex and pread.
- Attempt order: manual first (autoStart off: enable video, then audio if accepted, start), autoStart second.
- Audio: AvPlayer's "sceAudiodecInitLibrary: 0x807F0000" persists with AUDIODEC / AUDIODEC_CPU / AUDIODEC_CPU_M4AAC loaded (0x807F0000 is
  SCE_AUDIODEC_ERROR_API_FAIL in the Vita headers, 0x807F0001 invalid type, 0x807F0003 already initialised, 0x807F0004 out of memory).
  A diagnostic at the first trailer calls sceAudiodecInitLibrary(type) for types 1..4 and terminates the ones that init, logging each
  result ("Video: sceAudiodecInitLibrary(N) -> ..."), to see whether the library works at all in this process.

## Trailer plays (b4): stale marker, GPU memory for the converter, late frames

- The stream->file marker (`video_av_start.txt`) now holds "<mode> <build stamp>"; a marker of another build is ignored and deleted
  (the one that forced file mode came from the SIGSYS crash of an older build). The first accepted frame deletes it in any mode.
  Stream mode is the default.
- "GPU conversion targets for 1920x1080 failed": not an incomplete framebuffer but GL_OUT_OF_MEMORY (0x505) creating the first
  1920x1080 target, with 50 MB of textures already in Piglet's 96 MB video pool (render surfaces and the pool's own use take the rest).
  The converter needs ~21 MB at 1080p (Y 2, UV 1, chroma target 2, P 8, N 8). Fix: opening a trailer frees every cover/screenshot
  texture (`Covers::ReleaseTextures`: they reload when the details page draws them again); the target creation now logs the texture MB,
  the GL error and `glCheckFramebufferStatus` of the old path ("Video: render target ...").
  Drawing the passes straight into the default framebuffer was considered and not done: the output needs the clamped positive
  and negative parts of (C' + k*Y - c) kept apart (the 8-bit clamp at 0 is what splits them), and a single accumulator would have to
  run at 1/4 scale with two doubling passes (error up to ~8/255, visible banding) to keep every partial sum inside 0..1.
- Late frames: after a frame is taken, while its timestamp is more than 45 ms behind `sceAvPlayerCurrentTime` the next one is taken
  instead (up to 4 per poll). Once a second the log says "Trailer: N decoded/s (L late skipped), C converted (x ms each), S screen
  frames/s". The player screen redraws continuously (`m_animating`); the 15 fps "Render" lines in the log were the details page after
  the player closed. Conversion and upload happen only for a new frame; the other redraws only draw the last result.

## Trailer, GPU converter memory (b5: the failure stayed) and a faster CPU fallback

- The log of b5: "GPU: texture 1920x1080 failed, GL error 0x505 (48 MB of textures so far)" at the first full-size target
  (the converter needs ~22 MB: Y 2.1, UV 1.1, chroma target 2.1, P 8.3, N 8.3). Freeing the covers did nothing because they were
  not the bulk: in the PS4 theme the three wave/background textures are 3 x 8.3 MB, plus the classic background `m_base` (8.3 MB)
  and the atlas pages. Piglet's pool is 96 MB and the EGL surfaces take part of it (the failure came at ~58 MB of our textures).
- Now opening a trailer also frees the theme background textures (`Ui::FreeThemeBackground`; rebuilt by `BuildThemeBackground` when the
  player closes, or when the open fails) and the player screen draws no background layer at all (`DrawScene` goes straight to
  `DrawPlayer`). `RenderTextureReport` logs the GPU texture memory (atlas pages, own textures, the biggest sizes) at "trailer opening",
  "covers and theme background freed" and "trailer closed"; the textures of the converter's failure and `glCheckFramebufferStatus`
  are logged too.
- Piglet's video pool stays at 96 MB (`gpu_video_mb` in download_options.txt changes it): the pools come out of flexible memory
  (195 MB free when a trailer opens), and the download engine caps its 4 MB piece buffers at (free - 96 MB headroom) / 4 MB: 192 MB for
  the pool would leave ~99 MB and 2 piece buffers, 128 MB leaves 16 buffers instead of 24.
- CPU conversion: SSE2 (`Nv12ToRgba`, 16 pixels per step, two rows share the chroma row; 16-bit lanes with pmulhw: luma (Y-offset)<<6 x
  ky*2^14, chroma (C-128)<<7 x k*2^13, 4 fractional bits, +8 >> 4, saturating pack): error <= 2 against the formula, <= 1 against
  `Nv12ToRgbaScalar` (tests/yuv_test.cpp, odd widths/heights included); the last columns of a width that isn't a multiple of 16 use the
  scalar code. The scalar version took 34 ms per 1080p frame on the console. A conversion thread with a double buffer was not added:
  the frame memory belongs to the decoder until the next GetVideoDataEx, the SIMD path should leave the UI thread most of the 16 ms,
  and the "Trailer: ... converted (x ms each)" line will show whether it is needed.

## Trailer: 40 frames/s of a 60 fps video (b6), frame thread, AV sync

- Console log of b6: GPU conversion 2.6 ms, screen 59 fps, but the player gave 37-42 frames/s of the 1080p60 trailer and its own
  clock ran at ~x0.65 (media time 633 ms after 1 s of wall time): the clock follows the frames taken, not the wall clock, so whatever
  slows the taking slows the picture. The UI polled once per drawn frame.
- `FrameLoop` ("video frames" thread, 512 KB stack) polls `sceAvPlayerGetVideoDataEx` in a loop (1 ms nap when empty) and hands the
  frame to the UI through one slot (`FrameSlot`: frame, pts, full flag). It doesn't poll again until the UI has converted and uploaded
  the frame and called `VideoFrameDone()` (the player may reuse the frame's memory at the next poll: that is the lifetime rule, the
  decoder's output FIFO is recycled by the next call). `VideoNewFrame` only reads the slot. Every second: "Video thread: N polls
  (E empty), F frames/s, media clock xR".
- 6 output frame buffers instead of 4 (`avplayer_frames` in download_options.txt, 2..12; the 1080p FIFO is 3.4 MB per frame, inside the
  176 MB frame arena); the player's thread priority 600 (`avplayer_prio`; the first builds used 700, below the UI thread).
- AV sync: if the media clock runs below x0.85 for 3 s, `sceAvPlayerSetAvSyncMode(player, 1)` is called ("no sync": the player hands
  out the next decoded frame on every call, never comparing with its clock; 0 = default; values from emulator projects, not from an SDK
  header) and the UI paces the frames itself: a frame is shown when its pts has come on our clock (started at the first frame, restarted
  after a pause/seek or when more than 100 ms behind). `avplayer_sync=none` in download_options.txt turns it off from the start. No audio
  stream is enabled, so a player that uses audio as the master clock has none.
- Audio: libSceAjm.sprx is loaded (result logged) before the AUDIODEC modules; the type that fails inside AvPlayer is the third
  sceAudiodecInitLibrary call (our probe: types 1, 2 fine, 3 = 0x807F0000, 4 = 0x807F0001), not yet understood.

## Trailer: b7 regressed (first range took 12 s)

- Log of b7: the first 1 MB range of the trailer took 12.4 s (1.1-2.2 s before), AvPlayer showed no sign of life for 12 s and the
  second attempt (autoStart, which always stops on the audio decoder) ended in an error. Suspects: the player's thread priority 600 (new
  in that build; the first builds had 700) letting its threads out-run the four fetch workers, and the frame thread polling from before
  the player was ready.
- Default player priority back to 700 (`avplayer_prio` still overrides); the fetch workers run at 600 like the UI thread; the frame
  thread does nothing (20 ms naps, no polling) until the player reports ready or playing.
- The silence limit of an attempt (12 s) now counts only periods without new bytes from the network (the clock restarts with every byte
  fetched; 90 s absolute); once a second "Video: loading: N KB fetched in T ms, B blocks done, busy, waited for, ready, active".
- Both attempts are manual stream enabling (autoStart can't work while the audio decoder fails); the second is a fresh player.
- Audio: with libSceAjm.sprx loaded the probe gives types 1, 2 and 4 = 0, 3 = 0x807F0000 (type 4 was 0x807F0001 before), so Ajm changes
  what the library accepts; type 3 (M4AAC) is the one AvPlayer needs and still fails. Not pursued now. A later test: an MP4 with MP3 audio
  (type 2 initialises) from the portal, to see whether AvPlayer then plays sound.

## Trailer: the 1080p60 clip decodes at ~40 fps (b8): memory-type and input experiments

- b8 on the console: UI converts in 2.5 ms and draws 59 fps; the frame thread polls ~300 times a second (~270 empty) and gets
  ~40 frames/s, media clock x0.65-0.7 (AV sync off from the 4th second; no change); the log's close line shows 1 wait for a block
  in the whole play (5.2 s at the start, none while playing), so the input wasn't starving it. The rate rose to 44-51 fps at the end:
  it follows the content, which looks like decoder work, not pacing.
- Experiments, all in download_options.txt, each logged at the start ("Video: memory types ...", "Video: stream: ...") and every second:
  `avplayer_mem` (frames memory: 0 WB_ONION default, 1 WC_GARLIC, 2 WB_GARLIC) and `avplayer_heap` (the decoder's heap, same values);
  a type the kernel refuses falls back to WB_ONION with the failing step and code logged. GARLIC memory is uncached for the CPU: the
  conversion's upload reads the planes, check "Trailer: ... converted (x ms each)". `avplayer_workers` (1..8, default 4),
  `avplayer_ahead` (blocks of 1 MB fetched ahead of the read position, 4..200, default 24), `avplayer_frames`, `avplayer_prio`,
  `avplayer_sync=none`.
- The per-second "Video thread:" line now has the input side: reads served (KB), waits for a block (max and average ms), blocks already
  buffered ahead of the read position.

## Trailer: frames in WC_GARLIC, copied out with streaming loads (logs v2mem1 / v2mem2)

- Console: frames in WC_GARLIC (`avplayer_mem=1`) take the decoder off the limit (0 empty polls, frames ready at once) but the CPU read
  the planes with normal loads from write-combined memory: "converted (81 ms each)", 9-11 fps. WB_GARLIC (2) is refused by the kernel
  ("mapping 0x8002000D") and falls back to WB_ONION (~40 fps).
- Now frames in WC_GARLIC are the default (heap stays WB_ONION; a refused mapping falls back to WB_ONION). `FrameLoop` copies each
  frame (pitch x rows x 3/2 = 3.1 MB at 1080p) out of the decoder's memory with `StreamCopy` (src/streamcopy.hpp: SSE4.1 MOVNTDQA,
  four 16-byte loads per 64-byte line, stored to a cached, 64-aligned staging buffer; memcpy for the unaligned tail; tests/streamcopy_test.cpp)
  into one of two staging buffers, so the decoder gets its frame back at once and everything after that (the slot, the GPU upload,
  the CPU converter, the SSE2 NV12 -> RGBA) only reads cached memory; the frame memory never reaches GL. The slot publishes a staged
  copy when the UI is done with the previous one; one copy is staged at a time, nothing is polled meanwhile.
- The per-second "Video thread:" line has "copy x.xx ms/frame" (the streaming copy, in the frame thread), the UI line "converted (x ms
  each)" is the conversion + upload from the cached copy.

## Trailer: one frame per vblank (pacing)

- Judder came from the mapping of decoded frames to refreshes: the UI polled/took frames at random phases against the display and the GPU
  present was a 16.666 ms sleep (not tied to vblank). Now:
  - `FrameLoop` fills a ring of 5 cached copies (`s_frameRing`, states free / filling / ready / in use; a seek bumps a generation so older
    frames are discarded) and nothing is polled while it is full. AV sync is off by default (`sceAvPlayerSetAvSyncMode(none)`; `avplayer_sync=default`
    keeps the player's pacing): the decoder runs ahead into the ring.
  - `VideoFrameAt(displayMs)` (UI thread) asks the `Pacer` (src/pacer.hpp, tests/pacer_test.cpp) for the frame of this vblank: the next frame
    in order when its pts has come on the media clock (display time minus a base set at the first frame / after a pause or seek), 8 ms
    early counts as on time; it drops frames only when the next one is more than 25 ms late, and rebases (slow motion) when more than 100 ms
    late. A first version picked "the newest frame due" and flipped between neighbours near the edge (60 fps content on a 59.94 Hz display
    drifts slowly through it: 77 repeats and 83 drops in 100 s in the simulation); with the hysteresis the same run has 0 repeats and 5
    drops (the content is 0.1% faster than the display, one drop per ~16 s is the minimum), a 30 fps clip alternates new/repeat, a 40 fps
    decoder repeats without dropping, a seek or a 500 ms gap rebases.
  - `GpuSetVblankPacing(true)` while the player is open (`gpu.cpp`): `GpuPresent` waits for the display's vblank event after each swap instead
    of sleeping to 60 fps. Piglet owns the display and doesn't give its VideoOut handle, so `GpuVblankStart` tries `sceVideoOutOpen` and
    the handle numbers 1 and 0 with `sceVideoOutGetResolutionStatus` + `sceVideoOutAddVblankEvent` on its own equeue (each result logged,
    the handle is never closed); no event = the sleep as before ("no vblank sync" in the log). The frame for a swap is chosen for
    `last vblank + 17 ms`. The normal present returns when the player closes.
  - VideoFrameAt/VideoFrameDone replace VideoNewFrame; the frame is released right after its conversion (the staging copy is the player's
    only reader, so no frame is held).
- Per second the UI logs "Trailer: ... pacing: V vblanks, S new frames shown, R repeats, D dropped".

## Trailer: zero-copy frames through GL_SCE_texture_resource (log v2wc: MOVNTDQA copy 70 ms/frame, GARLIC memory is no good for the CPU)

- b9: frames in WC_GARLIC took the decoder off the limit but every CPU read of them ran at ~44 MB/s (the copy cost 70 ms per 1080p
  frame, streaming loads didn't help). So the default frames memory is WB_ONION again (the ~40 fps path) unless the GPU can read the
  frames where they are.
- Piglet exposes GL_SCE_texture_resource (log "GPU: extensions"): `glTexImageResourceSCE(target, descriptor, size)`,
  `glMapTextureResourceSCE(target, descriptor, &size)`, `glUnmapTextureResourceSCE(target)`, as in the Vita Piglet headers (Pigs-In-A-Blanket
  gl2ext.h; no PS4 documentation was found). The descriptor on the PS4 is taken to be the GPU's 8-dword texture descriptor (GCN T#,
  sce::Gnm::Texture). Resolved by name from the Piglet module ("GPU: texture resource entry points ... found/missing").
- Nothing is assumed beyond that: `ZcFetchTemplate` makes a 64x32 luminance texture, maps its descriptor and logs the 8 dwords and what they decode
  to as GCN fields (address, size, pitch, data format, number format, type, tiling, levels); the template is used only if it decodes as an 8-bit
  unorm 2D 64x32 texture (`GnmLooksLike8BitTexture`). Per frame (`ZcPoint`) the template's address, width/height, pitch and tiling are patched
  (`GnmPatchLinear`, src/gnm_tex.hpp, tests/gnm_tex_test.cpp: linear aligned = tile index 8, one level, swizzle and formats untouched) and given to a
  texture with `glTexImageResourceSCE`; Y is a pitch x rows 8-bit texture, U/V the second plane as pitch x rows/2 (the existing passes
  sample texel 2i / 2i+1). The conversion passes then run as before and `glFinish` follows them: the GPU is done with the frame before it goes
  back to the player.
- `VideoZeroCopyProbe` (UI thread, before each trailer opens): 2 MB of WC_GARLIC memory, a 64x32 test frame written by the CPU (write-combined
  stores, sfence), wrapped, converted and read back like the host's self-test; zero-copy is on when the colours are within 6/255. A marker
  `video_zc_start.txt` exists during the test: if the app stopped in it, the test is skipped from then on (delete the file to try again).
  `avplayer_zerocopy=0` turns it off; an explicit `avplayer_mem` other than 1 skips it.
- With zero-copy the frames arena is WC_GARLIC and `FrameLoop` doesn't copy: the ring holds the player's own pointers, one frame at a time
  (nothing is polled while the ring holds a frame: the player recycles it at the next poll), and the Pacer sees one candidate. A failed
  zero-copy conversion falls back to a StreamCopy into a cached buffer and the CPU converter (slow, but a picture).

## Trailer: why the zero-copy test failed (b10), from Piglet's own code

- Log: "GPU: texture resource entry points: ... missing" and "zero-copy test: the GPU can't read frames in place" (no dwords, no GL calls were made).
  libScePigletv2VSH.sprx can be read over FTP (`/system/common/lib/libScePigletv2VSH.sprx`, a plain ELF) and its strings and code read with
  objdump (the text segment is file offset 0x4000 = VA 0). Findings:
  - `glTexImageResourceSCE`, `glMapTextureResourceSCE`, `glUnmapTextureResourceSCE` and `glOrbisTexImageCanvas2DSCE` are NOT exported by name:
    the module registers them (name -> function, with the "GL_SCE_texture_resource" extension string) in the table behind `eglGetProcAddress`
    when a context exists (registration code at 0x493e8..0x4941c, functions at 0x58060 / 0x58b10 / 0x58c40 / 0x57f40). So sceKernelDlsym can't
    find them; `eglGetProcAddress` (exported) can, after eglMakeCurrent. gpu.cpp now hands it to render.cpp (`RenderSetProcResolver`) and the
    probe resolves the three names through it ("Video: eglGetProcAddress: ... %p").
  - glMapTextureResourceSCE requires `*descriptor_size == 0x20` on entry (else GL_INVALID_VALUE: my probe passed 256), copies the 32-byte
    descriptor of the texture bound to the target (texture object +0x108), sets the size to 0x20 and marks the texture "mapped"; while mapped,
    glTexImageResourceSCE fails with GL_INVALID_OPERATION, so Unmap comes right after (done).
  - glTexImageResourceSCE needs target GL_TEXTURE_2D (also cube map 0x8513, 3D 0x806F, 2D array 0x8C1A), a non-null descriptor and size == 0x20. It
    reads width = dword2[13:0]+1, height = dword2[27:14]+1, depth = dword4[12:0]+1, pitch = dword4[26:13]+1, last level = dword3[19:16], type =
    dword3[31:28], pow2 pad = dword3[25] (rounds the pitch up to a power of two) and the address = dword0 << 8: the GCN layout in gnm_tex.hpp
    matches. The patch now also clears the pow2-pad bit. The tile index (dword3[24:20]) goes to the surface-size helpers; 8 is linear aligned.
- The vblank stats: the player's loop ran at 52-54 iterations a second: the wait returns at once whenever a frame's work + swap took more than a
  refresh (events coalesce). `GPU vblank:` is logged every second with the wait and work times (avg/max), how many waits returned at once, how many
  frames went over a refresh and the swap time. The handle found for the vblank event is 1309737216 (0x4E110100) from `sceVideoOutOpen`.

## Trailer: zero-copy with a GPU plane copy, and zero-copy opt-in (b11)

- Reading the decoder's frame in place made the whole chain wait on it (decoder 13 fps, conversion 16 ms, serial). Now, in zero-copy mode the decoder's Y and UV planes (wrapped as textures `yw`/`uvw`) are only read once: a quad into the scratch target P + `glCopyTexSubImage2D` into our own compact luminance textures `y`/`uv` (the same ones the copy path uploads to), then `glFinish`. After it the UI returns the frame to the decoder at once; the conversion passes read only our textures. The GPU executes in order, so no texture ring is needed (the next frame's copy cannot overtake the passes still reading `y`/`uv`).
- The self-test (`RenderVideoSelfTestZeroCopy`) goes through the same function, so it checks colours, orientation and the copy.
- Default is the ONION copy path. Zero-copy only with `avplayer_zerocopy=1` in download_options.txt (the probe no longer runs otherwise). Log per second: "Video: zero-copy: N frames, issuing the plane copies X ms, waiting for the GPU ... Y ms".

## Trailer: the plane copy is draw-based, with a guard (b12)

- b11 on the console (avplayer_zerocopy=1): `glCopyTexSubImage2D` out of the render target drawn from the wrapped WC texture took 1.8 s, then 3.5 s per frame (Piglet reads back on the CPU), UI watchdog, kill. So the copy into our textures is now a draw: `s_vgl.y` / `uv` are RGBA render targets (luminance can't be drawn into) with their own FBOs; one textured quad per plane samples the wrapped texture (nearest, no blending, 1:1) into them with v flipped so target row r = plane row r; the conversion passes are unchanged. Costs 12.6 MB of textures instead of 3 MB at 1080p.
- Guard: if the plane copy (issue + glFinish) takes > 50 ms twice in a row, or > 250 ms once, `RenderZeroCopyTripped()` goes true; the UI hands the frame back, closes and reopens the trailer with `VideoZeroCopyDisable()` (the probe says no for the session -> ONION frames, GPU conversion from uploads). Logged ("zero-copy off for this session").
- The host test builds fake the wrapping (upload into the "wrapped" textures), so hostsmoke GPU runs the whole zero-copy path (quads, orientation, formats): self-test error 4, as the normal path.

## Trailer: the decoder's DPB in WC_GARLIC, the output frames in WB_ONION (b13)

- From a reverse-engineering report of the system libraries: AvPlayer's AVC decoder asks allocateTexture for two blocks: the DPB / work memory (~105 MB at 1080p, 2 MB aligned, Sony wants WC_GARLIC) and the output frames (6 x 3.5 MB, 256 aligned, any type). With everything in WB_ONION the DPB went through Onion (~40 fps). Now `AvAllocTexture` routes by alignment (>= 2 MB -> `s_dpbArena`, WC_GARLIC, 128 MB / 56 MB for <= 720p; else `s_frameArena`, WB_ONION, 48 / 24 MB); a block that doesn't fit its arena tries the other. A refused WC type falls back to ONION in `DirectArena::Reserve` (logged). Same 256 MB of direct memory in total.
- Options: `avplayer_dpb` (default 1 = WC_GARLIC), `avplayer_mem` (output frames, default 0 = ONION, zero-copy makes it 1), `avplayer_heap`. The copy+upload path is unchanged; zero-copy stays opt-in (`avplayer_zerocopy=1`).
- The video_gl_start.txt marker now says `zc=0/1`; on opening a trailer a marker from an older build or from a zero-copy run is removed (it forced the CPU converter for good; the "74 ms" of the last test were the CPU path); a zero-copy run that stopped the app also switches zero-copy off. A marker of a plain GPU conversion still forces the CPU.

## UI: vblank pacing for the whole UI, fences instead of glFinish, one-call uploads, ring of Y/UV pairs (from the reverse-engineering improvement list, A2/A3/A4)

- A3, vblank for the whole UI: `eglSwapInterval` does nothing on the compositor's surface (Piglet only stores it), so `GpuPresent` waits for a VideoOut vblank event (the one the player already used; handle found with `sceVideoOutOpen` + `sceVideoOutAddVblankEvent`) after every swap, 40 ms at most, instead of sleeping 16.6 ms minus the work. It starts at the first swap (the splash), not only when a trailer opens (`GpuSetVblankPacing` is gone; `GpuVblankActive/LastMs/Count` stay). A burst of frames after a pause first drains stale vblank events (the display kept ticking while nothing was drawn), else the first wait would return at once. The UI still redraws only when dirty or animating (`ui.cpp` unchanged there). A timeout or a missing event falls back to the sleep; `ui_vblank=0` in download_options.txt forces the sleep (to compare in a log).
- Log: `UI frames: N in T s (vblank|sleep pacing); work (draw to swap) avg/max ms (frames over a refresh); animation period avg/max ms (frames counted); swap avg/max; vblank wait avg/max (returned at once, timeouts); vblanks missed`, once a second while frames are drawn and when a burst ends (>= 4 frames). Work = from the start of `Ui::Render` (`GpuFrameBegin`) to the swap; the period and the missed vblanks (a 33 ms period = 1 missed) only count frames the UI wanted back to back (`m_animating`, `GpuFrameAnimating`), otherwise an idle gap would count as a miss.
- A2, no glFinish on a per-frame path: glFenceSync/glClientWaitSync/glDeleteSync resolved by name in `Resolve` and, if not exported, through eglGetProcAddress (`SyncAvailable`, render.cpp). Piglet (decompiled): `glFenceSync` accepts only (GL_SYNC_GPU_COMMANDS_COMPLETE 0x9117, 0); `glClientWaitSync` flags 0 or GL_SYNC_FLUSH_COMMANDS_BIT, timeout 0 only polls (no flush: commands go out with the swap), returns CONDITION_SATISFIED 0x911C / TIMEOUT_EXPIRED 0x911B / ALREADY_SIGNALED 0x911A / WAIT_FAILED 0x911D. Only the zero-copy path used glFinish per frame: now the fence is placed behind the plane copies, the decoder's frame (`VideoFrameDone`) goes back when `RenderVideoFrameBusy()` sees it signalled: polled at the start of the next `DrawPlayer` and, through `GpuSetWaitHook`, in 3 ms slices while `GpuPresent` waits for the vblank (so the frame is released right after the swap submits it). Zero-copy without fences is refused ("no fence entry points"); the trip guard is now by hold time (two frames > 150 ms, or one > 500 ms, or a failed fence) instead of by the glFinish time. `VideoClose` is preceded by `RenderVideoFrameWait` (<= 200 ms) so the decoder's memory is never freed under the GPU. glFinish stays only in `RenderGlTestFrame`.
- A4, uploads: `Upload` repacks rows into one contiguous buffer when pitch != w*4 and calls glTexSubImage2D once (was h calls; GL_UNPACK_ROW_LENGTH is unverified in Piglet). The trailer's copy path uploads Y and UV into a ring of 2 pairs (`ringY/ringUv`; ~3.1 MB per pair at 1080p out of Piglet's 96 MB pool: the second pair is dropped if its allocation fails, logged): a fence behind everything issued before an upload marks the pair we leave; the pair we enter must have signalled (8 ms at most, then written anyway, counted as a stall). Log: `Video: N frames uploaded (Y+UV, 2 calls) avg ms; ring of 2 pairs: fence checks, stalls`.
- Unverified on the console (off): the vblank wait of the whole UI (in particular whether the event keeps coming while nothing is drawn), the fence semantics, the ring.

## Console result of b14: GL fences are a stub, DPB back to ONION, the UI loop's 16 ms rule

- Log of b14 (BioShock 2, 1080p60): DPB in WC_GARLIC + output frames in ONION decoded 13-15 fps (all-ONION: 41-45 fps), so the default is all-ONION again: `avplayer_dpb` default 0 (was 1), `avplayer_mem` 0, zero-copy opt-in (`avplayer_zerocopy=1`) as before. The routing of the 2 MB-aligned block to the DPB arena stays (it is the same ONION memory by default).
- `avplayer_zerocopy=1` + `avplayer_mem=1` did run the probe, which said "the GPU can't read frames in place" at once: `glFenceSync` returns NULL on the console. libScePigletv2VSH.sprx (IDA, the reverse-engineering databases): glFenceSync @0x1E5D0 validates (0x9117, 0) and then calls sub_670, which is `xor eax,eax; ret` (a linker-folded stub; also glIsSync/glDeleteSync/glClientWaitSync/glWaitSync/glGetSynciv and pglSyncCreate type 2 go through it, and type 3 `pglPlatformVBlankSyncCreate` is a stub too). So GL sync objects cannot be created in this Piglet (the A2 note "Piglet has real fences" was wrong; the glClientWaitSync code is dead). The same log shows the ring of 2 Y/UV pairs with "0 fence checks": no fence was ever made, the ring alternates unfenced (as intended without fences). `SyncAvailable()` now tests glFenceSync once and logs "glFenceSync test: NULL ... no GL fences"; the zero-copy self-test logs why it failed.
- What does work: the EGL scene sync of the module, `eglPigletCreateSyncSCE(dpy, 0x30FA, NULL)` (needs a current context; allocates a 32-byte object holding the context's scene counter), `eglPigletClientWaitSyncSCE(dpy, sync, flags, timeout)` (flag bit 0 flushes the context; returns 0x30F5 timeout expired / 0x30F6 satisfied / 0 failed; signalled when the scene that was open at creation is done on the GPU), `eglPigletDestroySyncSCE(dpy, sync)`; looked up through eglGetProcAddress (the names are in its table). Not wired: the semantics (which scene, per render target) are read from the code only. If zero-copy or the ring fences are wanted, implement FenceNew/FenceCheck/FenceDrop on these three (render.cpp keeps them as the only place that touches sync objects).
- UI loop: the console log showed 51-52 screen frames/s in the player and "vblank wait ... all returned at once" in animations. Cause: `now - m_lastFrameMs >= 16` (measured from the start of Render) is false right after the vblank wait returned at ~14 ms, so the loop slept `SDL_Delay(16)` and the frame came 19.6 ms after the last: 3 missed vblanks a second although the work was 3 ms. With the vblank wait active (`GpuVblankActive()`) an animating UI now draws the next frame at once; the present holds it to the refresh. (The CPU renderer keeps the old rule.)

## Zero-copy for 1080p60: fences without glFenceSync, ring of 3 plane targets, GPU timer (owner: we want 1080p60)

- Why `avplayer_zerocopy=1` was ignored in b14: the probe ran and failed at once ("the GPU can't read frames in place") because `glFenceSync` returns NULL on the console (see the previous section), and my zero-copy path needed a fence. Also, a leftover `avplayer_mem=0` made the probe skip silently: `avplayer_zerocopy=1` now wins (output frames WC_GARLIC, DPB and heap ONION by default; the log says "avplayer_mem=N ignored").
- Fence kinds (render.cpp, `Fence`): GL (host only in practice), EGL scene sync (`eglPigletCreateSyncSCE(dpy, 0x30FA, NULL)`, `eglPigletClientWaitSyncSCE(dpy, sync, flags, 0)`, `eglPigletDestroySyncSCE`, resolved by gpu.cpp by name or eglGetProcAddress), and a timed hold (done `avplayer_zc_hold_ms` = 12 ms after creation, no GPU signal). Zero-copy picks `avplayer_zc_fence` = auto (GL, EGL, time) | gl | egl | time; the upload ring only uses GL or the timed hold (the EGL scene sync is unproven and per-frame calls into it don't belong in the default path). The EGL wait is our own poll loop with timeout 0 (the unit of its timeout is unknown), flush bit only for the close and the self-test.
- What the scene sync is (code read in libScePigletv2VSH.sprx, not proven): the object keeps the context's current scene and its first qword; it is "done" when that qword changed, when the scene is idle, or when the scene's wait handle says so. The zero-copy self-test (`RenderVideoSelfTestZeroCopy`) checks the two failure modes and falls back to the timed hold, logging it: done before anything was submitted, or not done after 1 s (flush bit on the 4th poll).
- Per decoder frame (zero-copy): wrap Y/UV in the decoder's WC_GARLIC memory (`glTexImageResourceSCE`), one nearest, no-blend quad per plane into the next pair of a ring of up to 3 RGBA render-target pairs (`avplayer_zc_ring`, default 3, fewer if the texture memory refuses; 12.5 MB a pair at 1080p), fence behind them, conversion passes read the ring's pair; the decoder frame goes back when the fence signals (`RenderVideoFrameBusy`, polled at the start of the next frame and during the vblank wait through `GpuSetWaitHook`). No glFinish anywhere per frame.
- GPU time of the plane copies: GL_EXT_disjoint_timer_query when the module lists it (entry points through eglGetProcAddress; `avplayer_zc_timer=0` turns it off): one TIME_ELAPSED query per plane, 8 in a ring harvested a few frames later. Per second: `Video: zero-copy (<fence kind>, ring of N): F frames, issuing the plane copies X ms; plane-copy GPU time A ms avg, M max (S samples, D disjoint); R decoder frames given back, held H ms avg, Hmax max`. With the "Trailer:" line (decoded/s, converted, vblanks, new frames shown, repeats, dropped) and the "Video thread:" line (polls, empty polls) that is everything asked for.
- Default stays all-ONION, zero-copy off, until measured: console options file for the test: `avplayer_zerocopy=1` (and nothing else; `avplayer_dpb`/`avplayer_mem` unset or 0).

## GNM test "prueba 0": GnmDriver next to Piglet (gnm_test=1|2|3, off by default)

- Goal (the GNM reverse-engineering report, section 4, step 0): prove that libSceGnmDriver.sprx, loaded on demand with `sceKernelLoadStartModule` (the eboot doesn't link it), can submit work from our process while Piglet owns the screen, and that Piglet can sample what GNM wrote. If yes, path 1 of the report (GNM converts NV12 to RGBA, Piglet presents it with `glTexImageResourceSCE`) is open for the 1080p60 trailer.
- `src/gnm_video.cpp` (`GnmTestRun`, called once in main.cpp right after the splash): download_options.txt `gnm_test=N`. Each level is its own submit (so the log shows how far it got if a later one hangs the GPU), waited for 500 ms at most: 1 = WRITE_DATA label 0xC0FFEE between two EOP timestamps of the 100 MHz global clock; 2 = + a 64x64 RGBA pattern written by the CP (one WRITE_DATA per row) into WC_GARLIC memory, checked texel by texel by the CPU and then by Piglet (`RenderGnmTextureCheck`: an RGBA descriptor from `glMapTextureResourceSCE` patched with `GnmPatchLinear`, drawn 1:1 and read back); 3 = + our own VS/PS draw a 256x256 gradient into a linear RGBA8 render target there (DrawInitDefaultHardwareState350, hand-written RT/scissor/viewport registers, SetVs/PsShader, TriStrip, DrawIndexAuto(4), EOP with L2 write-back), checked every 8th texel (tolerance 2) and by Piglet, then shown at (160,140) 768x768 for 3 s.
- No flip, so no prepareFlip NOP: `sceGnmSubmitCommandBuffers` only, then `sceGnmSubmitDone` per submit. Memory: command buffer, labels and shader code in WB_ONION, textures in WC_GARLIC, both prot 0x33, never released (the compositor may still read the shown texture; 2 MB).
- Packets (`src/gnm_pm4.hpp`, host test tests/gnm_pm4_test.cpp: the chain of type-3 packets must end exactly at the buffer's end; also checked before every submit): EVENT_WRITE_EOP laid out as Piglet builds it (0x789F0: dw1 = event | 5 << 8 | action << 12, dw3 = addr hi | DATA_SEL << 29), WRITE_DATA 0x500 as the driver, SET_CONTEXT registers from the GNM reverse-engineering notes. Driver helpers checked in the module: InitDefaultHardwareState350 pads to and returns 256; SetVs/SetPsShader and DrawIndexAuto return 0 (−1 on a bad argument).
- Shaders: the test VS/PS pair (ours) was compiled with the console vendor's shader compiler, never kept in the repo or pkg; it, the draw path and its test levels were removed before 2.00 (see "GNM shader built with the open LLVM AMDGPU backend").
- What the log will show: "GNM test: libSceGnmDriver.sprx -> ...", "entry points all found", "control/texture memory ...", per step "... dwords, N packets; ... sceGnmSubmitCommandBuffers 0x0, sceGnmSubmitDone 0x0", "done after X us (CPU); label 0x00C0FFEE; GPU clock a -> b = Y us on the GPU", then the texel checks, "Piglet sampled the ... worst channel error 0 (identical)" and "result: level N passed". Failure hints (report 4): all 0x11223344 = the draw didn't write (RT/CB_COLOR_CONTROL/masks); black or garbage = INFO/ATTRIB or pitch; "NOT done" = the CP is stuck or the submit went nowhere.

## GNM on the console (2026-12-19): levels 1-4 pass, the trailer path (avplayer_zerocopy=2) hangs the GPU

- Proven on the console (logs /tmp/v2gnm4.log, /tmp/v2gnm5.log lines 4436-4454 and 6380-6402): GnmDriver loads next to Piglet (handle 0x9A, all entry points), submits run (label + 100 MHz timestamps: 0.2 us empty, 10 us for the CP pattern, 17 us for the 256x256 gradient draw, 7.2 us for the 64x32 NV12 conversion), every texel right, and Piglet samples GNM's memory identically (wrapped with an RGBA descriptor from glMapTextureResourceSCE; Piglet's template there says tiling 13, patched to 8). So: GNM draws with our own shaders and hand-written PM4 work in our process while Piglet runs, and the NV12 shader `nv12_ps` (two hand-built linear T# in s0-15, Load without sampler) converts correctly (worst error 1 vs BT.709).
- Trailer path (`avplayer_zerocopy=2`, builds b15 / b16): `VideoZeroCopyProbe` -> `GnmVideoInit` (24 MB WC_GARLIC block at 0x206d30000 for 3 targets of 1920x1088) -> `RenderVideoSelfTestZeroCopy` (64x32 frame, Y pitch 256, in a DirectArena 2 MB WC_GARLIC block at 0x203a00000, target = slot 0 of the 24 MB block, pitch 64). Its submit (427 dwords, submit 0) wrote the start EOP timestamp but never the end one. Afterwards, CP-only submits still finished (levels 1 and 2 rerun by `GnmVideoDiagnose`: labels, timestamps, the CP pattern right in memory), but Piglet then sampled that pattern wrong (error 254) and the next GNM draw (level 3 gradient) never finished either; the copy path then played, then the decoder gave 0 frames and the app closed. Reading: the trailer draw did not stall the CP's in-order stream (later EOPs fired), so it was most likely dropped/faulted (a GPU page fault in our VMID?), and after it draws (GNM's and the reads Piglet makes of our memory) are broken for the process.
- Differences from the passing level 4 (same shader, same DCB builder; level 4 had everything in one 1 MB block mapped by gnm_video.cpp): (a) Y pitch 256 > width 64 (T# pitch field), (b) the target in the separate 24 MB block (Piglet had already wrapped it with glTexImageResourceSCE before the draw), (c) the frame in the player's DirectArena block (2 MB alignment, mapped by video.cpp, prot 0x33), (d) PS code at control+0x13000 and DCB at control+0x20000 (fresh copies). The driver's default hardware state sets RSRC3 (CU masks) for all stages (0x8660..), so leaked SH state from the compositor is unlikely.
- Build b17 (uploaded; default path unchanged): `gnm_test=5` bisects (a)-(c) one at a time after levels 1-4, each its own submit, stopping at the first failure: 5a Y pitch 256 in the test block, 5b target in the 24 MB video block, 5c frame in a 2 MB-aligned WC_GARLIC block from gnm_video.cpp's own MapDirect. If all pass, suspect (c)'s actual arena mapping, (d), or Piglet's wrap before the draw (try converting before wrapping).
- Also fixed: the 2 s "conversion not done" guard never fired (the pending latency was never measured).
- b18 at 17:57 (log /tmp/v2gnm6.log 11720-11761): at start-up, with the same addresses and code as the passing 17:15/17:29 runs, steps 1-2 passed and the level-3 gradient draw never finished. Timeline: draws passed at 17:15 and 17:29 (start-up); the first failure was the trailer-time draw at 17:45 (b15); every draw since (17:51 trailer, 17:57 start-up) fails, across app restarts, while CP-only submits still work. So the first hung/dropped draw leaves the GPU's graphics side broken for later GNM draws on the console (not only in that process): a full console reboot is needed before each retry, and the 17:45 trailer-path failure itself is still unexplained (the bisect in gnm_test=5 is for after a reboot).
- Cause found (not the console): from b15 on, a bad edit in `BuildDraw` (gnm_video.cpp) nested the PS copy inside the VS check and dropped the VS copy (`if (memcmp(VS)) if (memcmp(PS)) memcpy(PS)`), so the VS code was never written: the GPU ran whatever was in that memory, the draw never ended and later draws in the session hung. That explains the 17:45 trailer hang, the 17:51 diagnostics and the failing step 3 at start-up in b18/b19, while CP-only work went on. Fixed in b20; the bisect findings above (wrap order, sync, start-up init) were not needed to explain it but stay as defaults.
- b21 (log /tmp/v2gnm11.log 24262-24309, with avplayer_dpb=1): 3 conversions fine (GPU 0.36 ms: end-start = 36060 ticks of the 100 MHz clock), the 4th started (start label) and never ended; the UI's frame took 2.8 s (Piglet blocked too: a real GPU stall, not a stale label), then the reopen hung in sceAvPlayerStop ("threads stopped", no "Video: stopped"), as in b22. So GNM draws next to Piglet + AvPlayer stall the GPU now and then (after 3 or after ~600), not every time.
- Build b23: (1) VideoClose stops the player on a helper thread; not back in 3 s -> logged, player and its memory left behind, no new player this session (VideoOpen refuses, the UI closes the player with its toast) instead of a hung UI (if the GPU itself is stalled, Piglet still blocks the UI). (2) Label lines are clflushed before reading (rules out a stale CPU cache line). (3) gnm_test=6 (overlapped) / 7 (synchronous): 900 1080p conversions through GnmVideoConvert while Piglet shows the previous one full screen and presents each frame, without AvPlayer: tells whether GNM + Piglet alone stall the GPU (then: compute dispatch instead of a draw, or a different queue) or it needs AvPlayer's decoder too.
- Console, b23: gnm_test=7 (900 synchronous 1080p conversions next to Piglet, no AvPlayer) and gnm_test=6 (overlapped) both pass: GNM + Piglet alone never stalled. Trailer with avplayer_zerocopy=2 + avplayer_gnm_sync=1: the whole BioShock (67 s) without a stall, ~40 decoded/s (decoder-bound), conversion 2.9 ms, 60 vblanks/s. Overlapped (b21) stalled at the 4th conversion; avplayer_vdec=3 (SOFTWARE2, depth 8) stalled after 1.5 s. AvPlayer's default AVC decoder (libSceVdecSavc) imports GnmDriver and runs compute queues (sceGnmMapComputeQueue, DingDong): the stalls need the decoder's GPU work; working theory: the decoder's compute waves wait for an output buffer while our draw (holding one) waits for CUs. Synchronous is the default again (avplayer_gnm_sync=0 overlaps).
- The BioShock 2 trailer (ffprobe on its first 4 MB): H.264 Main profile, level 4.2, 1920x1080 at 60 fps, 6.2 Mbit/s, CABAC (entropy_coding_mode_flag 1), B-frames (has_b_frames 2), one slice per frame (first_mb_in_slice always 0). With GNM on our own compute queue (avplayer_gnm_cs=2) the conversion is 1.4 ms and never stalled, but both AvPlayer decoders (default and SOFTWARE2), any thread priority (600, InitEx 450) give 35-46 decoded/s and follow the content: a single-slice CABAC stream is entropy-decoded serially, one frame at a time on one Jaguar core (~25 ms a frame here), so ~40 fps looks like the software decoders' limit for this stream. Left to try: avplayer_vdec=1 (decoder type RESERVED1, possibly the hardware decoder) and 2 (the original software one).
- avplayer_vdec_affinity=20 (the video decoder and its threads on core 5 only): 28-35 decoded/s, worse: the decoder spreads over several cores (only the CABAC stage is serial); keep the default 0x3F.

## Trailer frames converted by GnmDriver on our own compute queue: the default (build b24)

- Default now, with the GPU renderer and no option set: `avplayer_zerocopy=2` + `avplayer_gnm_cs=2` + `sceAvPlayerInitEx` (video decoder thread priority 450, affinity 0x3F). The decoder's output frames stay in WC_GARLIC and are read in place; per frame, `GnmVideoConvert` writes a compute dispatch (`assets/gnm/nv12_cs.ll` since 2.00, 64 threads a group, 4 pixels a thread, source/target/constants as buffer descriptors in s0-11, BT.709 limited) into a 64 KB ring of a compute queue of ours (`sceGnmMapComputeQueueWithPriority`, pipe 6 queue 7 first, medium pipe priority, `sceGnmDingDong`), with RELEASE_MEM timestamps before and after; the result is one of 3 RGBA targets (WC_GARLIC, 1920x1088 max) that Piglet wraps once as a texture (after the target's first conversion) and draws as one quad. Each conversion is waited for (~1.4 ms) before the frame goes back to AvPlayer.
- Fallbacks: GnmDriver, its memory or the queue missing, or the zero-copy self-test failing (colours off by more than 6, or a crash in it: the marker file skips it next time) -> the copy path (frames in WB_ONION copied out, Piglet's conversion passes), as before. A conversion not done in 300 ms -> GNM off and the player reopened on the copy path; a player whose stop doesn't return in 3 s is left behind (no new player this session) instead of hanging the UI. Options to go back: `avplayer_zerocopy=0` (copy path), `=1` (the old Piglet-only zero-copy), `avplayer_gnm_cs=0|1` (draw / dispatch on the graphics ring), `avplayer_initex=0`, `avplayer_gnm_sync=0`, `avplayer_gnm_l2=0`, `avplayer_gnm_keepcs=1`, `avplayer_gnm_done=0`, `avplayer_vdec*`, `avplayer_demux_kb`.
- Why the compute queue: every variant on the graphics ring (draw, sync or overlapped, without our L2 actions, without our compute-register writes, without SubmitDone, early frame return) stalled the GPU after 1.5-15 s while AvPlayer decoded (the stalls wedged the GPU badly enough that the console couldn't shut down cleanly), while 900 conversions next to Piglet without AvPlayer never did (gnm_test=6/7). libSceVdecSavc, AvPlayer's AVC decoder, links GnmDriver and puts its own command buffers on the graphics ring (EVENT_WRITE_EOP / INDIRECT_BUFFER in its code): two command streams of one process interleaved on one ring, with SH state shared. On our own compute queue: whole BioShock trailer several times, also with SOFTWARE2, no stall.
- 1080p60 stays at ~40 decoded/s with this clip: both decoders (default, RESERVED1, SOFTWARE, SOFTWARE2), thread priorities (600, InitEx 450) and a demux buffer of 4 MB all give 35-46; one core for the decoder is worse (28-35). The clip is H.264 Main 4.2, CABAC, one slice per frame, B-frames: its entropy decoding is serial per frame. The GPU side is no longer a limit (1.4 ms a frame, 0.36 ms of GPU), and the UI shows 60 vblanks/s with each decoded frame once.
- gnm_test levels stay for diagnosis: 1 (label), 6/7 (900-conversion stress next to Piglet, overlapped / synchronous). Levels 2-5 (CP pattern, VS/PS gradient, NV12 draw, the bisect of the old trailer hang) went with the draw path before 2.00.

## Decoding the trailer without AvPlayer: stage 1, decoder benchmark (owner's decision, 2026-12-19)

- Owner's decision: try decoding the trailers ourselves (own MP4 demux + libSceVideodec2 / libSceVideodec directly). If that can't go past ~40 fps with the 1080p60 trailers, the portal serves the trailers at 1080p30 instead.
- Stage 1 (build b25): download_options.txt `vdec_bench=1` (Videodec2, the compute decoder AvPlayer uses), `2` (Videodec), `3` (both). 8 s after start-up it fetches the first `vdec_bench_mb` MB (default 12, ~1000 frames of the BioShock trailer; `vdec_bench_url` to change the clip), demuxes the H.264 track with our own code (`src/vdec_mp4.hpp`: avcC, stsz, stsc, stco/co64, stss; samples to Annex-B with SPS/PPS before sync samples; tests/vdec_mp4_test.cpp: the first 4 MB of the trailer give 350 samples that ffmpeg decodes without an error) and feeds `vdec_bench_inst` decoders (1-3, a thread each, all on the same frames) one access unit per call, no rendering, no audio. Videodec2: its own compute queue (pipe 1+instance, queue 5), decoder memory as it asks (GPU part WC_GARLIC), `vdec_bench_depth` (1-8, default 6), 4 output buffers in rotation. Structure layouts are ours (sizes checked at compile time, use checked on the console); no Sony header in the repo. Memory is given back after each run.
- Log: "Vdec bench: fetched ...", "H.264 profile 77 level 42 ... samples", per library the memory sizes and return codes, the first distinct return codes of Decode, and "Vdec bench: Videodec2 [0]: N frames out of M samples in s = fps; decode call avg/max" plus the total over instances.
- Own player (avplayer_own=1), stage 2: the reference corruption (blocks, smears until the next IDR) was ours: one access-unit buffer rewritten for every sample, while Videodec2 with its pipeline still reads an access unit after Decode returned (AvPlayer keeps a set of 3 MB input buffers). Confirmed with own_depth=1 on b26 (the decoder done with each access unit before the next is written): clean picture, 0 flagged frames, but a ~19 ms decode call and 44-52 decoded/s (26-60). The fix for depth 6 is a ring of 16 access-unit buffers (b27, result pending: is it clean and faster than depth 1?). The benchmark's 187-253 fps had the same bug (overwritten input) and isn't a real ceiling. Build b28 adds the ring to vdec_bench (true ceiling, vdec_bench_inst=2 for scaling with two decoders) and knobs: own_prio (our decode thread), own_vdec_prio / own_vdec_affinity (the decoder's threads), own_vdec_pipe / own_vdec_queue, own_depth, avplayer_gnm_prio=0 (our conversion queue at low pipe priority). If two instances scale, the way past ~50 is decoding alternate GOPs (from each IDR) on two decoders.

## Own player by default: Videodec2 + AAC, AvPlayer as the fallback (build b29)

- b27 on the console: with the ring of access-unit buffers the own player is clean (0 flagged pictures) and decodes 58-61 pictures/s throughout the BioShock 1080p60 trailer (decode call ~3.6 ms with depth 6); the owner approved the picture. AvPlayer with the same decoder stays at ~40: its own pipeline is the limit, not Videodec2.
- Audio (src/ownplayer.cpp): the AAC track through aac_demux (copied from <local path>, our code) as ADTS frames into libSceAudiodec M4AAC (16-bit, up to 2 ch, HE-AAC on), on a thread of its own, ~0.7 s of PCM queued; the system modules AvPlayer needs are loaded first (libSceAjm, AUDIODEC, AUDIODEC_CPU, AUDIODEC_CPU_M4AAC) and caps0 bits 62/60 are lowered around sceAudiodecInitLibrary and CreateDecoder (as video.cpp does for AvPlayer). The packets go to video.cpp's AudioLoop through the same getAudio call (resampled to 48 kHz, AudioOut). No AAC track or decoder: a silent trailer (logged). `own_audio=0` turns it off.
- A/V sync: AudioLoop knows the pts of the AudioOut block that is playing (s_audioClockMs); VideoFrameAt makes the pacer follow it (Pacer::Follow, 40 ms tolerance), so the audio is the master clock for the own player; AvPlayer's path is unchanged.
- Default: `avplayer_own` unset = the own player; `avplayer_own=0` = AvPlayer. If the own player fails to start (no decoder, no H.264 track, ...) or shows no frame within 15 s, it is stopped and AvPlayer is started in its place (arenas re-reserved at AvPlayer's sizes), logged "Video: the own player didn't start: AvPlayer instead".
- Robustness bits that came with it: the DNS pin in dns.cpp (a name resolved in the last 10 min is answered from the cache; a failed lookup falls back to the last good address), a failed reader block fetched again up to 8 times, a sample never skipped unless unreadable for 40 s (then to the next sync sample, logged), the GNM conversion invalidates the L1/L2 over the source frame first.

## UI sounds (build b30)

- Owner's request: sounds for cursor moves, confirm (X), back (O), opening a page / dialog, refusals, and a soft one when the app is ready. All synthesized in src/uisound.cpp at the first use (sums of sine notes with short attacks and exponential decays: a 30 ms high tick, two rising notes, two falling notes, a three-note arpeggio, two low detuned beats, a soft major chord); no sample files, nothing of the system's or third parties'.
- Mixed on their own thread into their own AudioOut port (main, 256-frame grain, 48 kHz): the UI thread only appends a voice under a lock. At most 4 voices; cursor ticks at most every 70 ms (a held direction); muted while the trailer player is open (the player's own audio uses AudioOut too).
- Which sound: Ui::HandleKey compares before and after the key: a dialog or a page opened -> open; O -> back; a toast whose English text refuses or reports a failure ("can't", "failed", "Not ", "No ", "Already", ...) -> error; X -> confirm; directions, L1/R1, L2/R2 -> move. The app-ready chord plays once when the lists first show.
- Settings > Appearance: "UI sounds" (On by default) and, when on, "UI sounds volume" (10-100 %, left/right, default 60); config.json APPLICATION.uiSounds / uiSoundsVolume. The four new strings are translated in the 14 languages (tools/i18n_check.py --fonts clean).

## Defaults: everything validated is built in (build b31); download_options.txt can be empty

- With no download_options.txt: own player (avplayer_own), its decoder at depth 6 with 20 output buffers and the access-unit ring, AAC audio as the master clock, seeks to the nearest keyframe within 2 s else exact (own_seek=near, the owner's choice: an exact seek costs ~10 ms per reference picture on the way, the decoder's real rate), GNM compute conversion on our own compute queue (avplayer_zerocopy=2, avplayer_gnm_cs=2, synchronous, cache invalidation on, medium queue priority), AvPlayer only as the fallback (with InitEx, decoder priority 450), UI sounds on at 60 %, covers paused while a trailer plays, the vblank pacing of the UI.
- Every other key is a test knob and does nothing when absent: avplayer_ahead/workers/src/frames/prio/sync/heap/mem/dpb/demux_kb/vdec*/initex/zc_* (AvPlayer path and the old Piglet zero-copy), avplayer_gnm_sync/early/inv/l2/keepcs/done/prio (GNM experiments), own_age_ms/behind/buffers/depth/dpb/drop_errors/gpu_mem/prio/vdec_*/audio/seek (own player experiments), gnm_test, vdec_bench*, big_heap, gpu_draw, ui_vblank, video.

## Security fixes before 2.00

- Content id (path traversal): `PkgContentId` (now in src/install_paths.cpp) returns "" unless the 36 bytes are `[A-Z0-9]{6}-[A-Z0-9]{9}_[0-9]{2}-[A-Z0-9]{16}` (`ValidContentId`). The rename to a plain name before the install goes through `PlainPkgPath`: always `<downloads>/<content id>.pkg`, else `<title id>-<size>.pkg` (`pkg-<size>` when the catalog's title id isn't 1-16 capitals and digits), so it never leaves the downloads folder. `ParseContentJson` drops entries whose `title_id` has anything but capitals and digits.
- MP4 demux (src/vdec_mp4.hpp, ownplayer.cpp, video.cpp): `Walk` stops at 16 levels; every table (stsz, stsc, stco/co64, stts, ctts, stss) is read only when its count fits its box and 4M entries (`kMaxEntries`), else ignored; a second stsz in a track is ignored and the tracks kept (8 at most) hold 4M samples together; samples must lie inside the file without any sum that wraps and be at most 64 MB; the stsc runs are walked once, not once per chunk. `LoadMoov` uses `FindMoov`: a box larger than what is left of the file ends the search (a 64-bit size near 2^64 used to wrap the position back and loop forever), at most 4096 top-level boxes. Trailer size from the catalog or Content-Range over 4 GB counts as unknown/refused (src/video_size.hpp), so the stream reader never asks for millions of block states. src/aac_demux.cpp was already bounded (box ends checked against the parent, `kMaxEntries`, table sizes against the box): no change.
- Update dialog: the notes are part of the signed text (`...\n<size>\n<notes>\n`, tools/sign_update.sh the same), so everything the dialog shows is signed; version and url must be single lines, so the text can't be read as another manifest. Manifests signed before this change don't verify (nothing was published).
- Test fixtures: tests/selfupdate_manifest_*.json are signed with a throwaway test key and the test verifies them with tests/selfupdate_test_public_key.txt; the same test checks they do NOT verify with the production key. Regenerate with tests/resign_selfupdate_fixtures.sh (a fresh key unless one is given); the production key signs only in the release job.
- Host tests: install_paths_test (the traversal content id over an installed app.pkg), vdec_mp4_test (nesting 20000 deep on a 1 MB stack, 4G-sample stsz under a 1 GB limit, wrapping chunk offsets and box sizes, trailer sizes; each in a child process), selfupdate_test (edited, removed, multi-line UTF-8 notes; production key).

## GNM shader built with the open LLVM AMDGPU backend (owner's decision, 2026-12-20)

- No output of the console vendor's compiler in the repo: the trailer's NV12 -> RGBA compute shader is `assets/gnm/nv12_cs.ll` (our LLVM IR, same constants and user-data layout as before), compiled for gfx701 (the GPU's GCN generation) by `tools/gnm_shaders.py` with llvmlite's LLVM 14 into `src/gnm_shaders.inc` (code from the object's .text, COMPUTE_PGM_RSRC1 from its .AMDGPU.config; RSRC2 = 12 user SGPRs + work group x/y in s12/s13, the "; gnm:" line). 620 bytes, 32 SGPRs, 16 VGPRs, no scratch. run_tests.sh checks the .inc is current and runs the shader's logic on the host (`tools/gnm_shader_check.py`, x86 JIT with the GCN raw-buffer range check): every pixel within 1 of the formula, nothing written past the target.
- The source and target are now raw buffers (stride 0, sizes in bytes); out-of-picture threads store at offset 0xFFFFFFF0, which the hardware drops (LLVM 14 can't select a divergent branch from an `amdgpu_cs` entry built this way). Groups now cover a width that isn't a multiple of 4 (the last 1-3 columns were left unconverted).
- Removed with it: the VS/PS shaders, the draw path (`avplayer_gnm_cs=0`) and the graphics-ring dispatch (`=1`); the conversion is always the compute queue of ours (the validated default). The fallbacks stay: the copy path when GnmDriver, the queue or the self-test fail, AvPlayer when our player fails.

## HTTPS certificates are verified (security review H1)

- Every curl request (http.cpp, download.cpp: `TlsApply` right after `CURLOPT_URL`, src/tls.hpp) now verifies the certificate and the host name (`VERIFYPEER 1`, `VERIFYHOST 2`) against `assets/misc/cacert.pem`: Mozilla's root store as extracted by the curl project (113 certificates, `tools/make_cacert.sh` rebuilds it from a downloaded cacert.pem). /app0 is gone once out of the sandbox, so main.cpp preloads it and writes it to `/user/data/FPKGi/cacert.pem` (only when it differs) for `CURLOPT_CAINFO`; if that fails, the log says so (CRIT) and HTTPS fails closed. Redirects keep the first URL's choice.
- Opt-out for self-signed catalog servers: `APPLICATION.insecureCatalogs` in config.json, a list of CONTENT_URLS keys (`["games"]`); the hosts of those catalogs' URLs are not verified (logged as a warning, the first 8 times). Empty by default. Never for GitHub (`github.com`, `*.github.com`, `*.githubusercontent.com`), the portal host or the update URL's host (tls_policy.hpp, host test tests/tls_test.cpp). Packages a catalog lists on another host are verified as usual.
- Unknown until tested on the console: how PolarSSL 1.3.9 copes with today's chains of the hosts in use (portal, GitHub release assets, PlayStation Store images, catalog CDNs). A host that fails shows curl's certificate error in the log.

## Release signing in its own CI job (security review M3)

- The workflow (repo overlay, .github/workflows/build.yml) has two jobs. `build`: read-only, no secrets, uploads the pkg with its sha256 as an artifact. `release`: only on master, environment `release` (required reviewer), the only job with `contents: write` and the signing key; it checks out just the signing script and the public key, checks the artifact against the sha256 the build job reported, signs, verifies the signature against the key compiled into the app (payload with the notes, as tools/sign_update.sh signs it) and creates the release. Every action pinned by commit SHA, fonttools pinned by hash, no cache in the release job.
- Checked on the host before any console test (`tools/tls_check.sh`: the app's curl 7.64.1 and PolarSSL 1.3.9 built natively, same sources, our bundle and options): the portal, catalog, package and trailer hosts, GitHub and its release redirect, the Store data, Wikipedia and Wikidata verified; the Store images (image.api.playstation.com) and Google Trust Services hosts failed with BADCERT_NOT_TRUSTED. Their servers send the root cross-signed by an older root (DigiCert G5 by Global Root CA, GTS R4 by GlobalSign R1) that Mozilla has removed, and PolarSSL 1.3.9 follows the chain past the trusted root. `tools/polarssl-x509-trusted-ca.patch` (applied by tools/build_polarssl_o2.sh, owner's approval 2026-12-20) makes the chain stop at a trusted CA that signed the certificate (signature, validity and path length checked as before); with it every host verifies and badssl.com's self-signed, wrong-host, expired, untrusted-root and incomplete-chain certificates are still refused.

## Security re-check follow-ups (R1, R2, R4)

- R1: the published tree carries self-update fixtures made by its own tests/resign_selfupdate_fixtures.sh with a fixed test key, and the publishing check builds and runs that tree's selfupdate_test instead of grepping the manifests' sha256.
- R2: `Walk` (src/vdec_mp4.hpp) has one budget of table entries for the whole moov (`kMaxWalkEntries`, 3 x kMaxEntries; a fixed-size stsz counts its samples): once spent, no further table is read. 5000 traks with a 4M-sample stsz each (32 s before) now take milliseconds (vdec_mp4_test).
- R4: a catalog title_id that isn't plain A-Z / 0-9 no longer drops the entry: the CUSA12345-style id inside it is used ("CUSA12345_00", a content id, "CUSA-12345" without its separators), else the id is left empty (already supported); one warning per catalog with the count. Host test tests/content_parse_test.cpp.
