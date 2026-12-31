// Keep VideoToolbox and the app's encoder intact. Delay the output callback
// so we can put two or three real frames in flight and fail an earlier one.
// No capture, UI, connection, or user settings are involved.
#include "../native/mac/codec.hpp"
#include <cstdio>
#include <deque>

namespace {
struct Completion {
    void *encoder, *token;
    CMSampleBufferRef sample;
};
std::deque<Completion> held;
VTCompressionOutputCallback deliver;
void deferOutput(void* encoder, void* token, OSStatus status, VTEncodeInfoFlags flags,
                 CMSampleBufferRef sample) {
    assert(!status && !(flags & kVTEncodeInfo_FrameDropped) && sample);
    CFRetain(sample);
    held.push_back({encoder, token, sample});
}
OSStatus captureOutput(CFAllocatorRef allocator, int32_t width, int32_t height, CMVideoCodecType codec,
                       CFDictionaryRef spec, CFDictionaryRef attributes, CFAllocatorRef dataAllocator,
                       VTCompressionOutputCallback callback, void* user, VTCompressionSessionRef* session) {
    deliver = callback;
    return VTCompressionSessionCreate(allocator, width, height, codec, spec, attributes, dataAllocator,
                                      deferOutput, user, session);
}
} // namespace

#define VTCompressionSessionCreate captureOutput
#include "../native/mac/codec.mm"
#undef VTCompressionSessionCreate

namespace {
enum class Fault { None, Error, Dropped, Rejected, MissingSyncFlag, IgnoredForce };
void check(unsigned codec, bool web) {
    // 4K60 WebRTC has a third encoder slot. The other paths have two.
    const unsigned w = web ? 3840 : 640, h = web ? 2160 : 360;
    LDConfig cfg{LD_WINDOWS, w, 60, web ? 100u : 40u, codec, LD_SHARP};
    unsigned delivered = 0, decoded = 0;
    bool reject = false, expectKey = true;
    luma::Decoder decoder([&](CVPixelBufferRef pixel) {
        assert(CVPixelBufferGetWidth(pixel) >= w && CVPixelBufferGetHeight(pixel) >= h);
        ++decoded;
    });
    luma::Encoder encoder([&](const luma::Bytes& bytes, unsigned format, bool key) {
        assert(format == codec);
        if (reject)
            return false;
        assert(key == expectKey);
        LDMedia frame{bytes.data(), bytes.size(), w, h, format, unsigned(key), {}, 0, nullptr, {}};
        assert(decoder.feed(frame));
        ++delivered;
        return true;
    });
    assert(encoder.prepare({w, h}, cfg, web));
    if (codec == LD_HEVC && encoder.codec() != codec) {
        puts("SKIP HEVC hardware unavailable");
        return;
    }
    CVPixelBufferRef pixel = nullptr;
    auto attrs = @{(__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}};
    assert(!CVPixelBufferCreate(nullptr, w, h, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                (__bridge CFDictionaryRef)attrs, &pixel));
    assert(!CVPixelBufferLockBaseAddress(pixel, 0));
    for (unsigned p : {0u, 1u})
        memset(CVPixelBufferGetBaseAddressOfPlane(pixel, p), p ? 128 : 80,
               CVPixelBufferGetBytesPerRowOfPlane(pixel, p) * CVPixelBufferGetHeightOfPlane(pixel, p));
    assert(!CVPixelBufferUnlockBaseAddress(pixel, 0));
    unsigned tick = 0;
    auto submit = [&](bool force = false) {
        assert(encoder.ready());
        assert(encoder.submit(pixel, CMTimeMake(tick++, 60), force, cfg.mbps * 1000));
    };
    auto finish = [&](Fault fault = Fault::None) {
        encoder.flush();
        assert(!held.empty());
        auto [owner, token, sample] = held.front();
        held.pop_front();
        assert(owner == &encoder);
        if (fault == Fault::MissingSyncFlag || fault == Fault::IgnoredForce) {
            CMSampleBufferRef copy = nullptr;
            assert(!CMSampleBufferCreateCopy(nullptr, sample, &copy));
            CFRelease(sample);
            sample = copy;
            auto attrs = CMSampleBufferGetSampleAttachmentsArray(sample, true);
            auto flags = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attrs, 0);
            if (fault == Fault::MissingSyncFlag) {
                assert(!token && CFDictionaryContainsKey(flags, kCMSampleAttachmentKey_NotSync));
                CFDictionaryRemoveValue(flags, kCMSampleAttachmentKey_NotSync);
            } else {
                assert(token);
                CFDictionarySetValue(flags, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
            }
        }
        reject = fault == Fault::Rejected;
        deliver(owner, token, fault == Fault::Error ? -1 : 0,
                fault == Fault::Dropped ? kVTEncodeInfo_FrameDropped : 0,
                fault == Fault::Error ? nullptr : sample);
        reject = false;
        CFRelease(sample);
    };
    submit(true);
    submit();
    finish();
    expectKey = false;
    finish();
    assert(delivered == 2 && decoded == 2 && encoder.idle());

    for (auto fault : {Fault::Error, Fault::Dropped, Fault::Rejected}) {
        auto before = delivered;
        submit(true);
        submit();
        if (web)
            submit();
        assert(!encoder.ready());
        finish(fault);
        assert(encoder.needsKey() && encoder.ready() && !encoder.idle());
        // A request has been submitted before the older P callback arrives.
        // Only delivery of the repair picture can restore the reference.
        submit();
        assert(!encoder.needsKey());
        finish();
        if (web)
            finish();
        assert(delivered == before && !encoder.idle() && !encoder.needsKey());
        expectKey = true;
        finish();
        assert(encoder.idle() && delivered == before + 1);
        expectKey = false;
        submit();
        finish();
        assert(delivered == before + 2 && decoded == delivered && encoder.idle());
    }
    // Losing the repair itself must leave the gate closed. A stale P
    // without NotSync metadata cannot pass for the requested keyframe.
    auto before = delivered;
    submit(true);
    finish(Fault::Error);
    submit();
    submit();
    finish(Fault::Rejected);
    assert(encoder.needsKey());
    submit();
    finish(Fault::MissingSyncFlag);
    assert(delivered == before && !encoder.needsKey());
    finish(Fault::IgnoredForce);
    assert(delivered == before && encoder.needsKey() && !encoder.idle());
    expectKey = true;
    submit();
    finish();
    assert(encoder.idle() && delivered == before + 1 && decoded == delivered);
    assert(held.empty());
    CVPixelBufferRelease(pixel);
    printf("PASS %s %s reference recovery, %u decoded frames\n", web ? "WebRTC" : "native",
           codec == LD_HEVC ? "HEVC" : "H.264", decoded);
}
} // namespace
int main() {
    @autoreleasepool {
        check(LD_AVC, false);
        check(LD_HEVC, false);
        check(LD_AVC, true);
    }
}
