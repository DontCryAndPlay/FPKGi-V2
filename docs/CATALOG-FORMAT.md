# Catalog format

A catalog is a JSON file listing packages you can install. FPKGi V2 reads the same files as FPKGi 1.x and
accepts extra optional attributes (game information: description, genres, screenshots, trailers...). FPKGi 1.x
ignores the extras, so one file works with both apps. Everything is stored on the console under
`/user/data/FPKGi/`.

## Where catalogs come from

For each content kind (`GAMES`, `UPDATES`, `DLC`, `APPS`, `DEMOS`, `HOMEBREW`, `EMULATORS`, `THEMES`, `PS1`,
`PS2`, `PSP`, `PS5`) the app loads, in this order:

1. the PKG portal (only if `portalHost` is set, see [PORTAL.md](PORTAL.md)),
2. the URL in `config.json` `PREFERENCES.CONTENT_URLS.<kind>`, if `populateViaWeb` is on,
3. the local file `/user/data/FPKGi/ContentJSONs/<KIND>.json` (`GAMES.json`, `UPDATES.json`, `DLC.json`...).

If one source does not answer, the next one is used. The kind of a package is the file (or URL) it comes from,
not a field of the entry.

## File layout

```json
{
  "DATA": {
    "<direct download URL of the .pkg>": { "<attribute>": "<value>", "...": "..." }
  }
}
```

The key of every entry is the direct download URL of the `.pkg` (http or https; servers that support range
requests are downloaded with several connections). An entry needs a URL and a `name`; entries without them are
skipped. Attributes whose value is `null` count as absent. Unknown attributes are ignored.

## Attributes

"Base" attributes are the ones FPKGi 1.x uses. "V2" attributes are optional extras that only FPKGi V2 reads.
A **language object** is `{"en": ..., "es": ..., "pt-BR": ...}` with any of the language codes of the app
(`en es fr de it pt-PT pt-BR ru pl nl tr ja ko zh-Hans zh-Hant`); a column marked "language object: yes" accepts
either a plain value or such an object.

| Attribute | Set | Type | Language object | Example | Notes |
|---|---|---|---|---|---|
| *(key)* | Base | string, URL | no | `"https://example.com/files/Space.Farmers_CUSA00000_v1.00.pkg"` | Direct download link. Make it stable: it is also the identity of the entry. |
| `title_id` | Base | string | no | `"CUSA00000"` | Upper-cased. Groups a game with its updates and DLC. |
| `region` | Base | string or `null` | no | `"EUR"` | `USA`, `JAP`, `EUR`, `ASIA`; `ALL`, `UNK`, `???` or empty means region free. Also accepted: `US`, `EU`, `JP`, `JPN`, `AS`. Matched against `FILTERING.REGIONS`. |
| `name` | Base | string | no | `"Space Farmers"` | Title shown in the lists. A leading `[UPD v1.18]`, `[DLC]`, `[APP]` tag (FPKGi 1.x lists) is hidden. Required. |
| `version` | Base | string or `null` | no | `"01.00"` | Package version; used to decide which update is needed. |
| `release` | Base | string or `null` | no | `"11-15-2014"` | Release date text, `MM-DD-YYYY`. Shown only when `release_date` is absent. |
| `size` | Base | number (bytes) | no | `1000000000` | Make it exact: it is used for the free-space check. |
| `min_fw` | Base | string or `null` | no | `"5.05"` | Minimum firmware. An update with a `[x.yy]` tag in its file name is also treated as needing that firmware. |
| `cover_url` | Base | string, URL or `null` | no | `"https://example.com/covers/space-farmers.png"` | Cover image, PNG or JPEG. |
| `content_id` | V2 | string | no | `"EP0000-CUSA00000_00-EXAMPLEGAME00001"` | 36 characters, upper-cased. Used for the PlayStation Store lookup and to detect installed DLC. |
| `description` | V2 | string | yes | `{"en": "Run a farm...", "es": "Dirige una granja..."}` | Plain text or HTML (tags stripped, `<br>`, `<p>`, `<li>` become line breaks, entities decoded); cut at 3000 bytes. |
| `description_source` | V2 | object | yes (by the key of `description`) | `{"source": "Wikipedia", "license": "CC BY-SA 4.0", "url": "https://en.wikipedia.org/wiki/..."}` | Credit of the description: shown under it as "Source: Wikipedia, CC BY-SA 4.0". Use it when the text needs attribution. Either one object, or one object per language key of `description`. |
| `genres` | V2 | array of strings, or `"A, B"` | yes | `["Simulation", "Farming"]` | At most 4 are used; duplicates dropped. Also feeds the genre filter. |
| `publisher` | V2 | string | yes | `"Example Games"` | |
| `developer` | V2 | string | yes | `"Example Studio"` | Shown only when different from the publisher. |
| `release_date` | V2 | string | no | `"2014-11-15"` | `YYYY-MM-DD` (an ISO date-time is accepted and cut to the day). Preferred over `release`. |
| `age_rating` | V2 | string | yes | `"PEGI 3"`, `"ESRB Mature"` | Drawn as a coloured badge (green, orange, red, grey) and used by the age filter. |
| `age_descriptors` | V2 | array of strings, or `"A, B"` | yes | `["Violence", "In-Game Purchases"]` | At most 6. Shown dim under the description. |
| `star_rating` | V2 | number, above 0 up to 5 | no | `4.3` | Users' average. Used by the rating filter. |
| `rating_count` | V2 | integer | no | `2310` | Number of votes; only shown together with `star_rating`. |
| `players` | V2 | string | yes | `"1-4"` | Offline players: `"1"`, `"1-4"`. Feeds the players filter. |
| `features` | V2 | array of strings, or `"A, B"` | yes | `["Online play optional", "PS4 Pro Enhanced"]` | Short lines, at most 8. Online, co-op and VR modes are found in them by keyword for the filters. |
| `screenshots` | V2 | array of URLs | yes | `["https://example.com/s1.jpg"]` | At most 4 are used (`http`/`https` only). Keep them small, about 480 px wide: they are thumbnails. |
| `screenshots_large` | V2 | array of URLs | yes | `["https://example.com/s1-big.jpg"]` | Optional bigger copies for the full-screen viewer, in the same order as `screenshots` (`""` = none for that one). |
| `videos` | V2 | array of objects or URLs | no | `[{"url": "https://example.com/t.mp4", "width": 1920, "height": 1080, "duration": 95.5, "size": 41234567}]` | Trailers, MP4 (H.264 + AAC) over http(s) with range requests. At most 4; the "Trailer" button plays the first. `width`, `height`, `duration` (seconds) and `size` (bytes) are optional. |

Every V2 attribute is optional and sits next to the base ones. For each field of the details page the **first
source that has it wins**: the catalog entry, then the metadata database, then the PlayStation Store (see
[METADATA-DB.md](METADATA-DB.md)). When the entry already has `description`, `genres`, `publisher`,
`release_date`, `age_rating`, `age_descriptors`, `star_rating`, `players`, `features` and `screenshots`, nothing is
fetched for it. `videos` only come from the catalog; `developer` and `description_source` from the catalog or the
metadata database (the store has neither); for `screenshots_large` the viewer otherwise asks the image server for
a 1280 px copy of a store screenshot (URLs with `w=480`).

Language pick for a language object: the exact code of the UI language, then its base language (`pt` for
`pt-BR`), any `pt-*`, `en`, then the first entry.

## Full example

```json
{
  "DATA": {
    "https://example.com/files/Space.Farmers_CUSA00000_v1.00_%5B5.05%5D.pkg": {
      "title_id": "CUSA00000",
      "region": "EUR",
      "name": "Space Farmers",
      "version": "01.00",
      "release": "11-15-2014",
      "size": 1000000000,
      "min_fw": "5.05",
      "cover_url": "https://example.com/covers/space-farmers.png",

      "content_id": "EP0000-CUSA00000_00-EXAMPLEGAME00001",
      "description": {
        "en": "Run a farm on a distant planet. Plant, harvest and trade with your neighbours.",
        "es": "Dirige una granja en un planeta lejano. Siembra, cosecha y comercia con tus vecinos."
      },
      "description_source": {
        "en": {"source": "Wikipedia", "license": "CC BY-SA 4.0", "url": "https://en.wikipedia.org/wiki/Space_Farmers"}
      },
      "genres": {"en": ["Simulation", "Farming"], "es": ["Simulación", "Agricultura"]},
      "publisher": "Example Games",
      "developer": "Example Studio",
      "release_date": "2014-11-15",
      "age_rating": "PEGI 3",
      "age_descriptors": {"en": ["In-Game Purchases"], "es": ["Compras dentro del juego"]},
      "star_rating": 4.3,
      "rating_count": 2310,
      "players": "1-2",
      "features": {"en": ["Online play optional", "PS4 Pro Enhanced"], "es": ["Juego online opcional", "Mejorado para PS4 Pro"]},
      "screenshots": ["https://example.com/shots/1-480.jpg", "https://example.com/shots/2-480.jpg"],
      "screenshots_large": ["https://example.com/shots/1-1280.jpg", "https://example.com/shots/2-1280.jpg"],
      "videos": [
        {"url": "https://example.com/trailers/space-farmers.mp4", "width": 1920, "height": 1080, "duration": 95.5, "size": 41234567}
      ]
    }
  }
}
```

FPKGi 1.x reads the same entry and only uses the first eight attributes. A minimal entry that works in both apps
is the first eight attributes alone (the example in the [README](../README.md)).

## Updates and DLC

Updates and DLC use the same attributes in `UPDATES.json` and `DLC.json`, with the same `title_id` as their game
(DLC may also carry `content_id`, which is how installed DLC is recognised). An update's `version` and `min_fw`
(or the `[x.yy]` tag in its file name) drive the update evaluation: needed, recommended, installed, not needed,
backport, duplicate or blocked for the console's firmware. DLC and themes use catalog attributes only; no
metadata is fetched for them.
