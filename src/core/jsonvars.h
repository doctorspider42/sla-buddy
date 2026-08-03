#pragma once
#include <map>
#include <string>

#include <json.hpp>

namespace sb {

// Turning JSON into run variables, which is what the webhook trigger, the HTTP
// trigger, the "Read JSON" node and the field-extracting AI node all need to do.

// The first complete {...} or [...] in a text. A model asked for JSON tends to
// wrap it in a sentence or a code fence, and refusing that answer would be
// pedantry. Empty when there is none.
std::string firstJsonDocument(const std::string& text);

// One JSON value as a variable: scalars as they read, containers as compact
// JSON, so {{json.tags}} is something rather than nothing.
std::string jsonValueToText(const nlohmann::json& value);

// "issue.fields.summary" or "items[0].id" - the dotted path people write, not
// the RFC 6901 pointer nobody does. False when the path leads nowhere.
bool jsonAtPath(const nlohmann::json& root, const std::string& path, nlohmann::json& out);

// Flattens a document into variables: every scalar becomes prefix.name, nested
// objects keep going as prefix.name.sub, and an array reports prefix.count.
void jsonToVariables(const nlohmann::json& value, const std::string& prefix,
                     std::map<std::string, std::string>& out, int depth = 0);

} // namespace sb
