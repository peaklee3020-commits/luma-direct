// Screenshot-only target. Rendering is restricted to the application's
// own offscreen views and the built-in synthetic device directory.
#define LUMA_UI_TEST
#include "../native/mac/main.mm"
#include "mac-vault.hpp"

@implementation LDDesktop
+ (BOOL)canCapture {
    abort();
}
+ (BOOL)canControl {
    abort();
}
- (instancetype)initWithLink:(luma::Connection)link settings:(LDConfig)cfg error:(luma::Error)error {
    abort();
}
- (void)start {
    abort();
}
- (void)stop {
}
@end
