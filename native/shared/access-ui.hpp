#pragma once
#include "access.hpp"
#include "binding.hpp"
#ifdef _WIN32
#include "../windows/login.hpp"
#else
#include "../mac/login.hpp"
#endif

namespace luma::ui {
// Keep OS startup, interface selection and credential changes staged until
// Save. Never register a login item while a password is still being entered.
enum class AccessChange { Waiting, Startup, Personal, Confirm };
enum class AccessResult {
    Saved,
    InvalidPassword,
    NetworkFailed,
    VaultFailed,
    RestoreFailed,
    LoginPending,
    LoginFailed
};
struct AccessForm {
    std::string saved;
    std::vector<BindOption> options;
    LoginState login;
    bool waiting, startup, personal, confirm;
    bool firstEnable, implicitWait = false, removedDevice = false;
    unsigned current = 0;
    AccessForm(const Vault& vault, std::string selected)
        : saved(std::move(selected)), options(bindingOptions(saved)), login(loginState()),
          waiting(enabled(vault)), startup(loginChecked()),
          personal(ld_vault_flags(vault.get()) == LD_ACCESS_PERSONAL),
          confirm(ld_vault_flags(vault.get()) == LD_ACCESS_ASK), firstEnable(!waiting) {
        current = index(saved);
    }
    unsigned index(const std::string& key) const {
        for (unsigned i = 0; i < options.size(); ++i)
            if (options[i].key == key)
                return i;
        return unsigned(options.size());
    }
    const char* hint(unsigned selected) const {
        if (selected >= options.size())
            return "请选择可用的共享网卡。";
        const auto& key = options[selected].key;
        if (key == "auto")
            return "优先 NetBird，其次 Tailscale 和局域网。";
        if (key.empty())
            return "局域网和 VPN 均可作为连接和网页入口。";
        return "登录和网页使用此网卡，离线时等待恢复。";
    }
    bool loginChecked() const { return login == LoginState::On || login == LoginState::Approval; }
    void toggle(AccessChange control, bool checked) {
        switch (control) {
        case AccessChange::Waiting:
            waiting = checked;
            implicitWait = false;
            if (!waiting)
                startup = false;
            break;
        case AccessChange::Startup:
            if (login == LoginState::Unavailable)
                return;
            startup = checked;
            if (startup) {
                implicitWait = !waiting;
                waiting = true;
            } else if (implicitWait)
                waiting = implicitWait = false;
            break;
        case AccessChange::Personal:
            if (waiting)
                personal = checked;
            break;
        case AccessChange::Confirm:
            if (waiting && !personal)
                confirm = checked;
            break;
        }
        if (waiting && firstEnable) {
            personal = true;
            firstEnable = false;
        }
    }
    unsigned flags() const {
        return !waiting   ? LD_ACCESS_OFF
               : personal ? LD_ACCESS_PERSONAL
               : confirm  ? LD_ACCESS_ASK
                          : LD_ACCESS_PASSWORD;
    }
    // Validate a clone first. An interface that cannot be persisted must
    // never cause a narrower request to start listening on all interfaces.
    template <class SaveNetwork>
    AccessResult apply(Vault& vault, const Vault& draft, const char* secret, unsigned selection,
                       SaveNetwork write) {
        auto want = flags();
        bool update =
            removedDevice || want != ld_vault_flags(vault.get()) || (waiting && secret && secret[0]);
        auto next = copyVault(draft);
        if (!next)
            return AccessResult::VaultFailed;
        if (update && !ld_vault_configure(next.get(), want, waiting ? secret : ""))
            return AccessResult::InvalidPassword;
        if (selection >= options.size())
            return AccessResult::NetworkFailed;
        auto& key = options[selection].key;
        bool changed = key != saved;
        if (changed && !write(key))
            return AccessResult::NetworkFailed;
        if (update && !commit(vault, std::move(next))) {
            if (changed && !write(saved))
                return AccessResult::RestoreFailed;
            return AccessResult::VaultFailed;
        }
        if (startup != loginChecked() && login != LoginState::Unavailable) {
            auto state = setLogin(startup);
            if (startup && state == LoginState::Approval)
                return AccessResult::LoginPending;
            if (state != (startup ? LoginState::On : LoginState::Off))
                return AccessResult::LoginFailed;
        }
        return AccessResult::Saved;
    }
};
} // namespace luma::ui
