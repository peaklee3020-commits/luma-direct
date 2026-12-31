#pragma once
#include "../native/shared/access.hpp"
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>

// This fixture is used only by the synthetic loopback peers. The Chrome
// harness sends one byte per edit over a private pipe, after the first frame.
class BrowserRefresh {
    bool active;
    luma::Vault snapshot;
    std::future<int> command;
    bool changed = false, revoked = false;

    void next() {
        command = std::async(std::launch::async, [] { return std::fgetc(stdin); });
    }

  public:
    explicit BrowserRefresh(bool view) {
        const char* value = std::getenv("LUMA_BROWSER_REFRESH");
        active = view && value && std::strcmp(value, "1") == 0;
    }
    const LDVault* initial(const luma::Vault& source) const { return active ? nullptr : source.get(); }
    void ready(LDSession* session, const luma::Vault& source) {
        if (!active)
            return;
        // Start without credentials. Publish the first grant only after the
        // native transport is already advertising readiness.
        snapshot = luma::copyVault(source);
        assert(snapshot && ld_refresh_access(session, snapshot.get()));
        next();
    }
    void tick(LDSession* session) {
        if (!active || revoked || command.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return;
        const int ch = command.get();
        assert(!ld_prepare_rebind(session));
        if (!changed) {
            assert(ch == 'm');
            assert(ld_web_add(snapshot.get(), "Spare", 1));
            assert(ld_refresh_access(session, snapshot.get()));
            assert(ld_web_change(snapshot.get(), 1, 3)); // rotate the spare
            assert(ld_refresh_access(session, snapshot.get()));
            assert(ld_web_change(snapshot.get(), 1, 4)); // remove the spare
            assert(ld_refresh_access(session, snapshot.get()));
            assert(ld_vault_configure(snapshot.get(), LD_ACCESS_PERSONAL, "test-only"));
            assert(ld_refresh_access(session, snapshot.get()));
            changed = true;
            next();
            std::puts("EDITED");
            std::fflush(stdout);
        } else {
            assert(ch == 'r');
            assert(ld_web_change(snapshot.get(), 0, 2)); // disable the active grant
            assert(ld_refresh_access(session, snapshot.get()));
            revoked = true;
        }
    }
    void checkEnd(const LDEvent& event) const {
        if (active)
            assert(changed && revoked && std::strstr(event.text, "浏览器链接已失效"));
    }
};
