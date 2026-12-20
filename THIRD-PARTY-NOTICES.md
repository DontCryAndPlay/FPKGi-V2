# Third-party code, assets and licences

FPKGi V2 is released under the **GNU General Public License v2.0** (see `LICENSE`). It builds on and includes
the following work.

## Upstream projects

| Project | Author | Licence | Used for |
|---|---|---|---|
| [FPKGi](https://github.com/ItsJokerZz/FPKGi) | ItsJokerZz | GPL-2.0 | The original app: design, `config.json` and catalog formats, icon (`sce_sys/icon0.png`) and background (`sce_sys/pic0.png`). V2 is a rewrite based on FPKGi 1.10. |
| [UnityOrbisBridge](https://github.com/ItsJokerZz/UnityOrbisBridge) | ItsJokerZz | GPL-2.0 | `src/download.cpp` is adapted from its download engine; installer and sandbox calls follow its plugin. |

FPKGi in turn credits: Bucanero (original PKGi and app creator), nobodo (original PKGi music), RetroGamer74 and
Lapy055 (Unity sources) and members of the OOSDK Discord: TheMagicalBlob, LightningMods, Al-Azif, Da Puppeh,
Kernel Panic, lainofthewired and others.

## Build-time and linked code

| Component | Licence | Notes |
|---|---|---|
| [OpenOrbis PS4 Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain) v0.5.3 | GPL-3.0 (tools); LLVM Apache-2.0 with LLVM exception; bundled libraries under their own licences (musl libc, libc++, SDL2 zlib licence, stb) | Compiler, SDK libraries/headers linked into the app; `libc.prx`, `libSceFios2.prx` and `right.sprx` from its `src/modules` are packed into the package. They are copied from the toolchain at build time and are not stored in this repository. |
| [oosdk_libraries](https://github.com/bucanero/oosdk_libraries) by bucanero: zlib, PolarSSL 1.3.9, curl 7.64.1 | zlib licence; PolarSSL 1.3.x GPL-2.0-or-later; curl licence | Linked statically. `lib/libpolarssl-o2.a` is rebuilt from the PolarSSL 1.3.9 sources (tag `polarssl-1.3.9`). |
| [ps4-libjbc](https://github.com/bucanero/ps4-libjbc) (fork of sleirsgoevy/ps4-libjbc) | no licence file upstream | Linked statically (sandbox escape on already-jailbroken consoles). |
| stb_image, stb_truetype 1.24 by Sean Barrett | public domain / MIT | Provided by the toolchain on the console; copies in `tests/hostsmoke/include/` for host tests. |

## Assets

| Asset | Licence |
|---|---|
| `assets/fonts/NotoSans-Regular.ttf` (Noto Sans, Google) | SIL Open Font License 1.1, `LICENSE-NotoSans.txt` |
| `assets/fonts/NotoSans{JP,KR,SC,TC}-UI.otf` (subsets of Noto Sans CJK, Adobe/Google) | SIL Open Font License 1.1, `LICENSE-NotoSansCJK.txt` |
| `assets/fonts/DejaVuSans-Glyphs.ttf` (subset of DejaVu Sans plus two added glyphs; Bitstream Vera, Arev) | Bitstream Vera / DejaVu licence, `LICENSE-DejaVu.txt` |
| `third_party/ioq3-shaderbin/*.bin` (Piglet shader binaries from [Ioquake3-PS4](https://github.com/Mayo1970/Ioquake3-PS4), derived from ioquake3 / id Software) | GPL-2.0-or-later |
| `assets/lang/*.json` (translations) | GPL-2.0, same as the app |

## Not distributed

The PlayStation Store is queried at run time for game metadata (public web API); no Sony assets are shipped.
The optional metadata database (a separate project, `FPKGi-V2-metadata`) is built from Wikidata (CC0) and Wikipedia
(CC BY-SA 4.0, each description credited in its `description_source`, shown by the app under the text); it is not
part of this repository. Trailers play through the console's own AvPlayer library, resolved at run time; the
structure layouts used to call it follow those documented by [shadPS4](https://github.com/shadps4-emu/shadPS4)
(GPL-2.0-or-later). The
host test images use Ubuntu packages (g++, SDL2, mbedtls, libcurl) that are not part of the release.
