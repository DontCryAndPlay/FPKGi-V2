#pragma once

#include <string>

// Everything the app reads from /app0, loaded into memory before the jailbreak: once the
// process runs with the real root vnode, the sandbox's /app0 mount is no longer reachable.
enum AssetId
{
    ASSET_BACKGROUND,
    ASSET_ICON,
    ASSET_FONT,
    ASSET_GLYPH_FONT,
    ASSET_DEFAULT_ICON, // the console's download list icon for packages without a cover (installer.cpp)
    ASSET_CA_BUNDLE,    // the CA certificates HTTPS verifies against (main.cpp writes them out for curl, tls.hpp)
    ASSET_COUNT
};

void PreloadAssets();
const std::string &AssetData(AssetId id); // empty if it couldn't be read
bool ReadAssetFile(const char *path, std::string &out); // logs size or failure
bool ReloadAsset(AssetId id, const char *path);          // replace an asset from another path
