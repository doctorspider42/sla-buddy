#include "core/jsonvars.h"

#include <cstdlib>

using nlohmann::json;

namespace sb {

std::string firstJsonDocument(const std::string& text) {
    size_t start = text.find_first_of("{[");
    if (start == std::string::npos) return {};
    char open = text[start];
    char close = open == '{' ? '}' : ']';
    int depth = 0;
    bool inString = false, escaped = false;
    for (size_t i = start; i < text.size(); ++i) {
        char c = text[i];
        if (inString) {
            if (escaped) escaped = false;
            else if (c == '\\') escaped = true;
            else if (c == '"') inString = false;
            continue;
        }
        if (c == '"') inString = true;
        else if (c == open) ++depth;
        else if (c == close && --depth == 0) return text.substr(start, i - start + 1);
    }
    return {};
}

std::string jsonValueToText(const json& value) {
    if (value.is_null()) return {};
    if (value.is_string()) return value.get<std::string>();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    if (value.is_number_unsigned()) return std::to_string(value.get<unsigned long long>());
    if (value.is_number_float()) {
        std::string text = std::to_string(value.get<double>());
        // "3.140000" reads badly in a mail, so the trailing zeros go.
        if (text.find('.') != std::string::npos) {
            while (text.size() > 1 && text.back() == '0') text.pop_back();
            if (!text.empty() && text.back() == '.') text.pop_back();
        }
        return text;
    }
    return value.dump();
}

bool jsonAtPath(const json& root, const std::string& path, json& out) {
    const json* current = &root;
    std::string token;
    auto step = [&](const std::string& name, bool isIndex) {
        if (!current) return;
        if (isIndex) {
            size_t index = (size_t)std::atoll(name.c_str());
            if (!current->is_array() || index >= current->size()) current = nullptr;
            else current = &(*current)[index];
            return;
        }
        if (!current->is_object() || !current->contains(name)) current = nullptr;
        else current = &(*current)[name];
    };
    for (size_t i = 0; i <= path.size(); ++i) {
        char c = i < path.size() ? path[i] : '.';
        if (c == '.') {
            if (!token.empty()) step(token, false);
            token.clear();
        } else if (c == '[') {
            if (!token.empty()) step(token, false);
            token.clear();
            size_t end = path.find(']', i);
            if (end == std::string::npos) return false;
            step(path.substr(i + 1, end - i - 1), true);
            i = end;
        } else {
            token.push_back(c);
        }
        if (!current) return false;
    }
    out = *current;
    return true;
}

void jsonToVariables(const json& value, const std::string& prefix,
                     std::map<std::string, std::string>& out, int depth) {
    // Four levels down is deeper than any payload worth reading blind; past that
    // the whole subtree is still available as one JSON string.
    if (depth > 4) return;
    if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            std::string key = prefix.empty() ? it.key() : prefix + "." + it.key();
            out[key] = jsonValueToText(it.value());
            if (it.value().is_object() || it.value().is_array())
                jsonToVariables(it.value(), key, out, depth + 1);
        }
        return;
    }
    if (value.is_array()) {
        if (!prefix.empty()) out[prefix + ".count"] = std::to_string(value.size());
        return;
    }
    if (!prefix.empty()) out[prefix] = jsonValueToText(value);
}

} // namespace sb
