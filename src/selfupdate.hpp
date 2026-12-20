#pragma once

#include <stdint.h>
#include <string>

// Signed self-update of FPKGi V2 (off unless config.json APPLICATION.selfUpdate is true; source: the GitHub
// releases, or APPLICATION.updateUrl). See DECISIONS.md for the manifest format.

#define SELF_CONTENT_ID "ED1633-PKGI13337_00-0000000000000000"
#define SELF_VERSION "2.00"
#define SELF_UPDATE_PKG "/data/FPKGi/update.pkg"
// Default source: the signed manifest.json of the latest GitHub release (the release workflow attaches it).
// github.com answers with redirects to the asset storage host; HttpFetch follows them.
#define SELF_UPDATE_DEFAULT_URL "https://github.com/DontCryAndPlay/FPKGi-V2/releases/latest/download/manifest.json"
// APPLICATION.updateUrl when set, else SELF_UPDATE_DEFAULT_URL.
std::string SelfUpdateUrl();

struct UpdateManifest
{
    std::string version;
    std::string url;
    std::string sha256Hex; // lowercase hex of the .pkg
    uint64_t size = 0;
    std::string notes;
};

// The exact bytes that are signed: every field the update dialog shows, the notes included.
std::string ManifestPayload(const UpdateManifest &m);

// Parses the manifest JSON and checks its ECDSA P-256 / SHA-256 signature against the embedded
// public key (or publicKeyPem when given, for tests). Nothing unsigned is ever accepted.
bool VerifyManifest(const std::string &json, UpdateManifest &out, std::string &error, const char *publicKeyPem = nullptr);

bool Sha256File(const std::string &path, std::string &hexOut);

// Background check at start-up; the UI polls SelfUpdateTake() once it is done.
void StartSelfUpdateCheck(bool manual);
bool SelfUpdateTake(UpdateManifest &out, std::string &message); // true once per finished check
