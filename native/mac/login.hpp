#pragma once
#import <ServiceManagement/ServiceManagement.h>
#import <ServiceManagement/SMErrors.h>

namespace luma {
enum class LoginState { Off, On, Approval, Unavailable };

#if defined(LUMA_VAULT_TEST) || defined(LUMA_UI_TEST)
// Host UI fixtures must never touch the user's real login items.
inline LoginState fixtureLogin = LoginState::Off;
inline LoginState loginState() {
    return fixtureLogin;
}
inline LoginState setLogin(bool enabled) {
    return fixtureLogin = enabled ? LoginState::On : LoginState::Off;
}
#else
inline LoginState loginState() {
    auto app = SMAppService.mainAppService;
    if (!app)
        return LoginState::Unavailable;
    switch (app.status) {
    case SMAppServiceStatusNotRegistered:
        return LoginState::Off;
    case SMAppServiceStatusEnabled:
        return LoginState::On;
    case SMAppServiceStatusRequiresApproval:
        return LoginState::Approval;
    default:
        return LoginState::Unavailable;
    }
}

// Called only by the explicit login-item toggle. macOS owns the permission
// and the item launches this regular, visible app after user sign-in.
inline LoginState setLogin(bool enabled) {
    const auto before = loginState();
    if (before == LoginState::Unavailable ||
        (enabled ? before != LoginState::Off : before == LoginState::Off))
        return before;
    auto app = SMAppService.mainAppService;
    NSError* error = nil;
    bool applied = enabled ? [app registerAndReturnError:&error] : [app unregisterAndReturnError:&error];
    const auto after = loginState();
    if (applied || (enabled && (after == LoginState::On || after == LoginState::Approval)) ||
        (!enabled && after == LoginState::Off))
        return after;
    if (enabled && error.code == kSMErrorLaunchDeniedByUser)
        return LoginState::Approval;
    return LoginState::Unavailable;
}
#endif
} // namespace luma
