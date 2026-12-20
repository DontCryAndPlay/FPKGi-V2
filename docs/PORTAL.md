# PKG portal (optional)

A portal is a web server of your own that serves the catalogs to authorised consoles only. FPKGi V2 has no
built-in portal: with `PREFERENCES.APPLICATION.portalHost` empty (the default) the feature is off and the
"Use PKG portal" setting is hidden. Set it to your host name (no scheme, path or port) to enable it.

## What the app does

- Catalogs are requested from `https://<portalHost>/c/<games|updates|dlc|apps>.json`.
- Requests to that host (and only that host, the key is never sent elsewhere) carry:

  | Header | Value |
  |---|---|
  | `X-FPKGi-Device` | first 32 hex characters of HMAC-SHA256 (key `FPKGi-device-v1`) of the 16-byte OpenPSID |
  | `X-FPKGi-Key` | 64 hex characters of the 32 random bytes stored in `/data/FPKGi/device.key` (created on first use) |
  | `User-Agent` | `FPKGi/<version> (FW <x.yy>)` |

- Package and cover URLs inside those catalogs are public or signed and need no headers. A pkg link answering
  403 makes the app request the catalog again and retry with the new URL (matched by the stable part of the signed
  path `/c/d/<device>/<expiry>/<signature>/<path>`).
- A 403 on a catalog is shown on screen; error bodies look like `{"error": "<token>", "device": "ABCD1234"}`
  with tokens `missing_identification`, `pending`, `revoked`, `key_mismatch`, `invalid_link`.
- If the portal does not answer or refuses, it is not asked again during that load; the app falls back to
  `CONTENT_URLS` or the local files.

`device.key` is a secret of the console: never publish it.
