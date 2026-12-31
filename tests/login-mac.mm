// No system service is instantiated. The script checks linked symbols too.
#import <ServiceManagement/ServiceManagement.h>
#import <ServiceManagement/SMErrors.h>
#include <cassert>
#include <cstdio>
@interface FixtureLogin : NSObject
@property SMAppServiceStatus status;
@property NSUInteger registrations;
@property NSUInteger removals;
@property NSInteger error;
@property bool pending;
+ (FixtureLogin*)mainAppService;
- (BOOL)registerAndReturnError:(NSError**)error;
- (BOOL)unregisterAndReturnError:(NSError**)error;
@end
@implementation FixtureLogin
+ (FixtureLogin*)mainAppService {
    static FixtureLogin* service = [FixtureLogin new];
    return service;
}
- (BOOL)registerAndReturnError:(NSError**)error {
    ++_registrations;
    if (_error) {
        if (error)
            *error = [NSError errorWithDomain:@"fixture" code:_error userInfo:nil];
        return NO;
    }
    _status = _pending ? SMAppServiceStatusRequiresApproval : SMAppServiceStatusEnabled;
    return YES;
}
- (BOOL)unregisterAndReturnError:(NSError**)error {
    ++_removals;
    if (_error) {
        if (error)
            *error = [NSError errorWithDomain:@"fixture" code:_error userInfo:nil];
        return NO;
    }
    _status = SMAppServiceStatusNotRegistered;
    return YES;
}
@end
#define SMAppService FixtureLogin
#include "../native/mac/login.hpp"
#undef SMAppService
int main() {
    @autoreleasepool {
        using namespace luma;
        auto service = FixtureLogin.mainAppService;
        assert(loginState() == LoginState::Off);
        assert(setLogin(false) == LoginState::Off);
        assert(service.registrations == 0 && service.removals == 0);
        assert(setLogin(true) == LoginState::On);
        assert(setLogin(true) == LoginState::On);
        assert(loginState() == LoginState::On && service.registrations == 1);
        service.error = kSMErrorAuthorizationFailure;
        assert(setLogin(false) != LoginState::Off);
        assert(loginState() == LoginState::On);
        service.error = 0;
        assert(setLogin(false) == LoginState::Off);
        service.pending = true;
        assert(setLogin(true) == LoginState::Approval);
        assert(loginState() == LoginState::Approval);
        assert(setLogin(true) == LoginState::Approval && service.registrations == 2);
        assert(setLogin(false) == LoginState::Off);
        service.error = kSMErrorLaunchDeniedByUser;
        assert(setLogin(true) == LoginState::Approval);
        service.error = kSMErrorInvalidSignature;
        assert(setLogin(true) == LoginState::Unavailable);
        service.status = SMAppServiceStatusNotFound;
        assert(loginState() == LoginState::Unavailable);
        assert(setLogin(true) == LoginState::Unavailable && service.registrations == 4);
    }
    puts("PASS macOS login item mock: opt-in, idempotence, approval, signature error and unregister");
}
