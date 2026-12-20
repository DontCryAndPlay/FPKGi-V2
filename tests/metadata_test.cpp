// Host test of the metadata parsing: store answers (recorded), DB files, HTML, locales, content ids.
#include "../src/metadata.hpp"
#include "../src/util.hpp"

#include <stdio.h>
#include <fstream>
#include <sstream>

static int s_failed = 0;
#define CHECK(cond)                                                       \
    do                                                                    \
    {                                                                     \
        if (!(cond))                                                      \
        {                                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);        \
            s_failed++;                                                   \
        }                                                                 \
    } while (0)

static std::string Read(const char *path)
{
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

int main()
{
    // PlayStation Store answer (Killing Floor 2, es-es), recorded from the real API.
    GameMeta m;
    bool notFound = true;
    CHECK(ParseStoreProduct(Read("tests/hostsmoke/store/EP0114-CUSA05179_00-KFGAME0000000001.es-es.json"), m, &notFound));
    CHECK(!notFound);
    CHECK(m.publisher == "TRIPWIRE INTERACTIVE");
    CHECK(m.releaseDate == "2016-11-18"); // 2016-11-17T23:00:00Z
    CHECK(m.ageRating == "PEGI 18");
    CHECK(m.genres.size() == 2 && m.genres[0] == "Acción" && m.genres[1] == "Tirador en primera persona"); // deduplicated
    CHECK(m.description.compare(0, 20, "En Killing Floor 2 l") == 0);
    CHECK(m.description.find('<') == std::string::npos);
    CHECK(m.ageDescriptors.size() == 4 && m.ageDescriptors[0] == "In-Game Purchases" && m.ageDescriptors[2] == "Violencia");
    CHECK(m.players == "1");
    CHECK(m.features.size() == 7 && m.features[0] == "PS Plus obligatorio para jugar online" && m.features[5] == "Mejorado para PS4 Pro");
    CHECK(m.screenshots.size() == 4 && m.screenshots[0].compare(0, 37, "https://image.api.playstation.com/vul") == 0 &&
          m.screenshots[0].find("?w=480") != std::string::npos);
    CHECK(m.starRating.empty() && !m.Complete()); // the star rating is its own query
    CHECK(ParseStoreStarRating(Read("tests/hostsmoke/store/EP0114-CUSA05179_00-KFGAME0000000001.es-es.stars.json"), m));
    CHECK(m.starRating == "4.32" && m.ratingCount == "51309");
    CHECK(m.Complete());
    CHECK(!ParseStoreStarRating("{\"data\":{\"productRetrieve\":{\"starRating\":{\"averageRating\":0,\"totalRatingsCount\":0}}}}", m));
    // Round trip through the cache format.
    GameMeta back = MetaFromJson(MetaToJson(m), "es");
    CHECK(back.starRating == m.starRating && back.ratingCount == m.ratingCount && back.features == m.features &&
          back.ageDescriptors == m.ageDescriptors && back.players == m.players && back.description == m.description && back.screenshots == m.screenshots);

    // Not sold in that store / not a product.
    CHECK(!ParseStoreProduct("{\"errors\":[{\"message\":\"Product not available\"}],\"data\":{\"productRetrieve\":null}}", m, &notFound));
    CHECK(notFound);
    CHECK(!ParseStoreProduct("<html>gateway timeout</html>", m, &notFound));
    CHECK(!notFound);

    // Metadata DB file, per language with fallbacks.
    std::string db = Read("tests/metadata/CUSA25359.json");
    JValue doc;
    CHECK(JsonParse(db.data(), db.size(), doc, nullptr));
    GameMeta es = MetaFromJson(doc, "es"), ja = MetaFromJson(doc, "ja"), ptBr = MetaFromJson(doc, "pt-BR"),
             ptPt = MetaFromJson(doc, "pt-PT"), de = MetaFromJson(doc, "de");
    CHECK(es.description == "Farming Simulator 22 es un videojuego de simulación agrícola desarrollado y publicado por Giants Software.");
    CHECK(es.descriptionSource == "Wikipedia" && es.descriptionLicense == "CC BY-SA 4.0" &&
          es.descriptionUrl == "https://es.wikipedia.org/wiki/Farming_Simulator_22");
    CHECK(es.genres.size() == 1 && es.genres[0] == "Videojuego de simulación");
    CHECK(ja.genres[0] == "シミュレーションゲーム");
    // "pt" serves Portuguese; "pt-BR" only where it differs: pt-BR -> pt-BR, else pt; pt-PT -> pt.
    CHECK(ptBr.genres[0] == "Jogo de simulação" && ptBr.description.find("Farming Simulator 22 é um") == 0 &&
          ptBr.descriptionUrl == "https://pt.wikipedia.org/wiki/Farming_Simulator_22");
    CHECK(ptPt.genres[0] == "Jogo eletrônico de simulação" && ptPt.descriptionUrl == "https://pt.wikipedia.org/wiki/Farming_Simulator_22");
    CHECK(PickLanguageKey(doc.Get("genres"), "pt-PT") == "pt" && PickLanguageKey(doc.Get("genres"), "pt-BR") == "pt-BR");
    // No German description: English text with the English credit.
    CHECK(de.description.compare(0, 31, "Farming Simulator 22 is a farmi") == 0 && de.descriptionUrl == "https://en.wikipedia.org/wiki/Farming_Simulator_22");
    CHECK(es.publisher == "Giants Software" && es.developer == "Giants Software" && es.releaseDate == "2021-11-22" && es.ageRating == "PEGI 3");
    CHECK(es.starRating == "4.10" && es.ratingCount == "2310" && es.players == "1");
    CHECK(es.features.size() == 2 && es.features[0] == "Online play optional" && ja.features[0] == "Online play optional"); // English only
    CHECK(es.ageDescriptors.empty() && es.screenshots.empty());
    // The credit survives the cache (one language, plain object) and the merge, and never sticks to another text.
    {
        GameMeta back = MetaFromJson(MetaToJson(es), "es");
        CHECK(back.descriptionSource == "Wikipedia" && back.descriptionLicense == "CC BY-SA 4.0" && back.developer == "Giants Software");
        GameMeta catalogText;
        catalogText.description = "From the catalog";
        MetaMerge(catalogText, es);
        CHECK(catalogText.description == "From the catalog" && catalogText.descriptionSource.empty() && catalogText.developer == "Giants Software");
        GameMeta none;
        MetaMerge(none, es);
        CHECK(none.descriptionSource == "Wikipedia");
        GameMeta store;
        store.description = "Store text";
        CHECK(MetaFromJson(MetaToJson(store), "en").descriptionSource.empty());
    }

    // Screenshots and their optional big copies stay paired; bad URLs drop both.
    {
        JValue shots;
        std::string j = "{\"screenshots\":[\"https://a/1.jpg?w=480\",\"nope\",\"https://a/3.jpg\"],"
                        "\"screenshots_large\":[\"https://a/1-big.jpg\",\"https://a/2-big.jpg\"]}";
        CHECK(JsonParse(j.data(), j.size(), shots, nullptr));
        GameMeta sm = MetaFromJson(shots, "en");
        CHECK(sm.screenshots.size() == 2 && sm.screenshotsLarge.size() == 2 && sm.screenshotsLarge[0] == "https://a/1-big.jpg" &&
              sm.screenshotsLarge[1].empty());
        GameMeta back = MetaFromJson(MetaToJson(sm), "en");
        CHECK(back.screenshotsLarge.size() == 2 && back.screenshotsLarge[0] == "https://a/1-big.jpg");
    }

    // Trailers (portal catalog): objects with url/size/duration; bad URLs skipped; survive the cache form.
    {
        JValue vd;
        std::string j = "{\"videos\":[{\"url\":\"https://p/c/img/a/b/c/t.mp4\",\"width\":1280,\"height\":720,"
                        "\"duration\":95.5,\"size\":41234567},{\"url\":\"ftp://x\"},{\"url\":\"http://p/2.mp4\"}]}";
        CHECK(JsonParse(j.data(), j.size(), vd, nullptr));
        GameMeta vm = MetaFromJson(vd, "en");
        CHECK(vm.videos.size() == 2 && vm.videos[0].width == 1280 && vm.videos[0].height == 720 && vm.videos[0].size == 41234567ULL &&
              vm.videos[0].duration > 95.4 && vm.videos[1].url == "http://p/2.mp4" && vm.videos[1].size == 0);
        GameMeta back = MetaFromJson(MetaToJson(vm), "en");
        CHECK(back.videos.size() == 2 && back.videos[0].url == vm.videos[0].url && back.videos[0].size == 41234567ULL);
    }

    // Catalog style: plain values, genres as text.
    JValue plain;
    std::string p = "{\"description\":\"One<p>Two</p>\",\"genres\":\"Action, Shooter, action\",\"release_date\":\"2014-07-29T22:00:00Z\"}";
    CHECK(JsonParse(p.data(), p.size(), plain, nullptr));
    GameMeta pm = MetaFromJson(plain, "de");
    CHECK(pm.description == "One\nTwo");
    CHECK(pm.genres.size() == 2);
    CHECK(pm.releaseDate == "2014-07-30");
    CHECK(!pm.Complete() && !pm.Empty());

    // Age rating badge colours: 1 green, 2 orange, 3 red, 0 grey.
    CHECK(AgeRatingTone("PEGI 3") == 1 && AgeRatingTone("PEGI 7") == 1 && AgeRatingTone("PEGI 12") == 2 &&
          AgeRatingTone("PEGI 16") == 2 && AgeRatingTone("PEGI 18") == 3);
    CHECK(AgeRatingTone("ESRB Everyone") == 1 && AgeRatingTone("ESRB Everyone 10+") == 1 && AgeRatingTone("ESRB E10+") == 1 &&
          AgeRatingTone("ESRB Teen") == 2 && AgeRatingTone("ESRB T") == 2 && AgeRatingTone("ESRB Mature") == 3 &&
          AgeRatingTone("ESRB M") == 3 && AgeRatingTone("ESRB Adults Only") == 3 && AgeRatingTone("ESRB AO") == 3 &&
          AgeRatingTone("ESRB Rating Pending") == 0 && AgeRatingTone("ESRB RP") == 0 && AgeRatingTone("ESRB") == 0);
    CHECK(AgeRatingTone("USK 16") == 2 && AgeRatingTone("CERO Z") == 3 && AgeRatingTone("") == 0 && AgeRatingTone("Unrated") == 0);
    CHECK(AgeRatingShort("ESRB Mature") == "ESRB M" && AgeRatingShort("ESRB Everyone 10+") == "ESRB E10+" &&
          AgeRatingShort("ESRB Teen") == "ESRB T" && AgeRatingShort("ESRB Adults Only") == "ESRB AO" && AgeRatingShort("PEGI 18") == "PEGI 18" &&
          AgeRatingShort(" PEGI 7 ") == "PEGI 7");

    // A catalog entry with every field is complete (nothing fetched); without screenshots it is not.
    {
        GameMeta full;
        full.description = "d";
        full.genres = {"g"};
        full.publisher = "p";
        full.releaseDate = "2020-01-01";
        full.ageRating = "PEGI 3";
        full.ageDescriptors = {"x"};
        full.starRating = "4.00";
        full.players = "1";
        full.features = {"f"};
        CHECK(!full.Complete());
        full.screenshots = {"https://example.com/1.jpg"};
        CHECK(full.Complete() && !full.Empty());
    }

    // Merge: first source wins per field.
    GameMeta a, b;
    a.publisher = "A";
    b.publisher = "B";
    b.ageRating = "PEGI 7";
    MetaMerge(a, b);
    CHECK(a.publisher == "A" && a.ageRating == "PEGI 7");

    // HTML and length.
    CHECK(StripHtml("a&nbsp;&lt;b&gt; &#233;&#x4E2D;<br>  c  <ul><li>x</li><li>y</li></ul>") == "a <b> é中\nc\n• x\n• y");
    std::string longText(5000, 'a');
    for (size_t i = 10; i < longText.size(); i += 11)
        longText[i] = ' ';
    std::string capped = CapText(longText, 3000);
    CHECK(capped.size() <= 3003 && capped.compare(capped.size() - 3, 3, "\xE2\x80\xA6") == 0);
    CHECK(CapText("ñññ", 3) == "ñ\xE2\x80\xA6"); // never cuts inside a character

    // Locales: region of the content id, then the UI language.
    std::vector<std::string> l = StoreLocales("EP0114-CUSA05179_00-KFGAME0000000001", "es");
    CHECK(l.size() == 3 && l[0] == "es-es" && l[1] == "en-gb" && l[2] == "en-se");
    l = StoreLocales("EP0114-CUSA05179_00-KFGAME0000000001", "en");
    CHECK(l.size() == 2 && l[0] == "en-gb");
    l = StoreLocales("UP0115-CUSA02134_00-KFGAME0000000001", "ja");
    CHECK(l.size() == 2 && l[0] == "en-us");
    l = StoreLocales("JP9000-CUSA00000_00-ABCDEFGHIJKLMNOP", "ja");
    CHECK(l.size() == 1 && l[0] == "ja-jp");

    // Content ids.
    CHECK(IsContentId("EP4399-CUSA25359_00-FARMINGSIMULAT22"));
    CHECK(!IsContentId("EP4399-CUSA25359_00-farmingsimulat22"));
    CHECK(ContentIdLabelZero("UP0001-CUSA12345_00-0000000000000000"));
    CHECK(!ContentIdLabelZero("EP0114-CUSA05179_00-KFGAME0000000001"));
    CHECK(!ContentIdLabelZero("0000000000000000"));
    CHECK(ContentIdIn("http://x/EP0114-CUSA05179_00-KFGAME0000000001.pkg") == "EP0114-CUSA05179_00-KFGAME0000000001");
    CHECK(ContentIdIn("http://x/Killing.Floor.2_CUSA05179_v1.00.pkg").empty());
    // Portal links escape the brackets around the id.
    CHECK(ContentIdIn("http://x/pkg/CUSA25359/DLC/AGI%20Pack%20%28DLC%201.00%29%20%5BEP4399-CUSA25359_00-FS22PSAGIFREEDLC%5D.pkg") ==
          "EP4399-CUSA25359_00-FS22PSAGIFREEDLC");
    CHECK(ContentIdIn("http://x/XEP4399-CUSA25359_00-FS22PSAGIFREEDLC.pkg").empty());
    std::string head(0x80, '\0');
    head.replace(0, 4, "\x7F" "CNT");
    head.replace(0x40, 36, "EP0114-CUSA05179_00-KFGAME0000000001");
    CHECK(PkgHeaderContentId(head) == "EP0114-CUSA05179_00-KFGAME0000000001");
    CHECK(PkgHeaderContentId("\x89PNG").empty());
    CHECK(StoreQueryUrl("EP0114-CUSA05179_00-KFGAME0000000001", true).find("wcaProductStarRatingRetrive") != std::string::npos);
    CHECK(StoreQueryUrl("EP0114-CUSA05179_00-KFGAME0000000001").find("productId%22%3A%22EP0114-CUSA05179_00-KFGAME0000000001%22") !=
          std::string::npos);

    printf(s_failed ? "metadata_test: %d FAILED\n" : "metadata_test: all ok\n", s_failed);
    return s_failed ? 1 : 0;
}
