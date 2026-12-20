# Game metadata: sources, database format, cache

The details page of a game shows genres, publisher, developer, release date, age rating, players, users' star
rating, feature lines, a description, up to four screenshots (with a full-screen viewer) and a trailer. The same
data feeds the [search and filters](USING.md#search-and-filters). For every field, the **first source that has it
wins**:

1. the **catalog** entry itself (attributes listed in [CATALOG-FORMAT.md](CATALOG-FORMAT.md)),
2. a **metadata database**: static JSON files you host (`APPLICATION.metadataUrl`, off by default),
3. the **PlayStation Store** web API (Settings, "Fetch info from PlayStation Store", `APPLICATION.storeMetadata`, on by default).

Metadata is fetched only when a details page is opened (one background thread, queue of 4 pages), never for the
whole list. DLC and themes use catalog attributes only.

## 2. Metadata database

`GET <metadataUrl>/<TITLE_ID>.json`, for example a GitHub repository served raw
(`https://raw.githubusercontent.com/<owner>/<repo>/main/titles`). 404 or 410 means "nothing". The companion
project **FPKGi-V2-metadata** generates such a database every week from open sources (see "Attribution" below)
and has its own documentation. Schema (same attribute rules as the catalog; text fields and lists can be plain
values or per-language objects):

```json
{
  "title_id": "CUSA25359",
  "content_id": "EP4399-CUSA25359_00-FARMINGSIMULAT22",
  "updated": "2026-12-18",
  "wikidata": "Q106764192",
  "genres": {"en": ["Simulation"], "es": ["Videojuego de simulación"], "pt": ["..."], "pt-BR": ["..."]},
  "publisher": "Giants Software",
  "developer": "Giants Software",
  "release_date": "2021-11-22",
  "age_rating": "PEGI 3",
  "age_descriptors": {"en": ["Violence"]},
  "star_rating": 4.1,
  "rating_count": 2310,
  "players": "1",
  "features": {"en": ["Online play optional"]},
  "description": {"en": "..", "es": ".."},
  "description_source": {"en": {"source": "Wikipedia", "title": "..", "url": "https://en.wikipedia.org/wiki/..",
                                "revision": 1381496188, "license": "CC BY-SA 4.0", "license_url": ".."}}
}
```

- `features` are English only (the app matches them by keyword in all languages for the filters).
- `screenshots` are not published by the generator (store images are the publisher's); a database may still list
  them.
- Portuguese: `pt` serves Portuguese in general, `pt-BR` appears only where it differs. pt-PT uses `pt`, pt-BR
  uses `pt-BR` then `pt`, then English.
- `wikidata` is informational. `content_id` is also used for the store lookup.
- An example file is in `tests/metadata/CUSA25359.json`.

### Index for the filters

`GET <metadataUrl>/index.json`: one small file with the filterable facts of every title, so the lists can be
filtered without a request per game. The app downloads it at most once a day (on entering the lists or opening
the filters), keeps it as `meta/index.json`, and keeps the old copy if a download fails.

```json
{"version": 1, "updated": "2026-12-18",
 "titles": {"CUSA05179": {"genres": ["Action", "Shooter"], "rating": 4.32, "rating_count": 51309,
                          "age_rating": "PEGI 18", "players": "1-4", "features": ["online", "coop", "vr"]}}}
```

`genres` may be per language. `features` tokens: `online`, `online_required`, `coop`, `vr`, `vr_required` (free
text lines also work); an empty list counts as unknown.

## 3. PlayStation Store lookup

The app asks the store web site's public GraphQL endpoint (persisted query `metGetProductById`, plus
`wcaProductStarRatingRetrive` for the stars) with the game's content id and a locale derived from the content
id's region and the UI language, at most 3 requests per game. No login or account is used.

- `EP` (Europe): `es-es, fr-fr, de-de, it-it, pt-pt, nl-nl, pl-pl, ru-ru, tr-tr` or `en-gb`, then `en-gb`, `en-se`
- `UP` (USA): `en-us, es-mx, fr-ca, pt-br`, then `en-us`, `en-ca`
- `JP`: `ja-jp`; `HP` (Asia): `en-hk, zh-hant-hk, zh-hans-hk, ko-kr`, then `en-hk`, `en-sg`

From the answer the app takes the description, genres, publisher, release date, age rating and its descriptors,
the number of offline players, the feature lines ("PS4 Pro Enhanced", "Online play optional"...), up to four
screenshots and the star rating.

The content id comes from the catalog (`content_id`), the metadata DB, the installed `/user/app/<id>/app.pkg`, a
content id inside the package URL, or the first 128 bytes of the package (one `Range` request). Placeholder ids
(homebrew with an all-zero label) are never looked up and delisted ids simply return nothing. After one request
without any HTTP answer (no network, DNS or TLS failure) no more store lookups are made in that session. Sony may
change the persisted-query hashes when it redeploys the site; then store lookups fail ("unexpected answer" in
the debug log) and sources 1 and 2 keep working. With the setting off, the store is never contacted.

## Attribution and licences

- **Wikidata** facts (genres, publisher, developer, release date, age rating, players) in the FPKGi-V2-metadata
  database are CC0.
- **Wikipedia** descriptions in that database are CC BY-SA 4.0 adaptations (first paragraph, plain text, cut at
  3000 bytes). Every one carries a `description_source` with the article URL, the revision and the licence, and
  FPKGi V2 **always shows the credit under the text** ("Source: Wikipedia, CC BY-SA 4.0", translated). If you put
  a Wikipedia-derived description in your own catalog, add the same `description_source`.
- Store texts are not credited in the app and the generator never publishes them.
- Star ratings and feature lines are facts taken from the store's public data. This project is not affiliated with
  Sony, publishers or Wikimedia.

## Cache

Everything is under `/user/data/FPKGi/meta/`:

| File | What |
|---|---|
| `<TITLE_ID>.<lang>.json` | A game's merged metadata in the UI language: valid 30 days when something was found, 1 day when not; network failures are not cached. A different `metadataUrl`, or the store switched on after a fetch without it, fetches again. |
| `ages.txt` | `TITLE_ID<TAB>rating`, so list rows can show the age badge without fetching. |
| `filters.txt` | One line per game seen on a details page (genres, rating, age, players, features) for the filters. |
| `index.json`, `index.url` | The downloaded filter index and the `metadataUrl` it came from. |

Deleting the folder is always safe; it is rebuilt as you browse.

## Age rating colours

PEGI 3/7 and ESRB E/E10+ green; PEGI 12/16 and ESRB T orange; PEGI 18 and ESRB M/AO red; ESRB RP and unknown
grey. Other systems by number (below 12 green, 12-16 orange, 17 and over red); CERO A green, B/C orange, D/Z red.
