#pragma once

#include <cctype>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace json_min
{
    inline std::string escape(std::string_view s)
    {
        std::string out;
        out.reserve(s.size() + 8);
        for (char c : s)
        {
            switch (c)
            {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20)
                {
                    char buf[7];
                    snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned char>(c));
                    out += buf;
                }
                else
                {
                    out.push_back(c);
                }
            }
        }
        return out;
    }

    inline bool find_key_value_pos(const std::string& json, const std::string& key, size_t& val_pos)
    {
        const std::string needle = "\"" + key + "\"";
        size_t pos = json.find(needle);
        while (pos != std::string::npos)
        {
            size_t after = pos + needle.size();
            while (after < json.size() && std::isspace(static_cast<unsigned char>(json[after])))
                ++after;
            if (after < json.size() && json[after] == ':')
            {
                ++after;
                while (after < json.size() && std::isspace(static_cast<unsigned char>(json[after])))
                    ++after;
                val_pos = after;
                return true;
            }
            pos = json.find(needle, pos + 1);
        }
        return false;
    }

    inline bool get_string(const std::string& json, const std::string& key, std::string& out)
    {
        size_t pos = 0;
        if (!find_key_value_pos(json, key, pos) || pos >= json.size() || json[pos] != '"')
            return false;

        ++pos;
        std::string res;
        while (pos < json.size())
        {
            char c = json[pos++];
            if (c == '"')
            {
                out = std::move(res);
                return true;
            }
            if (c == '\\' && pos < json.size())
            {
                char esc = json[pos++];
                switch (esc)
                {
                case '"':  res.push_back('"'); break;
                case '\\': res.push_back('\\'); break;
                case '/':  res.push_back('/'); break;
                case 'n':  res.push_back('\n'); break;
                case 'r':  res.push_back('\r'); break;
                case 't':  res.push_back('\t'); break;
                default:   res.push_back(esc); break;
                }
            }
            else
            {
                res.push_back(c);
            }
        }
        return false;
    }

    inline bool get_bool(const std::string& json, const std::string& key, bool& out)
    {
        size_t pos = 0;
        if (!find_key_value_pos(json, key, pos))
            return false;
        if (json.compare(pos, 4, "true") == 0) { out = true; return true; }
        if (json.compare(pos, 5, "false") == 0) { out = false; return true; }
        return false;
    }

    inline bool get_int64(const std::string& json, const std::string& key, int64_t& out)
    {
        size_t pos = 0;
        if (!find_key_value_pos(json, key, pos))
            return false;
        try
        {
            size_t idx = 0;
            out = std::stoll(json.substr(pos), &idx);
            return idx > 0;
        }
        catch (...)
        {
            return false;
        }
    }

    inline std::vector<std::string> get_object_array(const std::string& json, const std::string& key)
    {
        std::vector<std::string> items;
        size_t pos = 0;
        if (!find_key_value_pos(json, key, pos) || pos >= json.size() || json[pos] != '[')
            return items;

        int depth = 0;
        bool in_str = false;
        size_t obj_start = std::string::npos;

        for (size_t i = pos; i < json.size(); ++i)
        {
            char c = json[i];
            if (c == '"' && (i == 0 || json[i - 1] != '\\'))
                in_str = !in_str;
            if (in_str)
                continue;

            if (c == '{')
            {
                if (depth == 1)
                    obj_start = i;
                ++depth;
            }
            else if (c == '}')
            {
                --depth;
                if (depth == 1 && obj_start != std::string::npos)
                {
                    items.push_back(json.substr(obj_start, i - obj_start + 1));
                    obj_start = std::string::npos;
                }
            }
            else if (c == '[')
            {
                if (depth == 0)
                    depth = 1;
            }
            else if (c == ']' && depth == 1)
            {
                break;
            }
        }
        return items;
    }
}
