#pragma once
#import <Foundation/Foundation.h>
#include "../shared/update.hpp"

// One short-lived, cookie-free HTTPS session per request. Never attach browser,
// vault, GitHub CLI, VPN or remote desktop credentials to update requests.
static bool lumaUpdateURL(NSURL* url) {
    return [url.scheme.lowercaseString isEqual:@"https"] && (!url.port || url.port.integerValue == 443) &&
           !url.user && !url.password &&
           luma::updates::allowedHost(url.host.lowercaseString.UTF8String ?: "");
}

@interface LumaUpdateFetch : NSObject <NSURLSessionDataDelegate> {
  @public
    luma::updates::Sink* sink;
    dispatch_semaphore_t done;
    bool ok;
    unsigned redirects;
}
@end
@implementation LumaUpdateFetch
- (void)URLSession:(NSURLSession*)session
                          task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)response
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))handler {
    handler(++redirects <= 5 && lumaUpdateURL(request.URL) ? request : nil);
}
- (void)URLSession:(NSURLSession*)session
              dataTask:(NSURLSessionDataTask*)task
    didReceiveResponse:(NSURLResponse*)response
     completionHandler:(void (^)(NSURLSessionResponseDisposition))handler {
    ok = [response isKindOfClass:NSHTTPURLResponse.class] &&
         ((NSHTTPURLResponse*)response).statusCode == 200 && lumaUpdateURL(response.URL) &&
         response.expectedContentLength <= (int64_t)sink->limit;
    handler(ok ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
    if (!sink->write(data.bytes, data.length)) {
        ok = false;
        [task cancel];
    }
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    ok = ok && !error && sink->ok();
    dispatch_semaphore_signal(done);
}
@end

namespace luma::updates {
inline bool fetchMac(const std::string& address, Sink& target) {
    @autoreleasepool {
        auto url = [NSURL URLWithString:[NSString stringWithUTF8String:address.c_str()]];
        if (target.cancelled() || !lumaUpdateURL(url))
            return false;
        auto request = [NSMutableURLRequest requestWithURL:url];
        [request setValue:@"LumaDirect-Updater" forHTTPHeaderField:@"User-Agent"];
        [request setValue:@"identity" forHTTPHeaderField:@"Accept-Encoding"];
        auto config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        config.HTTPShouldSetCookies = NO;
        config.URLCredentialStorage = nil;
        config.URLCache = nil;
        config.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
        config.timeoutIntervalForRequest = 20;
        config.timeoutIntervalForResource = target.limit > 512 * 1024 ? 600 : 35;
        auto delegate = [LumaUpdateFetch new];
        delegate->sink = &target;
        delegate->done = dispatch_semaphore_create(0);
        auto session = [NSURLSession sessionWithConfiguration:config delegate:delegate delegateQueue:nil];
        auto task = [session dataTaskWithRequest:request];
        [task resume];
        while (
            dispatch_semaphore_wait(delegate->done, dispatch_time(DISPATCH_TIME_NOW, 250 * NSEC_PER_MSEC))) {
            if (target.cancelled())
                [task cancel];
        }
        [session finishTasksAndInvalidate];
        return delegate->ok;
    }
}
} // namespace luma::updates
