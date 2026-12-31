// Runs only in an empty, disposable Wine prefix created by test-windows-update.sh.
// No listener or user UI. Exercise the installed updater, original DPAPI store and
// a synthetic trusted Mac entry before and after replacing this executable.
#include "../native/windows/update-install.hpp"
#include "../native/shared/access.hpp"
#include <bcrypt.h>
#include <cassert>
#include <fstream>

using namespace luma;
using namespace luma::updates;

static void createMockVault() {
    const std::string peer = "192.0.2.17";
    Bytes mock = {'L', 'D', 'V', '2', 0, 1, 0, LD_MAC, uint8_t(peer.size())};
    mock.insert(mock.end(), peer.begin(), peer.end());
    auto len = mock.size();
    mock.resize(len + 48);
    assert(BCryptGenRandom(nullptr, mock.data() + len, 48, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
    Vault v(ld_vault_open(mock.data(), mock.size()));
    assert(v && !deviceLabel(v, 0).empty());
    assert(ld_vault_configure(v.get(), LD_ACCESS_PERSONAL, "test-only"));
    assert(storeVault(v.get()));
}

static void verifyVault() {
    auto v = readVault();
    assert(v && enabled(v) && !deviceLabel(v, 0).empty());
    auto peers = trustedPeers(v);
    assert(peers.size() == 1 && peers[0].starts_with("192.0.2.17"));
}

int wmain(int argc, wchar_t** argv) {
    if (!GetProcAddress(GetModuleHandleW(L"ntdll"), "wine_get_version") || !getenv("LUMA_UPDATE_FIXTURE") ||
        argc != 2)
        return 2;
    std::wstring action = argv[1];
    if (action == L"--check-install")
        return BUILD == 3 ? 1 : 0;
    if (action == L"--expect-blocked")
        return registeredInstallation() ? 1 : 0;
    if (action == L"--create") {
        createMockVault();
        verifyVault();
        return 0;
    }
    if (action == L"--relaunch-after-update" || action == L"--update-failed") {
        verifyVault();
        std::ofstream("launched.txt") << BUILD;
        return 0;
    }
    if (action == L"--upgrade") {
        assert(registeredInstallation());
        verifyVault();
        std::ifstream image("next.exe", std::ios::binary), metadata("next.sha256", std::ios::binary);
        Bytes bytes{std::istreambuf_iterator<char>(image), {}};
        Hash hash{};
        assert(!bytes.empty() && metadata.read(reinterpret_cast<char*>(hash.data()), hash.size()));
        LDUpdateInfo info{};
        info.size = bytes.size();
        Cancel stop{false};
        hash[0] ^= 1;
        auto bad = stageWindows(info, bytes, hash, stop);
        assert(!bad.prepared && bad.failure == Failure::Integrity);
        hash[0] ^= 1;
        auto result = stageWindows(info, bytes, hash, stop);
        assert(result.prepared);
        auto win = std::static_pointer_cast<WinPrepared>(result.prepared);
        assert(!DeleteFileW(win->path.c_str()));
        assert(win->launch());
        return 0;
    }
    return 1;
}
