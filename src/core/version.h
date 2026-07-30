#pragma once

#include <string>

namespace sb {

const char* currentVersion();
const char* repositoryName();

// Semantic versions used by releases are numeric major.minor.patch values.
// A leading "v" and local suffixes such as "-dev" are accepted.
bool isVersionNewer(const std::string& candidate, const std::string& current);

} // namespace sb
