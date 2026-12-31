// Store the three full-size test buffers as opaque sRGB PNGs.
#include "quality-common.hpp"
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <Foundation/Foundation.h>
int main() {
    @autoreleasepool {
        for (NSString* kind in @[ @"source", @"old", @"new" ]) {
            NSString* path = [NSString stringWithFormat:@"target/quality-%@", kind];
            auto pixels = quality::read([[path stringByAppendingString:@".bgra"] fileSystemRepresentation]);
            auto provider = CGDataProviderCreateWithData(nullptr, pixels.data(), pixels.size() * 4, nullptr);
            auto cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            auto cg = CGImageCreate(quality::w, quality::h, 8, 32, quality::w * 4, cs,
                                    unsigned(kCGImageAlphaNoneSkipFirst) | kCGBitmapByteOrder32Little,
                                    provider, nullptr, false, kCGRenderingIntentDefault);
            auto url = [NSURL fileURLWithPath:[path stringByAppendingString:@".png"]];
            auto sink =
                CGImageDestinationCreateWithURL((__bridge CFURLRef)url, CFSTR("public.png"), 1, nullptr);
            assert(sink && cg);
            CGImageDestinationAddImage(sink, cg, nullptr);
            assert(CGImageDestinationFinalize(sink));
            CFRelease(sink);
            CGImageRelease(cg);
            CGDataProviderRelease(provider);
            CGColorSpaceRelease(cs);
        }
    }
}
