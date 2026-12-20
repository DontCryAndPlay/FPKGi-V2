#include "splash.hpp"
#include "gfx.hpp"
#include "log.hpp"
#include "render.hpp"

#include "assets.hpp"
#include "display.hpp"
#include "i18n.hpp"
#include "content.hpp"
#include "util.hpp"

static SDL_Window *s_window = nullptr;
static SDL_Renderer *s_renderer = nullptr;
static SDL_Texture *s_bg = nullptr;
static SDL_Texture *s_icon = nullptr;
static Font *s_font = nullptr;

static const int W = 1920, H = 1080, ICON = 300;

void SplashInit(SDL_Window *window, SDL_Renderer *renderer)
{
    s_window = window;
    s_renderer = renderer;

    SDL_Surface *base = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (base)
    {
        std::string why;
        const std::string &png = AssetData(ASSET_BACKGROUND);
        SDL_Surface *bg = DecodeImage(png.data(), png.size(), &why);
        SDL_Surface *conv = bg ? ((bg->w == W && bg->h == H) ? SDL_ConvertSurfaceFormat(bg, SDL_PIXELFORMAT_ARGB8888, 0)
                                                              : ScaleSurface(bg, W, H))
                               : nullptr;
        if (bg)
            SDL_FreeSurface(bg);
        else
            LogFmt(LOG_WARN, "Splash: background not decoded (%s), using a gradient.", why.c_str());
        for (int y = 0; y < H; y++)
        {
            uint32_t *row = (uint32_t *)((uint8_t *)base->pixels + y * base->pitch);
            const uint32_t *src = conv ? (const uint32_t *)((const uint8_t *)conv->pixels + y * conv->pitch) : nullptr;
            for (int x = 0; x < W; x++)
            {
                uint32_t r, g, b;
                if (src)
                {
                    uint32_t p = src[x];
                    r = ((p >> 16) & 0xFF) * 45 / 100;
                    g = ((p >> 8) & 0xFF) * 45 / 100;
                    b = (p & 0xFF) * 45 / 100;
                }
                else
                {
                    r = 6 + 10 * (H - y) / H;
                    g = 14 + 24 * (H - y) / H;
                    b = 40 + 40 * (H - y) / H;
                }
                row[x] = 0xFF000000 | (r << 16) | (g << 8) | b;
            }
        }
        if (conv)
            SDL_FreeSurface(conv);
        s_bg = RCreateTextureFromSurface(renderer, base);
        if (s_bg)
            RSetTextureBlendMode(s_bg, SDL_BLENDMODE_NONE);
        SDL_FreeSurface(base);
    }

    if (AssetData(ASSET_ICON).empty())
        ReloadAsset(ASSET_ICON, "/user/appmeta/PKGI13337/icon0.png"); // readable once out of the sandbox
    const std::string &iconPng = AssetData(ASSET_ICON);
    std::string why;
    SDL_Surface *icon = DecodeImage(iconPng.data(), iconPng.size(), &why);
    if (!icon)
    {
        LogFmt(LOG_WARN, "Splash: icon not decoded (%zu bytes): %s", iconPng.size(), why.c_str());
        return;
    }
    LogFmt(LOG_INFO, "Splash: icon decoded %dx%d from %zu bytes", icon->w, icon->h, iconPng.size());
    SDL_Surface *scaled = ScaleSurface(icon, ICON, ICON);
    SDL_FreeSurface(icon);
    if (!scaled)
    {
        LogFmt(LOG_WARN, "Splash: icon scale failed: %s", SDL_GetError());
        return;
    }
    s_icon = RCreateTextureFromSurface(renderer, scaled);
    SDL_FreeSurface(scaled);
    if (s_icon)
        RSetTextureBlendMode(s_icon, SDL_BLENDMODE_BLEND);
    else
        LogFmt(LOG_WARN, "Splash: icon texture failed: %s", SDL_GetError());
}

void SplashLoadFont()
{
    if (s_font || !s_renderer)
        return;
    Font *font = new Font();
    font->SetRenderer(s_renderer);
    if (font->LoadMemory(AssetData(ASSET_FONT)))
    {
        s_font = font;
        s_font->SetExtraMemory(I18nCjkFontData());
    }
    else
        delete font;
}

void SplashShow(const char *status, double progress, bool spinner)
{
    if (!s_renderer)
        return;
    if (s_bg)
        RRenderCopy(s_renderer, s_bg, nullptr, nullptr);
    else
    {
        RSetRenderDrawColor(s_renderer, 8, 20, 50, 255);
        RRenderClear(s_renderer);
    }

    int iy = 260;
    if (s_icon)
    {
        SDL_Rect dst = {(W - ICON) / 2, iy, ICON, ICON};
        RRenderCopy(s_renderer, s_icon, nullptr, &dst);
    }
    else
        FillRect(s_renderer, (W - ICON) / 2, iy, ICON, ICON, RGBA(20, 60, 130));

    if (s_font)
    {
        s_font->DrawCentered(s_renderer, W / 2, iy + ICON + 30, "FPKGi V2", 56, RGBA(240, 241, 246));
        s_font->DrawCentered(s_renderer, W / 2, iy + ICON + 120, T(status ? status : "Loading..."), 28, RGBA(165, 171, 188));
    }

    int bw = 600, bx = (W - bw) / 2, by = iy + ICON + 180;
    if (progress < 0)
        progress = 0;
    if (progress > 1)
        progress = 1;
    FillRect(s_renderer, bx, by, bw, 8, RGBA(45, 50, 64));
    FillRect(s_renderer, bx, by, (int)(bw * progress), 8, RGBA(0, 140, 255));
    if (spinner)
        DrawSpinner(s_renderer, W / 2, by + 70, 56, RGBA(230, 236, 250));

    PresentFrame(s_window);
}

void SplashDone()
{
    if (s_bg)
        RDestroyTexture(s_bg);
    if (s_icon)
        RDestroyTexture(s_icon);
    s_bg = s_icon = nullptr;
}

bool SplashLoadCatalog()
{
    int64_t start = NowMs();
    StartCatalogLoad(); // joinable thread
    const int64_t kMaxWaitMs = 120000;
    while (!CatalogLoaded() && NowMs() - start < kMaxWaitMs)
    {
        int64_t frameStart = NowMs();
        std::string status = CatalogStatus();
        SplashShow(status.c_str(), 0.8 + 0.18 * CatalogProgress(), true);
        SDL_PumpEvents();
        int64_t spent = NowMs() - frameStart;
        if (spent < 33)
            SDL_Delay((Uint32)(33 - spent));
    }
    if (!CatalogLoaded())
    {
        LogFmt(LOG_WARN, "Catalog still loading after %lld ms: the UI starts on its loading screen.", (long long)kMaxWaitMs);
        return false;
    }
    JoinCatalogLoad();
    SplashShow("Ready", 1.0);
    LogFmt(LOG_INFO, "Catalog loaded during the splash in %lld ms.", (long long)(NowMs() - start));
    return true;
}
