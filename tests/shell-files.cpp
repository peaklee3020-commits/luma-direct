// Synthetic clipboard blocks only. No Shell providers, files or clipboard APIs.
#include "../native/windows/shell-files.hpp"
#include <cassert>
#include <cstdio>

namespace sf = luma::shellfiles;
using Bytes = std::vector<unsigned char>;
using Names = std::vector<std::wstring>;

static Bytes filename(std::wstring_view s) {
    Bytes bytes;
    for (auto c : s) {
        bytes.push_back(static_cast<unsigned char>(c));
        bytes.push_back(static_cast<unsigned char>(c >> 8));
    }
    bytes.insert(bytes.end(), {0, 0});
    return bytes;
}
static void accepted(std::wstring input, const std::wstring& expected) {
    const auto bytes = filename(input);
    assert(sf::paths(bytes) == Names{expected});
    assert(sf::normalize(input) && input == expected);
    assert(sf::normalize(input) && input == expected);
}
static void rejected(std::wstring input) {
    const auto original = input;
    assert(!sf::normalize(input) && input == original);
    assert(sf::paths(filename(input)).empty());
}
static void names() {
    const std::wstring emoji = {wchar_t(0xd83c), wchar_t(0xdf0d)};
    const std::wstring extended = L"\\\\?\\";
    for (const auto& name :
         {L"C:\\项目\\简历.txt", L"z:\\a b\\Résumé (1).pdf", L"d:\\الملفات\\データ\\문서",
          L"D:\\folder.noext\\.config", L"C:\\COM10\\account.txt", L"C:\\auxiliary\\null\\conifer",
          L"F:\\same\\same", L"C:\\目录\\folder", L"C:\\name..with spaces.txt"}) {
        accepted(name, name);
        accepted(extended + name, name);
        accepted(std::wstring(name) + L"\\", name);
    }
    accepted(L"c:/中文/hello " + emoji + L"/", L"c:\\中文\\hello " + emoji);
    accepted(extended + L"C:\\a\\" + emoji, L"C:\\a\\" + emoji);
    std::wstring longName = L"D:\\";
    for (int i = 0; i < 128; ++i)
        longName += L"long folder name\\";
    longName += L"long name.txt";
    accepted(longName, longName);
    accepted(extended + longName, longName);
    std::wstring longest = L"C:\\";
    while (longest.size() + 256 < 32766)
        longest += std::wstring(255, L'a') + L"\\";
    longest.resize(32766, L'b');
    accepted(longest, longest);
    rejected(longest + L"b");
    rejected(L"C:\\" + std::wstring(256, L'a'));
    for (const auto& path : {L"",
                             L"relative",
                             L"c:",
                             L"C:\\",
                             L"C:\\\\",
                             L"C:relative",
                             L"\\folder",
                             L"\\\\server\\share\\item",
                             L"//host/f",
                             L"file:///C:/temp",
                             L"https://example.invalid",
                             L"::token",
                             L"\\\\.\\C:\\file",
                             L"\\\\?\\UNC\\server\\file",
                             L"\\\\?\\GLOBALROOT\\Device\\item",
                             L"\\\\?\\C:/text",
                             L"\\\\?\\C:\\root\\..\\secret",
                             L"\\\\?\\C:\\end. ",
                             L"C:\\a\\\\b",
                             L"C:\\a//b",
                             L"C:\\name\\\\",
                             L"C:\\.\\f",
                             L"C:\\..",
                             L"C:\\x..\\a",
                             L"C:\\a \\file",
                             L"C:\\name.",
                             L"C:\\name:stream",
                             L"C:\\a\nb",
                             L"C:\\link\u202etxt",
                             L"C:\\name?|*<>",
                             L"9:\\letter",
                             L"C:\\NUL",
                             L"C:\\NuL.txt",
                             L"C:\\prn .bin",
                             L"D:\\conin$",
                             L"C:\\AUX\\dir",
                             L"D:\\lpt1.log",
                             L"C:\\CoM\u00b2.txt",
                             L"C:\\CLOCK$",
                             L"C:\\conout$.txt"})
        rejected(path);
    for (auto unit : {0xd800, 0xdbff, 0xdc00, 0xdfff}) {
        rejected(std::wstring(L"C:\\a") + wchar_t(unit));
        rejected(std::wstring(L"C:\\a") + wchar_t(unit) + L"b");
    }
    rejected(std::wstring(L"C:\\a\0b", 6));
    auto data = filename(L"C:\\one");
    for (size_t n = 0; n < data.size(); ++n)
        assert(sf::paths(Bytes(data.begin(), data.begin() + n)).empty());
    data.insert(data.end(), 12, 0);
    assert(sf::paths(data) == Names{L"C:\\one"});
    data.back() = 1;
    assert(sf::paths(data).empty());
    auto another = filename(L"C:\\two");
    data = filename(L"C:\\one");
    data.insert(data.end(), another.begin(), another.end());
    assert(sf::paths(data).empty());
    data = filename(L"C:\\one");
    data.resize(65538);
    assert(sf::paths(data).empty());
}

static void u32(Bytes& block, size_t offset, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        block[offset + i] = static_cast<unsigned char>(value >> (8 * i));
}
static void selections() {
    // The two child items below are levels of one relative PIDL, not two files.
    Bytes raw{1, 0, 0, 0, 12, 0, 0, 0, 14, 0, 0, 0, 0, 0, 3, 0, 17, 4, 0, 13, 4, 0, 0};
    assert(sf::singleItem(raw) && sf::paths(raw).empty());
    for (size_t n = 0; n < raw.size(); ++n)
        assert(!sf::singleItem(Bytes(raw.begin(), raw.begin() + n)));
    for (uint32_t n : {0u, 2u, 4096u, 0x80000000u, 0xffffffffu}) {
        auto bad = raw;
        u32(bad, 0, n);
        assert(!sf::singleItem(bad));
    }
    for (size_t field : {4u, 8u})
        for (uint32_t offset : {0u, 11u, 13u, 15u, 16u, 23u, 0xffffffffu}) {
            auto bad = raw;
            u32(bad, field, offset);
            assert(!sf::singleItem(bad));
        }
    for (int length : {0, 1, 2, 8, 9, 255, 65535}) {
        auto bad = raw;
        bad[14] = static_cast<unsigned char>(length);
        bad[15] = static_cast<unsigned char>(length >> 8);
        assert(!sf::singleItem(bad));
    }
    auto bad = raw;
    u32(bad, 8, 12);
    assert(!sf::singleItem(bad));
    bad = raw;
    bad.resize(16); // Empty child.
    bad[14] = 0;
    assert(!sf::singleItem(bad));
    Bytes nested{1, 0, 0, 0, 12, 0, 0, 0, 17, 0, 0, 0, 3, 0, 23, 0, 0, 3, 0, 11, 0, 0};
    assert(sf::singleItem(nested));
    u32(nested, 4, 17);
    u32(nested, 8, 12);
    assert(sf::singleItem(nested));
    raw.resize(32, 0);
    assert(sf::singleItem(raw));
    raw.back() = 1;
    assert(!sf::singleItem(raw));
    raw.back() = 0;
    raw.resize(1024 * 1024 + 1, 0);
    assert(!sf::singleItem(raw));
}
int main() {
    names();
    selections();
    puts("PASS FileNameW, lexical drive paths, Unicode, long names and CIDA boundaries");
}
