#pragma once

#include <string>
#include <vector>

// Small JSON DOM: enough for config.json and the content JSONs. Object keys keep
// their order and are looked up case-insensitively, like Newtonsoft does in FPKGi.
struct JValue
{
    enum Type
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    Type type = Null;
    bool b = false;
    std::string s; // string value, or the raw text of a number
    std::vector<JValue> items; // array items, or object values
    std::vector<std::string> keys; // object keys (parallel to items)

    static JValue MakeObject();
    static JValue MakeArray();
    static JValue MakeString(const std::string &v);
    static JValue MakeBool(bool v);
    static JValue MakeNull();

    bool IsObject() const { return type == Object; }
    bool IsArray() const { return type == Array; }

    const JValue *Get(const char *key) const;
    JValue *Get(const char *key);
    // Finds (case-insensitively) or appends the key; the stored key keeps its first spelling.
    JValue &Set(const char *key, const JValue &value);
    JValue &Child(const char *key); // find or append an empty object

    std::string Str(const std::string &def = "") const;
    bool AsBool(bool def) const;
};

bool JsonParse(const char *text, size_t length, JValue &out, std::string *error);
std::string JsonWrite(const JValue &value, bool pretty = true);
