#include "platform.hpp"
#include "../shared/access.hpp"
#include <dpapi.h>

namespace luma {
#ifdef LUMA_VAULT_TEST
static constexpr wchar_t store[] = L"Software\\Luma Direct Vault Test";
#else
static constexpr wchar_t store[] = L"Software\\Luma Direct";
#endif
static constexpr wchar_t name[] = L"DeviceCredentialsV2";
Vault readVault() {
    DWORD n = 0;
    auto rc = RegGetValueW(HKEY_CURRENT_USER, store, name, RRF_RT_REG_BINARY, nullptr, nullptr, &n);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND)
        return Vault(ld_vault_open(nullptr, 0));
    if (rc != ERROR_SUCCESS || !n || n > 32768)
        return {};
    Bytes data(n);
    if (RegGetValueW(HKEY_CURRENT_USER, store, name, RRF_RT_REG_BINARY, nullptr, data.data(), &n) !=
        ERROR_SUCCESS)
        return {};
    DATA_BLOB input{n, data.data()}, plain{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain))
        return {};
    Vault result(plain.cbData ? ld_vault_open(plain.pbData, plain.cbData) : nullptr);
    SecureZeroMemory(plain.pbData, plain.cbData);
    LocalFree(plain.pbData);
    return result;
}
bool storeVault(const LDVault* v) {
    uint8_t label[280]{};
    LDWebInfo first{};
    if (!ld_vault_flags(v) && !ld_vault_label(v, 0, label, sizeof(label)) && !ld_web_info(v, 0, &first)) {
        auto rc = RegDeleteKeyValueW(HKEY_CURRENT_USER, store, name);
        return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND;
    }
    SecretBuffer tmp;
    auto n = ld_vault_encode(v, tmp.data, sizeof(tmp.data));
    if (!n)
        return false;
    DATA_BLOB raw{DWORD(n), tmp.data}, encrypted{};
    if (!CryptProtectData(&raw, L"Luma Direct", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                          &encrypted))
        return false;
    auto rc = RegSetKeyValueW(HKEY_CURRENT_USER, store, name, REG_BINARY, encrypted.pbData, encrypted.cbData);
    LocalFree(encrypted.pbData);
    return rc == ERROR_SUCCESS;
}
} // namespace luma
