// Host test of the browse list search and filters (src/filters.cpp, pure part).
#include "../src/filters.hpp"

#include <stdio.h>

static int s_fail = 0;
#define CHECK(cond)                                                       \
    do                                                                    \
    {                                                                     \
        if (!(cond))                                                      \
        {                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            s_fail++;                                                     \
        }                                                                 \
    } while (0)

static FilterMeta Meta(std::vector<std::string> genres, double rating, int age, int lo, int hi, int features)
{
    FilterMeta m;
    m.genres = genres;
    m.rating = rating;
    m.age = age;
    m.playersLo = lo;
    m.playersHi = hi;
    m.features = features;
    return m;
}

int main()
{
    // Age ratings -> minimum age.
    CHECK(AgeYears("PEGI 18") == 18);
    CHECK(AgeYears("PEGI 3") == 3);
    CHECK(AgeYears("ESRB Teen") == 13);
    CHECK(AgeYears("ESRB M") == 17);
    CHECK(AgeYears("ESRB Everyone 10+") == 10);
    CHECK(AgeYears("ESRB E") == 6);
    CHECK(AgeYears("ESRB Rating Pending") == -1);
    CHECK(AgeYears("CERO D") == 17);
    CHECK(AgeYears("CERO A") == 0);
    CHECK(AgeYears("USK 12") == 12);
    CHECK(AgeYears("") == -1);
    CHECK(AgeYears("Mystery") == -1);

    int lo = 0, hi = 0;
    CHECK(ParsePlayers("1", lo, hi) && lo == 1 && hi == 1);
    CHECK(ParsePlayers("1 - 4", lo, hi) && lo == 1 && hi == 4);
    CHECK(ParsePlayers("2-8 players", lo, hi) && lo == 2 && hi == 8);
    CHECK(!ParsePlayers("", lo, hi));

    // Feature tokens of the index and the store's localized lines.
    CHECK(FeaturesOf({}) == -1);
    CHECK(FeaturesOf({"online", "coop"}) == (FEAT_ONLINE | FEAT_COOP));
    CHECK(FeaturesOf({"vr_required"}) == FEAT_VR);
    CHECK(FeaturesOf({"Overview"}) == 0);
    CHECK(FeaturesOf({"none"}) == 0); // the index: known, none of them
    CHECK(FeaturesOf({"Online play optional", "PS4 Pro Enhanced"}) == FEAT_ONLINE);
    CHECK(FeaturesOf({"Juego en línea opcional"}) == FEAT_ONLINE);
    CHECK(FeaturesOf({"Онлайн-игра (по желанию)"}) == FEAT_ONLINE);
    CHECK(FeaturesOf({"PS VR required"}) == FEAT_VR);
    CHECK(FeaturesOf({"Co-op (2 players)"}) == FEAT_COOP);
    CHECK(FeaturesOf({"DUALSHOCK 4 vibration", "Remote Play supported"}) == 0);

    // Text search: case, accents, punctuation, every word, title id.
    CHECK(FoldText("Pokémon: Let's GO!") == "pokemon lets go");
    CHECK(FoldText("Assassin’s Creed® IV") == "assassins creed iv");
    CHECK(FoldText("Ołówek Żółć") == "olowek zolc");
    CHECK(FoldText("ПРИВЕТ") == "привет");
    CHECK(TextMatches("pokemon", "Pokémon Let's Go", "CUSA00001"));
    CHECK(TextMatches("spider man", "Marvel's Spider-Man", "CUSA02299"));
    CHECK(TextMatches("marvels", "Marvel's Spider-Man", "CUSA02299"));
    CHECK(!TextMatches("spider woman", "Marvel's Spider-Man", "CUSA02299"));
    CHECK(TextMatches("cusa02299", "Marvel's Spider-Man", "CUSA02299"));
    CHECK(TextMatches("", "anything", ""));
    CHECK(TextMatches("  ", "anything", ""));
    CHECK(TextMatches("ゼルダ", "ゼルダの伝説", ""));

    // Filters: text first, then metadata; a filter without the title's data -> NO_DATA unless another fails.
    FilterMeta kf2 = Meta({"Action", "Shooter"}, 4.32, 18, 1, 1, FEAT_ONLINE | FEAT_COOP);
    FilterMeta fs22 = Meta({"Simulation"}, 4.1, 3, 1, 1, FEAT_ONLINE);
    FilterMeta none;
    FilterState f;
    CHECK(!f.Active() && !f.MetaActive());
    CHECK(FilterMatch(f, "Killing Floor 2", "CUSA05179", none) == FILTER_YES);
    f.text = "floor";
    CHECK(f.Active() && !f.MetaActive());
    CHECK(FilterMatch(f, "Killing Floor 2", "CUSA05179", none) == FILTER_YES);
    CHECK(FilterMatch(f, "Farming Simulator 22", "CUSA25359", fs22) == FILTER_NO);
    f = FilterState();
    f.genres = {"shooter", "Racing"};
    CHECK(FilterMatch(f, "Killing Floor 2", "CUSA05179", kf2) == FILTER_YES);
    CHECK(FilterMatch(f, "Farming Simulator 22", "CUSA25359", fs22) == FILTER_NO);
    CHECK(FilterMatch(f, "House Flipper", "CUSA23089", none) == FILTER_NO_DATA);
    f = FilterState();
    f.minRating = 4.2;
    CHECK(FilterMatch(f, "Killing Floor 2", "", kf2) == FILTER_YES);
    CHECK(FilterMatch(f, "Farming Simulator 22", "", fs22) == FILTER_NO);
    f.minRating = 4.1;
    CHECK(FilterMatch(f, "Farming Simulator 22", "", fs22) == FILTER_YES);
    f = FilterState();
    f.maxAge = 12;
    CHECK(FilterMatch(f, "Killing Floor 2", "", kf2) == FILTER_NO);
    CHECK(FilterMatch(f, "Farming Simulator 22", "", fs22) == FILTER_YES);
    CHECK(FilterMatch(f, "x", "", none) == FILTER_NO_DATA);
    // Data for one filter fails -> NO even when another lacks data.
    f.minRating = 4.5;
    CHECK(FilterMatch(f, "Killing Floor 2", "", Meta({}, -1, 18, 0, 0, -1)) == FILTER_NO);
    f = FilterState();
    f.modes = MODE_ONLINE | MODE_COOP;
    CHECK(FilterMatch(f, "Killing Floor 2", "", kf2) == FILTER_YES);
    CHECK(FilterMatch(f, "Farming Simulator 22", "", fs22) == FILTER_NO);
    f.modes = MODE_LOCAL;
    CHECK(FilterMatch(f, "Killing Floor 2", "", kf2) == FILTER_NO);
    CHECK(FilterMatch(f, "Party", "", Meta({}, -1, -1, 1, 4, -1)) == FILTER_YES);
    f.modes = MODE_SINGLE;
    CHECK(FilterMatch(f, "Party only", "", Meta({}, -1, -1, 2, 4, -1)) == FILTER_NO);
    f.modes = MODE_VR;
    CHECK(FilterMatch(f, "Players only", "", Meta({}, -1, -1, 1, 4, -1)) == FILTER_NO_DATA);

    // Merge: first source wins per field.
    FilterMeta a = Meta({"Action"}, -1, -1, 0, 0, -1);
    FilterMetaMerge(a, kf2);
    CHECK(a.genres.size() == 1 && a.genres[0] == "Action" && a.rating > 4.3 && a.age == 18 && a.playersHi == 1 &&
          a.features == (FEAT_ONLINE | FEAT_COOP));

    // GameMeta (details page) -> filter data.
    GameMeta gm;
    gm.genres = {"Acción"};
    gm.starRating = "3.75";
    gm.ageRating = "PEGI 16";
    gm.players = "1 - 4";
    gm.features = {"Juego online opcional"};
    FilterMeta fm = FilterMetaFrom(gm);
    CHECK(fm.genres.size() == 1 && fm.rating == 3.75 && fm.age == 16 && fm.playersLo == 1 && fm.playersHi == 4 && fm.features == FEAT_ONLINE);

    // The index: {"titles": {...}}, language-keyed genres, "rating", lower-case ids, junk entries skipped.
    std::map<std::string, FilterMeta> idx;
    const char *body = "{\"version\":1,\"updated\":\"2026-12-18\",\"titles\":{"
                       "\"CUSA05179\":{\"genres\":[\"Action\",\"Shooter\"],\"rating\":4.32,\"rating_count\":51309,"
                       "\"age_rating\":\"PEGI 18\",\"players\":\"1\",\"features\":[\"online\",\"coop\"]},"
                       "\"cusa25359\":{\"genres\":{\"en\":[\"Simulation\"],\"es\":[\"Simulación\"]},\"age_rating\":\"PEGI 3\"},"
                       "\"CUSA00000\":{},\"bad\":{\"genres\":[\"X\"]},\"CUSA11111\":5}}";
    CHECK(ParseFilterIndex(body, "es", idx));
    CHECK(idx.size() == 2);
    CHECK(idx.count("CUSA05179") && idx["CUSA05179"].rating > 4.31 && idx["CUSA05179"].features == (FEAT_ONLINE | FEAT_COOP) &&
          idx["CUSA05179"].age == 18 && idx["CUSA05179"].playersHi == 1);
    CHECK(idx.count("CUSA25359") && idx["CUSA25359"].genres.size() == 1 && idx["CUSA25359"].genres[0] == "Simulación" &&
          idx["CUSA25359"].rating < 0 && idx["CUSA25359"].features == -1);
    std::map<std::string, FilterMeta> bare;
    CHECK(ParseFilterIndex("{\"CUSA05179\":{\"age_rating\":\"ESRB M\"}}", "en", bare) && bare.size() == 1 && bare["CUSA05179"].age == 17);
    CHECK(!ParseFilterIndex("not json", "en", bare));

    // meta/filters.txt lines round-trip; tabs and bars in genres can't break a line.
    FilterMeta odd = Meta({"Role|Playing", "Tab\tGenre"}, 4.5, 12, 1, 2, FEAT_VR);
    std::string line = FilterMetaLine("CUSA00001", odd), id;
    FilterMeta back;
    CHECK(ParseFilterMetaLine(line, id, back));
    CHECK(id == "CUSA00001" && back.genres.size() == 2 && back.genres[0] == "Role Playing" && back.rating == 4.5 && back.age == 12 && back.playersLo == 1 &&
          back.playersHi == 2 && back.features == FEAT_VR);
    CHECK(ParseFilterMetaLine(FilterMetaLine("CUSA00002", FilterMeta()), id, back) && back.Empty());
    CHECK(!ParseFilterMetaLine("CUSA00003\tonly two", id, back));

    if (s_fail)
    {
        printf("filters_test: %d failures\n", s_fail);
        return 1;
    }
    printf("filters_test: all passed\n");
    return 0;
}
