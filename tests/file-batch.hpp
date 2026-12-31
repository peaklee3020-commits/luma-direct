#pragma once
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace filebatch {
namespace fs = std::filesystem;
inline const bool large = [] {
    auto flag = std::getenv("LUMA_TEST_BULK_FILES");
    return flag && std::string_view(flag) == "1";
}();
inline const bool checkLifetime = [] {
    auto flag = std::getenv("LUMA_TEST_FILE_CACHE");
    return flag && std::string_view(flag) == "1";
}();
inline const unsigned extras = large ? 96 : 0;
inline const unsigned bytes = large ? (checkLifetime ? 65 : 32) * 1024 * 1024 + 173 : 500000;
constexpr unsigned extraBytes = 4099;
inline const unsigned total = bytes + extras * extraBytes + 11; // Two name.txt files.

// Distinguish truncated, repeated, and misplaced chunks, even at a block boundary.
inline std::string sample(unsigned n, unsigned index) {
    std::string result(n, ' ');
    unsigned state = index + 1;
    for (char& value : result) {
        state = state * 1664525u + 1013904223u;
        value = static_cast<char>(state >> 24);
    }
    return result;
}
inline std::string read(const fs::path& file) {
    std::ifstream stream(file, std::ios::binary);
    assert(stream);
    return std::string(std::istreambuf_iterator<char>(stream), {});
}
inline void write(const fs::path& dir) {
    fs::create_directories(dir / u8"空目录");
    std::ofstream(dir / "data.bin", std::ios::binary) << sample(bytes, 128);
    for (unsigned i = 0; i < extras; ++i) {
        std::ofstream f(dir / ("file-" + std::to_string(i) + ".bin"), std::ios::binary);
        f << sample(extraBytes, i);
        assert(f.good());
    }
}
inline void verify(const fs::path& dir) {
    assert(fs::is_directory(dir / u8"空目录") && fs::is_empty(dir / u8"空目录"));
    assert(read(dir / "data.bin") == sample(bytes, 128));
    for (unsigned i = 0; i < extras; ++i)
        assert(read(dir / ("file-" + std::to_string(i) + ".bin")) == sample(extraBytes, i));
}
} // namespace filebatch
