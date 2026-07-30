#pragma once

#include <string>

namespace sb {

// Lower-case SHA-256 for an in-memory payload. Update downloads are kept in a
// std::string because it is binary-safe and already used by the HTTP layer.
std::string sha256Hex(const std::string& data);

} // namespace sb
