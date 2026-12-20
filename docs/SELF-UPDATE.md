# Signed self-update and releases

## What the app does

Off by default. Turn it on in Settings, Advanced, "App updates (signed)" (`PREFERENCES.APPLICATION.selfUpdate: true`,
and `enableUpdates` must not be `false`); the app then looks for an update at start. "Check for app update now" in
the same group asks once, whatever the setting.

The app asks the **latest GitHub release** of this project, `https://github.com/DontCryAndPlay/FPKGi-V2/releases/latest/download/manifest.json`
(no API call, no token; GitHub redirects to the asset host and the app follows it). `PREFERENCES.APPLICATION.updateUrl`
replaces that URL if you publish your own manifest. No release yet, or a release without `manifest.json`, shows
"Update check failed (HTTP 404)".

Manifest (JSON):

```json
{"version": "2.01", "pkg_url": "https://.../FPKGi-V2_2.01.pkg", "sha256": "<64 lowercase hex>",
 "size": 15400960, "notes": "...", "signature": "<base64>"}
```

The signature is ECDSA P-256 over the SHA-256 of the exact bytes
`"FPKGi-V2-update\n<version>\n<pkg_url>\n<sha256>\n<size>\n"`, base64 of the DER signature. The public key is
compiled into `src/selfupdate.cpp`; the private key is **never** in the repository (see below).

Flow: a manifest that does not verify is ignored (and logged). If its version is greater than the running one
(`SELF_VERSION`), the app asks. It downloads the package to `/data/FPKGi/update.pkg` with its own engine and
checks size, magic, content id and SHA-256 against the signed manifest; on any mismatch it deletes the file and
does not install. Otherwise it installs with the configured method and deletes `update.pkg`.

Every release publishes its manifest and its `pkg_url` points at that release's package asset, so the default URL
above always finds the newest version. A fork can point `updateUrl` at its own releases the same way
(`https://github.com/<owner>/<repo>/releases/latest/download/manifest.json`) and must embed its own public key.

## Releases (GitHub Actions)

`.github/workflows/build.yml` runs on every push to `master`. The `build` job (read-only, no secret) prepares the
toolchain, runs `tests/run_tests.sh`, builds and validates the package and uploads it with its sha256. If the version
in `build.sh` has no release yet, the `release` job (the only one that sees the signing key; it runs no build script)
then checks that artifact, signs the manifest and creates the release `v<version>` with:

- `FPKGi-V2_<version>.pkg`
- `FPKGi-V2_<version>.pkg.sha256` (`sha256sum -c` format)
- `manifest.json` (signed, only when the signing secret exists)

To publish a new version: change `VERSION` in `build.sh` and `SELF_VERSION` in `src/selfupdate.hpp` (the workflow
refuses to run if they differ), then push to `master`. If the release already exists the workflow only builds
and uploads the package as a workflow artifact.

### Signing secret and `release` environment

Create an environment called `release` (Settings > Environments) with at least one required reviewer: the `release`
job waits for that approval before it can read the secret. Store the secret in that environment, not in the repository.

| Secret | Content |
|---|---|
| `UPDATE_SIGNING_KEY` | PEM text of the ECDSA P-256 **private** key whose public half is in `src/selfupdate.cpp` (a PKCS#8 `PRIVATE KEY` or an `EC PRIVATE KEY` PEM block, multi-line). |

The workflow verifies the new signature with the public key in the source before publishing; if the secret
belongs to another key the run fails instead of publishing an update that no console would accept. `GITHUB_TOKEN`
(automatic, `contents: write` in the `release` job only) creates the release. Generate a new key pair with
`openssl ecparam -name prime256v1 -genkey -noout | openssl pkcs8 -topk8 -nocrypt -out key.pem` and
`openssl pkey -in key.pem -pubout`, then update the key in `src/selfupdate.cpp` (consoles running older builds
only accept updates signed by the old key).

Without the secret the release is still created (package and checksum) but has no `manifest.json`, so installed
copies will not see it.
