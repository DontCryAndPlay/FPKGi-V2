#include "json.hpp"

#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>

JValue JValue::MakeObject()
{
    JValue v;
    v.type = Object;
    return v;
}

JValue JValue::MakeArray()
{
    JValue v;
    v.type = Array;
    return v;
}

JValue JValue::MakeString(const std::string &value)
{
    JValue v;
    v.type = String;
    v.s = value;
    return v;
}

JValue JValue::MakeBool(bool value)
{
    JValue v;
    v.type = Bool;
    v.b = value;
    return v;
}

JValue JValue::MakeNull()
{
    return JValue();
}

const JValue *JValue::Get(const char *key) const
{
    if (type != Object)
        return nullptr;
    for (size_t i = 0; i < keys.size(); i++)
        if (strcasecmp(keys[i].c_str(), key) == 0)
            return &items[i];
    return nullptr;
}

JValue *JValue::Get(const char *key)
{
    return const_cast<JValue *>(static_cast<const JValue *>(this)->Get(key));
}

JValue &JValue::Set(const char *key, const JValue &value)
{
    if (type != Object)
    {
        *this = MakeObject();
    }
    JValue *existing = Get(key);
    if (existing)
    {
        *existing = value;
        return *existing;
    }
    keys.push_back(key);
    items.push_back(value);
    return items.back();
}

JValue &JValue::Child(const char *key)
{
    JValue *existing = Get(key);
    if (existing && existing->type == Object)
        return *existing;
    return Set(key, MakeObject());
}

std::string JValue::Str(const std::string &def) const
{
    switch (type)
    {
    case String:
    case Number:
        return s;
    case Bool:
        return b ? "true" : "false";
    default:
        return def;
    }
}

bool JValue::AsBool(bool def) const
{
    if (type == Bool)
        return b;
    if (type == Number)
        return atof(s.c_str()) != 0.0;
    if (type == String)
        return strcasecmp(s.c_str(), "true") == 0 || s == "1";
    return def;
}

namespace
{
struct Parser
{
    const char *p;
    const char *end;
    std::string error;
    int depth = 0;

    void SkipWs()
    {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            p++;
    }

    bool Fail(const char *message)
    {
        if (error.empty())
        {
            char buf[96];
            snprintf(buf, sizeof(buf), "%s at offset %ld", message, (long)(end - p));
            error = buf;
        }
        return false;
    }

    static void AppendUtf8(std::string &out, unsigned cp)
    {
        if (cp < 0x80)
            out += (char)cp;
        else if (cp < 0x800)
        {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else if (cp < 0x10000)
        {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
        else
        {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }

    bool Hex4(unsigned *out)
    {
        if (end - p < 4)
            return Fail("bad \\u escape");
        unsigned v = 0;
        for (int i = 0; i < 4; i++)
        {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= c - '0';
            else if (c >= 'a' && c <= 'f')
                v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                v |= c - 'A' + 10;
            else
                return Fail("bad hex digit");
        }
        *out = v;
        return true;
    }

    bool ParseString(std::string &out)
    {
        // p points at the opening quote
        p++;
        out.clear();
        while (p < end)
        {
            char c = *p++;
            if (c == '"')
                return true;
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (p >= end)
                break;
            char e = *p++;
            switch (e)
            {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u':
            {
                unsigned cp;
                if (!Hex4(&cp))
                    return false;
                if (cp >= 0xD800 && cp <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u')
                {
                    p += 2;
                    unsigned lo;
                    if (!Hex4(&lo))
                        return false;
                    if (lo >= 0xDC00 && lo <= 0xDFFF)
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    else
                        cp = 0xFFFD;
                }
                AppendUtf8(out, cp);
                break;
            }
            default:
                out += e;
                break;
            }
        }
        return Fail("unterminated string");
    }

    bool ParseValue(JValue &v)
    {
        SkipWs();
        if (p >= end)
            return Fail("unexpected end");
        if (++depth > 64)
            return Fail("nesting too deep");

        bool ok = true;
        char c = *p;
        if (c == '{')
        {
            v = JValue::MakeObject();
            p++;
            SkipWs();
            if (p < end && *p == '}')
                p++;
            else
            {
                while (true)
                {
                    SkipWs();
                    if (p >= end || *p != '"')
                    {
                        ok = Fail("expected key");
                        break;
                    }
                    std::string key;
                    if (!ParseString(key))
                    {
                        ok = false;
                        break;
                    }
                    SkipWs();
                    if (p >= end || *p != ':')
                    {
                        ok = Fail("expected ':'");
                        break;
                    }
                    p++;
                    v.keys.push_back(key);
                    v.items.push_back(JValue());
                    if (!ParseValue(v.items.back()))
                    {
                        ok = false;
                        break;
                    }
                    SkipWs();
                    if (p < end && *p == ',')
                    {
                        p++;
                        continue;
                    }
                    if (p < end && *p == '}')
                    {
                        p++;
                        break;
                    }
                    ok = Fail("expected ',' or '}'");
                    break;
                }
            }
        }
        else if (c == '[')
        {
            v = JValue::MakeArray();
            p++;
            SkipWs();
            if (p < end && *p == ']')
                p++;
            else
            {
                while (true)
                {
                    v.items.push_back(JValue());
                    if (!ParseValue(v.items.back()))
                    {
                        ok = false;
                        break;
                    }
                    SkipWs();
                    if (p < end && *p == ',')
                    {
                        p++;
                        continue;
                    }
                    if (p < end && *p == ']')
                    {
                        p++;
                        break;
                    }
                    ok = Fail("expected ',' or ']'");
                    break;
                }
            }
        }
        else if (c == '"')
        {
            v.type = JValue::String;
            ok = ParseString(v.s);
        }
        else if (c == 't' && end - p >= 4 && strncmp(p, "true", 4) == 0)
        {
            v = JValue::MakeBool(true);
            p += 4;
        }
        else if (c == 'f' && end - p >= 5 && strncmp(p, "false", 5) == 0)
        {
            v = JValue::MakeBool(false);
            p += 5;
        }
        else if (c == 'n' && end - p >= 4 && strncmp(p, "null", 4) == 0)
        {
            v = JValue::MakeNull();
            p += 4;
        }
        else if (c == '-' || (c >= '0' && c <= '9'))
        {
            const char *start = p;
            p++;
            while (p < end && ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-'))
                p++;
            v.type = JValue::Number;
            v.s.assign(start, p - start);
        }
        else
            ok = Fail("unexpected character");

        depth--;
        return ok;
    }
};

void Escape(std::string &out, const std::string &s)
{
    out += '"';
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
            else
                out += (char)c;
        }
    }
    out += '"';
}

void Write(std::string &out, const JValue &v, bool pretty, int indent)
{
    std::string pad = pretty ? std::string((indent + 1) * 2, ' ') : "";
    std::string padEnd = pretty ? std::string(indent * 2, ' ') : "";
    const char *nl = pretty ? "\n" : "";

    switch (v.type)
    {
    case JValue::Null: out += "null"; break;
    case JValue::Bool: out += v.b ? "true" : "false"; break;
    case JValue::Number: out += v.s.empty() ? "0" : v.s; break;
    case JValue::String: Escape(out, v.s); break;
    case JValue::Array:
        if (v.items.empty())
        {
            out += "[]";
            break;
        }
        out += "[";
        out += nl;
        for (size_t i = 0; i < v.items.size(); i++)
        {
            out += pad;
            Write(out, v.items[i], pretty, indent + 1);
            if (i + 1 < v.items.size())
                out += ",";
            out += nl;
        }
        out += padEnd + "]";
        break;
    case JValue::Object:
        if (v.items.empty())
        {
            out += "{}";
            break;
        }
        out += "{";
        out += nl;
        for (size_t i = 0; i < v.items.size(); i++)
        {
            out += pad;
            Escape(out, v.keys[i]);
            out += pretty ? ": " : ":";
            Write(out, v.items[i], pretty, indent + 1);
            if (i + 1 < v.items.size())
                out += ",";
            out += nl;
        }
        out += padEnd + "}";
        break;
    }
}
} // namespace

bool JsonParse(const char *text, size_t length, JValue &out, std::string *error)
{
    Parser parser;
    parser.p = text;
    parser.end = text + length;

    // UTF-8 BOM, which Windows editors like to add.
    if (length >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        parser.p += 3;

    out = JValue();
    bool ok = parser.ParseValue(out);
    if (!ok && error)
        *error = parser.error;
    return ok;
}

std::string JsonWrite(const JValue &value, bool pretty)
{
    std::string out;
    Write(out, value, pretty, 0);
    if (pretty)
        out += "\n";
    return out;
}
