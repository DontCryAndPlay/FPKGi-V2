#include "assets.hpp"
#include "log.hpp"

#include <stdio.h>

#ifndef APP0_DIR
#define APP0_DIR "/app0"
#endif

static std::string s_assets[ASSET_COUNT];
// Alternatives in order. sce_sys/icon0.png may not be visible under /app0 on console (the splash
// showed no icon), so a copy ships in assets/images; the installed one in /user/appmeta is only
// readable after the jailbreak (SplashInit retries it).
static const char *kPaths[ASSET_COUNT][3] = {
    {APP0_DIR "/assets/images/background.png", nullptr, nullptr},
    {APP0_DIR "/assets/images/icon0.png", APP0_DIR "/sce_sys/icon0.png", nullptr},
    {APP0_DIR "/assets/fonts/NotoSans-Regular.ttf", nullptr, nullptr},
    {APP0_DIR "/assets/fonts/DejaVuSans-Glyphs.ttf", nullptr, nullptr},
    {APP0_DIR "/assets/images/default_icon.png", nullptr, nullptr},
    {APP0_DIR "/assets/misc/cacert.pem", nullptr, nullptr},
};

bool ReadAssetFile(const char *path, std::string &out)
{
    out.clear();
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        LogFmt(LOG_ERROR, "Asset %s: can't open", path);
        return false;
    }
    char buf[16 * 1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, n);
    fclose(f);
    LogFmt(LOG_INFO, "Asset %s: %zu bytes", path, out.size());
    return !out.empty();
}

void PreloadAssets()
{
    for (int i = 0; i < ASSET_COUNT; i++)
        for (int k = 0; k < 3 && kPaths[i][k]; k++)
            if (ReadAssetFile(kPaths[i][k], s_assets[i]))
                break;
}

const std::string &AssetData(AssetId id)
{
    return s_assets[id];
}

bool ReloadAsset(AssetId id, const char *path)
{
    return ReadAssetFile(path, s_assets[id]);
}
