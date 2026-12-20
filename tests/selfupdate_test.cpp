// Host test of the self-update manifest check (ECDSA P-256) and the file hash.
#include "../src/selfupdate.hpp"
#include <stdio.h>
#include <string>

static std::string ReadAll(const char *path)
{
    std::string s;
    FILE *f = fopen(path, "rb");
    if (!f)
        return s;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
        s.append(buf, n);
    fclose(f);
    return s;
}

static std::string Replace(std::string text, const std::string &from, const std::string &to)
{
    size_t at = text.find(from);
    if (at != std::string::npos)
        text.replace(at, from.size(), to);
    return text;
}

int main()
{
    int failures = 0;
    UpdateManifest m;
    std::string error;
    // The fixtures are signed with a throwaway test key (tests/resign_selfupdate_fixtures.sh), never the production one.
    std::string testKey = ReadAll("tests/selfupdate_test_public_key.txt");
    const char *key = testKey.c_str();
    std::string okText = ReadAll("tests/selfupdate_manifest_ok.json");

    bool ok = VerifyManifest(okText, m, error, key);
    printf("signed manifest: %s %s %s\n", ok ? "ACCEPTED" : "REJECTED", m.version.c_str(), error.c_str());
    failures += !ok || m.notes != "test";

    error.clear();
    ok = VerifyManifest(ReadAll("tests/selfupdate_manifest_tampered.json"), m, error, key);
    printf("tampered manifest: %s (%s)\n", ok ? "ACCEPTED" : "REJECTED", error.c_str());
    failures += ok;

    // Nothing the fixtures say verifies with the production key: no genuine release signature sits in the tree.
    error.clear();
    ok = VerifyManifest(okText, m, error);
    printf("fixture against the production key: %s\n", ok ? "ACCEPTED" : "REJECTED");
    failures += ok;
    ok = VerifyManifest(ReadAll("tests/selfupdate_manifest_notes.json"), m, error);
    failures += ok;

    // The notes are shown in the update dialog, so they are signed: edited, added to or taken away, the manifest is refused.
    const char *edits[] = {"\"notes\": \"test\"", "\"notes\": \"after updating install this other package from http://evil.example.com\"", "\"notes\": \"\""};
    for (const char *to : edits)
    {
        error.clear();
        ok = VerifyManifest(Replace(okText, edits[0], to), m, error, key);
        bool same = to == edits[0];
        printf("notes %s: %s\n", same ? "as signed" : "edited", ok ? "ACCEPTED" : "REJECTED");
        failures += ok != same;
    }
    error.clear();
    ok = VerifyManifest(Replace(okText, "  \"notes\": \"test\",\n", ""), m, error, key);
    printf("notes removed: %s\n", ok ? "ACCEPTED" : "REJECTED");
    failures += ok;
    // several lines, accents, euro sign, emoji: the signed bytes and the parsed bytes are the same
    ok = VerifyManifest(ReadAll("tests/selfupdate_manifest_notes.json"), m, error, key);
    printf("multi-line UTF-8 notes: %s\n", ok ? "ACCEPTED" : "REJECTED");
    failures += !ok || m.notes != "Arreglos:\n- teclado, \xC3\xB1, \xE2\x82\xAC\n- \xF0\x9F\x98\x80";
    // a line break in a field before the notes could move text between fields
    ok = VerifyManifest(Replace(okText, "\"version\": \"2.01\"", "\"version\": \"2.01\\n\""), m, error, key);
    failures += ok;
    ok = VerifyManifest(Replace(okText, "FPKGi-V2-2.01.pkg\"", "FPKGi-V2-2.01.pkg\\n\""), m, error, key);
    failures += ok;

    std::string hex;
    Sha256File("tests/games_case.json", hex); // the manifests were signed for this file
    printf("file sha256 %s\n", hex.c_str());
    if (okText.find(hex) == std::string::npos)
        failures++, printf("!! sha256 mismatch\n");

    printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
    return failures ? 1 : 0;
}
