# FPKGi V2

A native package installer for jailbroken PS4 consoles. You give it catalogs (JSON files) of games, updates and
DLC that you host yourself, and it downloads and installs them on the console, with covers, game information
and an update check that understands your firmware.

FPKGi V2 is a rewrite of [FPKGi](https://github.com/ItsJokerZz/FPKGi) in C++ and SDL2 (no Unity). It installs
over FPKGi (same title id, `PKGI13337`) and reads the same `config.json` and catalog files.

> **Use it responsibly and in accordance with the laws of your country.** FPKGi V2 only installs packages from
> sources you configure. It does not ship, host or point to any content; you are responsible for what you
> install. Do not use it for piracy.

## Features

- **Lists:** tabs for Games, Updates, DLC and All; games grouped with their updates and DLC; covers; hide
  installed; three UI themes (classic, PS4, PS5) and 15 languages (English, Spanish, French, German, Italian,
  Portuguese PT/BR, Russian, Polish, Dutch, Turkish, Japanese, Korean, Simplified and Traditional Chinese),
  chosen from the console language.
- **Updates that fit your console:** every update is evaluated against the firmware and the installed version
  (needed, recommended, installed, not needed, backport, duplicate, blocked), and "install needed updates"
  queues the right ones. Queueing a game offers its update and DLC; installed DLC is detected.
- **Fast downloads:** parallel ranged downloads with a per-host adaptive tuner (up to 16 connections), resume,
  free-space checks, a download queue, and cleanup of the console downloader's leftover files after an install.
- **Installing:** through the console's BGFT installer (default) or AppInstUtil (experimental).
- **Search and filters:** text search (accent-insensitive, with the console's keyboard) plus genre, minimum user
  rating, age rating and players / modes (single player, local, online, co-op, PlayStation VR) over all lists.
- **Related content:** queueing a game offers its update and DLC in one step (game + update + DLC, choose, or only
  the game), and the details page shows the update status and the DLC available and installed.
- **Game information:** description, genres, publisher, developer, release date, age-rating badge, players, user
  rating, feature lines and screenshots (with a full-screen viewer) on the details page, taken from your catalog,
  an optional metadata database, or the PlayStation Store's public web API (can be switched off). Descriptions
  taken from Wikipedia carry their credit on screen.
- **Trailers:** catalog entries can list MP4 trailers, played full screen with the console's decoder while they
  download.
- **Signed self-update:** the app can update itself from this project's GitHub releases; the package is verified
  against an ECDSA P-256 signature and a SHA-256 before it is installed (off by default).
- **Optional PKG portal:** catalogs from a server of your own with per-device authentication.
- **GPU rendering** (Piglet / OpenGL ES 2) with a software fallback, and an optional **debug mode** that writes a
  log to `/data/FPKGi/fpkgi-v2.log` for bug reports.

## Install

1. Download `FPKGi-V2_<version>.pkg` and its `.sha256` file from the
   [Releases](../../releases) page and check the checksum (`sha256sum -c FPKGi-V2_<version>.pkg.sha256`).
2. Install the package on your jailbroken PS4 the way you install any homebrew package (for example from a USB
   drive or with the tool you already use).
3. Start FPKGi V2. The first start creates `/user/data/FPKGi/config.json` and `/user/data/FPKGi/ContentJSONs/`.

## Add your content

Put catalogs in `/user/data/FPKGi/ContentJSONs/` (`GAMES.json`, `UPDATES.json`, `DLC.json`...), or set URLs in
`config.json` and turn on `populateViaWeb`:

```json
{
    "DATA": {
        "https://example.com/files/My.Game_CUSA00000_v1.00.pkg": {
            "title_id": "CUSA00000",
            "region": "EUR",
            "name": "My Game",
            "version": "01.00",
            "release": "11-15-2014",
            "size": 1000000000,
            "min_fw": "5.05",
            "cover_url": "https://example.com/covers/my-game.png"
        }
    }
}
```

FPKGi 1.x reads the same file and ignores the extra game-information attributes you can add (description, genres,
screenshots, trailers...), so one catalog works with both apps.

Documentation:

- [Using FPKGi V2](docs/USING.md) (controls, details page, search and filters, related content, trailers, settings, debug mode)
- [Catalog format](docs/CATALOG-FORMAT.md) (every attribute, including the optional game-information ones)
- [Configuration](docs/CONFIGURATION.md) (`config.json` and the files under `/user/data/FPKGi/`)
- [Metadata sources, database format and attribution](docs/METADATA-DB.md)
- [PKG portal](docs/PORTAL.md)
- [Self-update and releases](docs/SELF-UPDATE.md)
- [Design notes and decisions](docs/DECISIONS.md)

## Build

```sh
docker/build-images.sh
tools/ci/setup_toolchain.sh
./build.sh
tests/run_tests.sh
```

The package is `ED1633-PKGI13337_00-0000000000000000.pkg`, also copied as `FPKGi-V2_<version>.pkg` (the name releases use; same Content ID). Requirements, pinned dependencies and the test
suites are described in [docs/BUILDING.md](docs/BUILDING.md). Every push to `master` is built and tested by
GitHub Actions, and a new `VERSION` in `build.sh` publishes a release.

## Testing and bug reports

I develop and test this on a borrowed console, so I can't try every firmware or setup myself. If you run it on real
hardware, reports are very welcome: open an issue with your firmware version and the log (turn on Debug mode in
Settings, then grab `/data/FPKGi/fpkgi-v2.log`).

## Credits

FPKGi V2 is made by **DontCryAndPlay**.

It is based on **[FPKGi](https://github.com/ItsJokerZz/FPKGi)** and **[UnityOrbisBridge](https://github.com/ItsJokerZz/UnityOrbisBridge)**
by **ItsJokerZz**; the download engine is adapted from UnityOrbisBridge. FPKGi's own credits apply to V2 as well:

- Original app creator: [Bucanero](https://github.com/bucanero)
- Original PKGi music: [nobodo](https://github.com/nobodo)
- Unity sources: [RetroGamer74](https://github.com/RetroGamer74) and [Lapy055](https://github.com/Lapy055)
- Members of the [OOSDK Discord](https://www.discord.com/invite/GQr8ydn): [TheMagicalBlob](https://github.com/TheMagicalBlob),
  [LightningMods](https://github.com/LightningMods), [Al-Azif](https://github.com/Al-Azif), Da Puppeh, Kernel Panic,
  lainofthewired and others.

Built with the [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain), with the
libraries from [bucanero/oosdk_libraries](https://github.com/bucanero/oosdk_libraries) (zlib, PolarSSL, curl) and
[ps4-libjbc](https://github.com/bucanero/ps4-libjbc), and the GPU shaders from
[Ioquake3-PS4](https://github.com/Mayo1970/Ioquake3-PS4). Game information in the optional metadata database comes
from [Wikidata](https://www.wikidata.org) (CC0) and [Wikipedia](https://www.wikipedia.org) (CC BY-SA 4.0, credited on
screen), see [docs/METADATA-DB.md](docs/METADATA-DB.md). Fonts: Noto Sans (Google, SIL OFL), Noto Sans CJK
(Adobe/Google, SIL OFL), DejaVu Sans (Bitstream Vera licence). Full list and licences:
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## Licence

GNU General Public License v2.0, see [LICENSE](LICENSE). The bundled fonts and third-party components keep
their own licences, listed in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
