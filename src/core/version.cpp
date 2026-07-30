#include "core/version.h"

#include <array>
#include <cctype>

#include "build_version.h"

namespace sb {
namespace {

std::array<int, 3> parseVersion(const std::string& input) {
    std::array<int, 3> out{0, 0, 0};
    size_t pos = (!input.empty() && (input[0] == 'v' || input[0] == 'V')) ? 1 : 0;
    for (size_t part = 0; part < out.size(); ++part) {
        int value = 0;
        bool found = false;
        while (pos < input.size() && std::isdigit((unsigned char)input[pos])) {
            found = true;
            value = value * 10 + (input[pos++] - '0');
        }
        if (!found) break;
        out[part] = value;
        if (pos >= input.size() || input[pos] != '.') break;
        ++pos;
    }
    return out;
}

} // namespace

const char* currentVersion() { return SLA_BUDDY_VERSION; }
const char* repositoryName() { return SLA_BUDDY_REPOSITORY; }

bool isVersionNewer(const std::string& candidate, const std::string& current) {
    return parseVersion(candidate) > parseVersion(current);
}

} // namespace sb
