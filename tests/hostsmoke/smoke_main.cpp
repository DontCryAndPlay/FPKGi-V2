// Host smoke run: drives the real UI with scripted pad buttons and saves a BMP per step.
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

#include "../../src/config.hpp"
#include "../../src/i18n.hpp"
#include "../../src/content.hpp"
#include "../../src/ui.hpp"
#include "../../src/splash.hpp"
#include "../../src/assets.hpp"
#include "../../src/util.hpp"

namespace
{
struct Step
{
    int button;        // -1: none
    int waitMs;        // after pressing
    const char *shot;  // nullptr: no screenshot
};
// buttons: 0 X, 1 O, 2 Square, 3 Triangle, 4 L1, 5 R1, 9 Options, 13 up, 14 down, 17 touchpad
const Step kSteps[] = {
    {-1, 2500, "00_welcome"},
    {0, 600, "01_games"},
    {14, 300, nullptr}, {14, 300, "02_games_cursor"},
    {100, 250, nullptr}, {101, 500, "02b_stick_down_once"}, // one short push down: exactly one row
    {2, 1200, "03_details_game"},
    {2, 600, "03b_details_advanced"},
    {1, 300, nullptr},
    {5, 1500, "04_updates"},
    {0, 1500, "05_game_updates"},
    {14, 300, nullptr},
    {3, 1200, "06_details_update"},
    {1, 300, nullptr},
    {2, 500, "07_confirm_needed"},
    {1, 300, nullptr}, {1, 300, nullptr},
    {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr},
    {0, 1500, "08_game_updates_readyornot"},
    {1, 300, nullptr},
    {5, 1500, "09_dlcs"},
    {0, 1500, "10_game_dlc"},
    {2, 500, "11_confirm_all_dlc"},
    {1, 300, nullptr}, {1, 300, nullptr},
    {5, 1500, "12_all"},
    {17, 800, "13_downloads"},
    {1, 300, nullptr},
    {9, 500, "14_settings"},
    {14, 200, nullptr}, // Storage (Downloads section: Downloads, Storage, Delete partial file)
    {0, 500, "15_storage"},
    {1, 300, nullptr},
    // Down to the Regions row (after Delete partial, Installation x3, UI style, Language): its checklist, untick down to the
    // last region (refused, toast), tick USA again, Apply.
    {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr},
    {14, 200, nullptr},
    {0, 500, "14d_regions_list"},
    {0, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {0, 200, nullptr}, {14, 200, nullptr}, {0, 200, nullptr},
    {13, 200, nullptr}, {13, 200, nullptr}, {0, 500, "14e_regions_last_kept"},
    {14, 200, nullptr}, {14, 200, nullptr}, {0, 200, nullptr}, {14, 200, nullptr},
    {0, 500, "14f_settings_regions_set"},
    // Down to the Advanced title (Hide installed, Sort by, Sort order, Fetch info, Reload content), unfold it, then to its last row.
    {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr},
    {0, 500, "14b_settings_advanced"},
    {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {14, 200, nullptr},
    {14, 200, nullptr}, {14, 200, nullptr}, // 8 rows: Renderer ... Debug mode
    {-1, 500, "14g_settings_advanced_end"},
    {14, 200, nullptr},
    {0, 500, "16_controls_credits"},
    {1, 300, nullptr}, {1, 300, nullptr},
    {1, 100, nullptr},
    {1, 500, "17_exit_confirm"},
    {0, 300, nullptr},
};
// Shorter tour for the language runs: first-run help, list, details, settings (Language row), tabs.
const Step kQuickSteps[] = {
    {-1, 2500, "00_welcome"},
    {0, 600, "01_games"},
    {14, 300, nullptr}, {14, 300, "02_games_cursor"},
    {2, 1200, "03_details_game"},
    {2, 600, "03b_details_advanced"},
    {1, 300, nullptr},
    {9, 500, "14_settings"},
    {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, // Language row
    {14, 200, "14c_settings_language"},
    {1, 300, nullptr},
    {5, 1500, "04_updates"},
    {0, 1500, "05_game_updates"},
    {14, 300, nullptr},
    {3, 1200, "06_details_update"},
    {1, 300, nullptr}, {1, 300, nullptr},
    {5, 1500, "09_dlcs"},
};
// Changes the language from Settings while the UI runs (Left on the Language row: auto -> zh-Hant -> zh-Hans -> ko -> ja ->
// en...), so the CJK fonts are swapped and the text redrawn live.
const Step kSwitchSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {9, 500, "30_switch_settings_en"},
    {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, // Language row
    {15, 600, "31_switch_zh-Hant"},
    {15, 600, "32_switch_zh-Hans"},
    {15, 600, "33_switch_ko"},
    {15, 600, "34_switch_ja"},
    {15, 600, "35_switch_tr"},
    {16, 300, nullptr}, {16, 300, nullptr}, {16, 300, nullptr}, {16, 300, nullptr}, {16, 600, "36_switch_back_auto"},
    {1, 300, "37_switch_back_list"},
};
// Cycles the UI style live from Settings (Right on the UI style row: classic -> ps4 -> ps5 -> classic, twice, then Left
// back through them), so the theme backgrounds are rebuilt and freed while the UI runs.
const Step kThemeSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {9, 500, nullptr},
    {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, {14, 100, nullptr}, // UI style row
    {-1, 400, "40_theme_settings_classic"},
    {16, 600, "41_theme_ps4"},
    {16, 600, "42_theme_ps5"},
    {16, 600, "43_theme_classic"},
    {16, 400, nullptr}, {16, 400, nullptr}, {16, 400, nullptr},
    {15, 400, nullptr}, {15, 600, "44_theme_left_ps4"},
    {15, 600, "45_theme_back_classic"},
    {1, 300, "46_theme_back_list"},
};
// Game metadata: Killing Floor 2 from the (recorded) PlayStation Store, scrolled and full screen, then Farming
// Simulator 22 with the catalog's own fields.
const Step kMetaSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr},
    {2, 1800, "50_store_kf2"},
    {14, 300, nullptr}, {14, 400, "51_store_kf2_scrolled"},
    {3, 600, "52_store_kf2_full"},
    {3, 300, nullptr}, {1, 300, nullptr},
    {13, 300, nullptr}, {13, 300, nullptr},
    {2, 1200, "53_catalog_fs22"},
    {16, 300, nullptr}, // FS22 is queued: the focus starts on its related content, Right goes to the main button
    {16, 300, nullptr}, // Right again: its Trailer button
    {16, 500, "53b_fs22_shot_focus"}, // and once more: the screenshot thumbnails next to it
    {0, 800, "53c_fs22_shot_viewer"}, {16, 600, "53d_fs22_shot_viewer_next"},
    {1, 300, nullptr}, {15, 300, nullptr}, {15, 300, nullptr}, {15, 300, nullptr},
    {3, 800, "54_catalog_fs22_full"},
    {1, 300, nullptr}, {1, 300, nullptr},
    {-1, 500, "55_list_age_badges"},
};
// Related content: House Flipper (not installed: update + 4 DLCs) details block, its Choose... list, the dialog when it
// is queued and its checklist; 7 Days to Die (installed, pending update) and Cities: Skylines (up to date, DLCs) details.
const Step kRelatedSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr},
    {2, 1200, "60_details_related"},
    {15, 400, "61_details_related_focus"},
    {14, 300, nullptr}, {14, 300, nullptr},
    {0, 500, "62_details_choose"},
    {1, 300, nullptr},
    {16, 300, nullptr},
    {0, 600, "63_queue_dialog"},
    {14, 300, nullptr}, {14, 300, nullptr},
    {0, 500, "64_queue_choose"},
    {14, 300, nullptr}, {0, 400, "65_queue_choose_untick"},
    {1, 300, nullptr},
    {13, 300, nullptr}, {13, 300, nullptr}, {13, 300, nullptr},
    {2, 1200, "66_details_installed_update"},
    {1, 300, nullptr},
    {14, 300, nullptr},
    {2, 1200, "67_details_up_to_date_dlcs"},
    {1, 300, nullptr},
};
// Queueing with too little free space (the stub reports 5 GB in this run): the warning, then "Try anyway".
const Step kSpaceSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {14, 300, nullptr}, {14, 300, nullptr}, {14, 300, nullptr},
    {2, 1200, nullptr},
    {1, 300, nullptr},
    {16, 300, nullptr},
    {0, 600, nullptr},
    {0, 600, "70_space_warning"},
    {0, 800, "71_space_try_anyway"},
    {1, 300, nullptr},
};
// Search & filters: the filters screen, the built-in keyboard (the host has no IME dialog) typing "fl", the list
// searched, then genres (from the catalog and tests/hostsmoke/store/index.json), rating, age and modes together, the
// Updates tab under the same filters, and Circle clearing them.
const Step kFilterSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {3, 600, "80_filters_screen"},
    {0, 600, "81_keyboard"},
    {14, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {0, 300, nullptr},
    {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {0, 500, "82_keyboard_typed"},
    {19, 600, "83_filters_search"},
    {1, 800, "84_list_search"},
    {3, 500, nullptr}, {2, 400, nullptr},
    {14, 200, nullptr}, {0, 600, "85_genres"},
    {0, 400, "86_genres_ticked"}, {16, 200, nullptr}, {0, 500, nullptr},
    {14, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr},
    {14, 200, nullptr}, {16, 200, nullptr}, {16, 200, nullptr}, {16, 400, "87_filters_rating_age"},
    {14, 200, nullptr}, {0, 500, nullptr}, {14, 200, nullptr}, {14, 200, nullptr}, {0, 400, "88_modes"},
    {16, 200, nullptr}, {0, 600, "89_filters_all"},
    {1, 800, "90_list_filtered"},
    {5, 1200, "91_updates_filtered"},
    {4, 600, nullptr},
    {1, 800, "92_list_cleared"},
};
// Trailer: Farming Simulator 22's details, the Trailer button, the player (stub colour bars, drawn through the NV12
// conversion), its controls hidden after 3 s, paused, seeking, and back.
const Step kTrailerSteps[] = {
    {-1, 2500, nullptr},
    {0, 600, nullptr},
    {14, 300, nullptr}, {14, 300, nullptr},
    {2, 1200, nullptr},
    {16, 300, nullptr}, {16, 500, "56_details_trailer_focus"},
    {0, 1500, "57_player"},
    {-1, 3500, "58_player_no_controls"},
    {0, 600, "59_player_paused"},
    {5, 600, "60_player_seek"},
    {1, 800, "61_back_to_details"},
};
const Step *s_steps = kSteps;
size_t s_count = sizeof(kSteps) / sizeof(kSteps[0]);
size_t s_step = 0;
std::string s_prefix;
int64_t s_nextAt = 0;
bool s_pressed = false;
} // namespace

bool HostSmokeTick(SDL_Window *window)
{
    int64_t now = NowMs();
    if (s_step == 0 && s_nextAt == 0)
    {
        if (!CatalogLoaded())
            return true;
        s_nextAt = now; // start once the lists are in
    }
    if (now < s_nextAt)
        return true;
    if (s_step >= s_count)
        return false;

    const Step &st = s_steps[s_step];
    if (!s_pressed)
    {
        if (st.button == 100 || st.button == 101)
        {
            // Virtual pad (polled by the UI like on the console): 100 pushes the left stick down
            // (with some sideways noise and the right stick moving too), 101 lets it go.
            SDL_Joystick *pad = SDL_JoystickOpen(0);
            if (!pad)
                printf("virtual pad open: %s\n", SDL_GetError());
            if (pad)
            {
                bool push = st.button == 100;
                SDL_JoystickSetVirtualAxis(pad, 0, push ? 4000 : 0);
                SDL_JoystickSetVirtualAxis(pad, 1, push ? 30000 : 0);
                SDL_JoystickSetVirtualAxis(pad, 2, push ? 32000 : 0);
                if (SDL_JoystickSetVirtualAxis(pad, 3, push ? -32000 : 0) < 0)
                    printf("virtual axis: %s\n", SDL_GetError());
            }
        }
        else if (st.button >= 0)
        {
            SDL_Event ev;
            SDL_zero(ev);
            ev.type = SDL_JOYBUTTONDOWN;
            ev.jbutton.button = (Uint8)st.button;
            ev.jbutton.state = SDL_PRESSED;
            SDL_PushEvent(&ev);
            if (st.button >= 13 && st.button <= 16)
            {
                // As the PS4 SDL port does: the same d-pad press also arrives as a hat event.
                SDL_Event hat;
                SDL_zero(hat);
                hat.type = SDL_JOYHATMOTION;
                hat.jhat.value = st.button == 13 ? SDL_HAT_UP : st.button == 14 ? SDL_HAT_DOWN : st.button == 15 ? SDL_HAT_LEFT : SDL_HAT_RIGHT;
                SDL_PushEvent(&hat);
                SDL_Event centre = hat;
                centre.jhat.value = SDL_HAT_CENTERED;
                SDL_PushEvent(&centre);
            }
            SDL_Event up = ev;
            up.type = SDL_JOYBUTTONUP;
            up.jbutton.state = SDL_RELEASED;
            SDL_PushEvent(&up);
        }
        s_pressed = true;
        s_nextAt = now + st.waitMs;
        return true;
    }
    if (st.shot)
    {
        std::string path = std::string(HOSTSMOKE_OUT) + "/" + s_prefix + st.shot + ".bmp";
        SDL_SaveBMP(SDL_GetWindowSurface(window), path.c_str());
        printf("shot %s\n", path.c_str());
    }
    s_pressed = false;
    s_step++;
    return true;
}

int main()
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK) != 0)
    {
        printf("SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    // A virtual pad, so the UI's stick polling runs as on the console (the dummy window never has
    // focus, so background joystick input must be allowed).
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 18, 1) < 0)
        printf("virtual joystick: %s\n", SDL_GetError());
    SDL_Window *window = SDL_CreateWindow("FPKGi V2", 0, 0, 1920, 1080, 0);
    SDL_Surface *surface = SDL_GetWindowSurface(window);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    if (!window || !surface || !renderer)
    {
        printf("window/renderer: %s\n", SDL_GetError());
        return 1;
    }
    // HOSTSMOKE_GPU=1: the same runs drawn by the GLES2 backend (host_gpu.cpp).
    bool HostGpuInit(SDL_Renderer *renderer, int w, int h);
    if (getenv("HOSTSMOKE_GPU") && *getenv("HOSTSMOKE_GPU") == '1' && !HostGpuInit(renderer, 1920, 1080))
        return 1;
    PreloadAssets(); // as on the console: everything from /app0 is read into memory first
    I18nPreload();
    LoadConfig();
    SplashInit(window, renderer);
    SplashLoadFont();
    SplashShow("Loading content...", 0.8);
    SDL_SaveBMP(SDL_GetWindowSurface(window), HOSTSMOKE_OUT "/00_splash.bmp");
    SplashShow("Downloading GAMES.json...", 0.85, true); // what the catalog load looks like
    SDL_SaveBMP(SDL_GetWindowSurface(window), HOSTSMOKE_OUT "/00_splash_spinner.bmp");
    if (!SplashLoadCatalog()) // as on the console: the first load runs during the splash
        printf("catalog not loaded during the splash\n");
    SplashDone();
    struct Run
    {
        const char *theme;
        const char *lang; // "" = English, as before; "auto" = the console's (English on the host)
        const Step *steps;
        size_t count;
    };
#define STEPS(a) a, sizeof(a) / sizeof(a[0])
    const Run runs[] = {
        {"classic", "", STEPS(kSteps)}, {"ps4", "", STEPS(kSteps)}, {"ps5", "", STEPS(kSteps)},
        // Full tours: es, de and ja in the classic theme; fr, ru and de again in the other themes (long text).
        {"classic", "es", STEPS(kSteps)}, {"classic", "de", STEPS(kSteps)}, {"classic", "ja", STEPS(kSteps)},
        {"ps4", "fr", STEPS(kSteps)}, {"ps5", "ru", STEPS(kSteps)}, {"ps5", "de", STEPS(kSteps)}, {"ps4", "de", STEPS(kSteps)},
        // The rest of the languages, short tour.
        {"classic", "it", STEPS(kQuickSteps)}, {"classic", "pt-PT", STEPS(kQuickSteps)}, {"classic", "pt-BR", STEPS(kQuickSteps)},
        {"classic", "nl", STEPS(kQuickSteps)}, {"classic", "pl", STEPS(kQuickSteps)}, {"classic", "tr", STEPS(kQuickSteps)},
        {"classic", "ko", STEPS(kQuickSteps)}, {"classic", "zh-Hans", STEPS(kQuickSteps)}, {"classic", "zh-Hant", STEPS(kQuickSteps)},
        {"ps4", "auto", STEPS(kSwitchSteps)},
        {"classic", "", STEPS(kThemeSteps)},
        {"classic", "", STEPS(kMetaSteps)}, {"ps5", "es", STEPS(kMetaSteps)}, {"ps4", "ja", STEPS(kMetaSteps)},
        {"ps4", "es", STEPS(kMetaSteps)},
        {"classic", "es", STEPS(kRelatedSteps)}, {"ps4", "de", STEPS(kRelatedSteps)}, {"ps5", "ru", STEPS(kRelatedSteps)},
        {"classic", "", STEPS(kRelatedSteps)},
        {"ps4", "es", STEPS(kSpaceSteps)},
        {"classic", "es", STEPS(kFilterSteps)}, {"ps4", "", STEPS(kFilterSteps)}, {"ps5", "ru", STEPS(kFilterSteps)},
        {"ps5", "es", STEPS(kTrailerSteps)}, {"classic", "", STEPS(kTrailerSteps)},
    };
    // HOSTSMOKE_ONLY="de,ja": only those languages ("en" = the English runs, "switch" = the live language change,
// "themes" = the live UI style change, "meta" = the game metadata pages, "related" = update/DLC offers,
// "space" = queueing with too little free space, "filters" = search & filters, "trailer" = the trailer player).
    const char *only = getenv("HOSTSMOKE_ONLY");
    for (const Run &run : runs)
    {
        if (only && *only)
        {
            std::string name = run.steps == kSwitchSteps ? "switch" : run.steps == kThemeSteps ? "themes" : run.steps == kMetaSteps ? "meta"
                               : run.steps == kRelatedSteps ? "related" : run.steps == kSpaceSteps ? "space"
                               : run.steps == kFilterSteps ? "filters" : run.steps == kTrailerSteps ? "trailer"
                               : *run.lang ? run.lang : "en";
            if ((std::string(",") + only + ",").find("," + name + ",") == std::string::npos)
                continue;
        }
        g_config.uiStyle = run.theme;
        g_config.language = *run.lang ? run.lang : "auto"; // "auto" is English on the host
        I18nSelect(g_config.language);
        g_config.welcomeShown = false; // the first-run help is shown (and captured) in every run
        g_config.regions = {"Asia", "Europe", "Japan", "USA"}; // the tour's Regions list changes them
        std::string lang = *run.lang ? std::string(run.lang) : "";
        s_prefix = (lang.empty() ? "" : lang + "_") + run.theme + "_";
        if (run.steps == kSwitchSteps)
            s_prefix = "switch_";
        if (run.steps == kThemeSteps)
            s_prefix = "themes_";
        if (run.steps == kRelatedSteps)
            s_prefix = "related_" + (lang.empty() ? std::string("en") : lang) + "_" + run.theme + "_";
        if (run.steps == kSpaceSteps)
            s_prefix = "space_";
        if (run.steps == kSpaceSteps)
            setenv("HOSTSMOKE_FREE_GB", "5", 1);
        else if (!getenv("HOSTSMOKE_FREE_GB_KEEP"))
            unsetenv("HOSTSMOKE_FREE_GB");
        if (run.steps == kMetaSteps)
            s_prefix = "meta_" + (lang.empty() ? std::string("en") : lang) + "_" + run.theme + "_";
        if (run.steps == kFilterSteps)
            s_prefix = "filters_" + (lang.empty() ? std::string("en") : lang) + "_" + run.theme + "_";
        if (run.steps == kTrailerSteps)
            s_prefix = "trailer_" + (lang.empty() ? std::string("en") : lang) + "_" + run.theme + "_";
        // The filter runs have a metadata DB: its index.json comes from tests/hostsmoke/store (stubs.cpp).
        g_config.metadataUrl = run.steps == kFilterSteps ? "https://meta.example.com/db" : "";
        s_steps = run.steps;
        s_count = run.count;
        s_step = 0;
        s_nextAt = 0;
        s_pressed = false;
        RunUi(window, renderer);
        printf("[%s] UI loop ended cleanly after %zu steps\n", s_prefix.c_str(), s_step);
    }
    g_config.language = "auto";
    I18nSelect("en");
    SDL_Quit();
    return 0;
}
