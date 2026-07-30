#include <iostream>

#include "core/sha256.h"
#include "core/version.h"

int main() {
    int failures = 0;
    auto expect = [&](bool value, const char* message) {
        if (value) return;
        std::cerr << "FAILED: " << message << '\n';
        ++failures;
    };

    expect(sb::sha256Hex("") ==
               "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
           "SHA-256 empty vector");
    expect(sb::sha256Hex("abc") ==
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
           "SHA-256 abc vector");
    expect(sb::isVersionNewer("v0.1.2", "0.1.1"), "patch update");
    expect(sb::isVersionNewer("1.0.0", "0.99.99"), "major update");
    expect(!sb::isVersionNewer("0.1.0", "0.1.0-dev"), "same numeric version");
    expect(!sb::isVersionNewer("0.0.9", "0.1.0"), "older version");

    return failures == 0 ? 0 : 1;
}
