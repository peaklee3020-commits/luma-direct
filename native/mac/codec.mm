#include "codec.hpp"

namespace luma {
namespace {
bool enabled(VTSessionRef session, CFStringRef property) {
    CFTypeRef value = nullptr;
    if (!session || VTSessionCopyProperty(session, property, nullptr, &value) != noErr || !value)
        return false;
    bool on = CFEqual(value, kCFBooleanTrue);
    CFRelease(value);
    return on;
}
bool parameter(CMFormatDescriptionRef desc, unsigned codec, size_t i, const uint8_t** data, size_t* size,
               size_t* count, int* length) {
    if (codec == LD_HEVC)
        return CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(desc, i, data, size, count, length) ==
               noErr;
    return CMVideoFormatDescriptionGetH264ParameterSetAtIndex(desc, i, data, size, count, length) == noErr;
}
} // namespace
bool Encoder::hardware() const {
    return enabled(session, kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder);
}
void Encoder::flush() {
    if (session)
        VTCompressionSessionCompleteFrames(session, kCMTimeInvalid);
}
void Encoder::close() {
    if (session) {
        flush();
        VTCompressionSessionInvalidate(session);
        CFRelease(session);
        session = nullptr;
    }
}
void Encoder::applyBitrate(unsigned kbps) {
    rate = kbps;
    VTSessionSetProperty(session, kVTCompressionPropertyKey_AverageBitRate,
                         (__bridge CFNumberRef) @(rate * 1000));
    if (webStream) {
        // AverageBitRate alone lets scene changes consume the next second's
        // budget. Bound the WebRTC peak over a short window while allowing
        // variation between pictures. Older hardware can ignore this hint.
        constexpr double seconds = 0.15;
        constexpr double headroom = 1.20;
        auto maxBytes = (int)llround(rate * 125 * seconds * headroom);
        VTSessionSetProperty(session, kVTCompressionPropertyKey_DataRateLimits,
                             (__bridge CFArrayRef) @[ @(maxBytes), @(seconds) ]);
    }
}
bool Encoder::open(Size size, LDConfig cfg, unsigned codec, bool desktop60) {
    close();
    pending = 0;
    needsVideoStart = false;
    reference = Reference::Ready;
    format = codec;
    NSMutableDictionary* spec =
        [@{(__bridge NSString*)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder : @YES}
            mutableCopy];
    if (codec == LD_HEVC)
        spec[(__bridge NSString*)kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder] = @YES;
    // RealTime + no reordering. The LowLatencyRateControl preset may select a software path.
    auto type = codec == LD_HEVC ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264;
    if (VTCompressionSessionCreate(nullptr, size.w, size.h, type, (__bridge CFDictionaryRef)spec, nullptr,
                                   nullptr, compressed, this, &session) != noErr)
        return false;
    auto set = [&](CFStringRef name, id value) {
        return VTSessionSetProperty(session, name, (__bridge CFTypeRef)value);
    };
    set(kVTCompressionPropertyKey_RealTime, @YES);
    set(kVTCompressionPropertyKey_AllowFrameReordering, @NO);
    set(kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, @YES);
    set(kVTCompressionPropertyKey_MaxFrameDelayCount, @1);
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
    // Stabilise sustained H.264 encoding at the default desktop profile.
    // On faster / larger profiles this hint can reduce hardware throughput.
    if (@available(macOS 15, *)) {
        if (desktop60)
            set(kVTCompressionPropertyKey_SuggestedLookAheadFrameCount, @0);
    }
#endif
    set(kVTCompressionPropertyKey_ExpectedFrameRate, @(cfg.fps));
    // Refresh immediately on a decoder request, but avoid regular bursts
    // of very large IDR pictures on native and browser connections.
    // Large 2K/4K IDRs used to compete with interactive data every two
    // seconds. Both native and WebRTC clients can force immediate recovery.
    unsigned interval = desktop60 ? 8 : webStream ? 6 : std::max(size.w, size.h) >= 2560 ? 8 : 2;
    set(kVTCompressionPropertyKey_MaxKeyFrameInterval, @(cfg.fps * interval));
    set(kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, @(interval));
    set(kVTCompressionPropertyKey_ProfileLevel,
        (__bridge id)(codec == LD_HEVC ? kVTProfileLevel_HEVC_Main_AutoLevel
                                       : kVTProfileLevel_H264_High_AutoLevel));
    set(kVTCompressionPropertyKey_ColorPrimaries, (__bridge id)kCVImageBufferColorPrimaries_ITU_R_709_2);
    set(kVTCompressionPropertyKey_YCbCrMatrix, (__bridge id)kCVImageBufferYCbCrMatrix_ITU_R_709_2);
    // SHARP capture supplies sRGB BGRA, also sent verbatim in RGB updates.
    // Forcing a 709 transfer here would remap its midtones only on video
    // frames. Keep the 709 matrix and the original capture transfer curve.
    auto transfer = (cfg.flags & LD_SHARP) ? kCVImageBufferTransferFunction_sRGB
                                           : kCVImageBufferTransferFunction_ITU_R_709_2;
    set(kVTCompressionPropertyKey_TransferFunction, (__bridge id)transfer);
    applyBitrate(cfg.mbps * 1000);
    // A low QP on a complex desktop can consume a large portion of a
    // second's bandwidth in a single frame. This is a hint, not a rate cap.
    // Web video keeps its quality hint even without sRGB capture.
    sharpDesktop = desktop60 && (webStream || (cfg.flags & LD_SHARP));
    fineQP = sharpDesktop && rate >= 32000;
    if (desktop60)
        set(kVTCompressionPropertyKey_MinAllowedFrameQP, fineQP ? @12 : @18);
    return VTCompressionSessionPrepareToEncodeFrames(session) == noErr;
}
bool Encoder::prepare(Size size, LDConfig cfg, bool web) {
    webStream = web;
    // At 4K60 the hardware pipeline occasionally needs a third surface to
    // emit the first picture. Keep lower resolutions and 30 Hz at two slots.
    capacity = web && cfg.fps == 60 && std::max(size.w, size.h) > 2560 ? 3 : 2;
    bool preferHEVC = cfg.codec == LD_HEVC || (cfg.codec == LD_AUTO && cfg.platform == LD_MAC);
    if (preferHEVC && open(size, cfg, LD_HEVC) && hardware())
        return true;
    if (cfg.fps == 60 && std::max(size.w, size.h) <= 1920 && open(size, cfg, LD_AVC, true))
        return true;
    // Retry the basic profile if an older encoder rejects a desktop hint.
    return open(size, cfg, LD_AVC);
}
bool Encoder::submit(CVPixelBufferRef buffer, CMTime pts, bool key, unsigned kbps) {
    if (!session || !buffer)
        return false;
    if (kbps && rate != kbps) {
        applyBitrate(kbps);
        // Hysteresis keeps the desktop detail hint stable on variable links.
        if (sharpDesktop && (fineQP ? rate < 24000 : rate >= 32000)) {
            fineQP = !fineQP;
            VTSessionSetProperty(session, kVTCompressionPropertyKey_MinAllowedFrameQP,
                                 (__bridge CFNumberRef) @(fineQP ? 12 : 18));
        }
    }
    if (needsVideoStart) {
        key = true;
        needsVideoStart = false;
    }
    auto missing = Reference::Missing;
    if (needsKey() && reference.compare_exchange_strong(missing, Reference::Requested))
        key = true;
    NSDictionary* opts = key ? @{(__bridge NSString*)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES} : nil;
    ++pending;
    // Use the opaque per-frame token to distinguish a forced frame from
    // predictions queued before it. It is never dereferenced.
    auto result = VTCompressionSessionEncodeFrame(
        session, buffer, pts, kCMTimeInvalid, (__bridge CFDictionaryRef)opts, key ? this : nullptr, nullptr);
    if (result != noErr) {
        // A failed submission stops the capture. Do not queue a replacement.
        return false;
    }
    return true;
}
void Encoder::compressed(void* user, void* requestedKey, OSStatus status, VTEncodeInfoFlags flags,
                         CMSampleBufferRef sample) {
    @autoreleasepool {
        auto self = static_cast<Encoder*>(user);
        struct Completion {
            Encoder* owner;
            bool failed = true;
            ~Completion() {
                if (failed)
                    owner->reference = Reference::Missing;
                std::function<void()> wake;
                {
                    std::lock_guard lock(owner->orderMutex);
                    --owner->pending;
                    owner->completed.notify_one();
                    wake.swap(owner->slotWake);
                }
                if (wake)
                    wake();
            }
        } completion{self};
        if (status || !sample || (flags & kVTEncodeInfo_FrameDropped) || !CMSampleBufferDataIsReady(sample))
            return;
        auto attrs = CMSampleBufferGetSampleAttachmentsArray(sample, false);
        const auto notSync = attrs && CFArrayGetCount(attrs)
                                 ? CFDictionaryGetValue((CFDictionaryRef)CFArrayGetValueAtIndex(attrs, 0),
                                                        kCMSampleAttachmentKey_NotSync)
                                 : nullptr;
        const bool key = !notSync || CFEqual(notSync, kCFBooleanFalse);
        const bool recovering = self->reference.load() != Reference::Ready;
        if (recovering && !key) {
            // An older in-flight prediction must not reopen the stream or
            // duplicate a pending request. Retry if VT ignored the force flag.
            completion.failed = requestedKey != nullptr;
            return;
        }
        auto desc = CMSampleBufferGetFormatDescription(sample);
        auto block = CMSampleBufferGetDataBuffer(sample);
        if (!block || !desc)
            return;
        size_t len = CMBlockBufferGetDataLength(block);
        if (!len || len > 8 * 1024 * 1024)
            return;
        Bytes out;
        out.reserve(len + 128);
        size_t count = 0;
        int length = 4;
        if (!parameter(desc, self->format, 0, nullptr, nullptr, &count, &length))
            return;
        if (key) {
            for (size_t i = 0; i < count; ++i) {
                const uint8_t* p = nullptr;
                size_t n = 0;
                if (!parameter(desc, self->format, i, &p, &n, nullptr, nullptr))
                    return;
                appendAnnex(out, {p, n});
            }
        }
        char* p = nullptr;
        Bytes storage;
        if (!CMBlockBufferIsRangeContiguous(block, 0, len) ||
            CMBlockBufferGetDataPointer(block, 0, nullptr, nullptr, &p) != noErr) {
            storage.resize(len);
            if (CMBlockBufferCopyDataBytes(block, 0, len, storage.data()) != noErr)
                return;
            p = (char*)storage.data();
        }
        if (!toAnnexB((uint8_t*)p, len, length, out))
            return;
        if (recovering) {
            // Missing attachments alone cannot certify a random access frame.
            auto units = splitAnnexB(out.data(), out.size());
            if (std::none_of(units.begin(), units.end(), [&](Nal n) {
                    const auto type = nalKind(n, self->format);
                    return self->format == LD_HEVC ? type >= 16 && type <= 21 : type == 5;
                })) {
                completion.failed = requestedKey != nullptr;
                return;
            }
        }
        if (!self->output(out, self->format, key))
            return;
        if (recovering)
            self->reference = Reference::Ready;
        completion.failed = false;
    }
}

bool Decoder::hardware() const {
    return enabled(session, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder);
}
void Decoder::close() {
    if (session) {
        VTDecompressionSessionWaitForAsynchronousFrames(session);
        VTDecompressionSessionInvalidate(session);
        CFRelease(session);
        session = nullptr;
    }
    if (desc) {
        CFRelease(desc);
        desc = nullptr;
    }
}
bool Decoder::configure(const Nal* params, unsigned codec, unsigned width, unsigned height) {
    const uint8_t* data[] = {params[0].data, params[1].data, params[2].data};
    size_t sizes[] = {params[0].len, params[1].len, params[2].len};
    if (!sizes[0] || !sizes[1] || (codec == LD_HEVC && !sizes[2]))
        return false;
    CMVideoFormatDescriptionRef next = nullptr;
    OSStatus status =
        codec == LD_HEVC
            ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(nullptr, 3, data, sizes, 4, nullptr, &next)
            : CMVideoFormatDescriptionCreateFromH264ParameterSets(nullptr, 2, data, sizes, 4, &next);
    if (status || !next)
        return false;
    auto d = CMVideoFormatDescriptionGetDimensions(next);
    if (d.width < 16 || d.height < 16 || d.width > int(width) + 64 || d.height > int(height) + 64) {
        CFRelease(next);
        return false;
    }
    if (desc && session && CMFormatDescriptionEqual(desc, next)) {
        CFRelease(next);
        return true;
    }
    close();
    desc = next;
    format = codec;
    NSDictionary* spec =
        @{(__bridge NSString*)kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder : @YES};
    NSDictionary* attrs = @{
        (__bridge NSString*)
        kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
        (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{}
    };
    if (VTDecompressionSessionCreate(nullptr, desc, (__bridge CFDictionaryRef)spec,
                                     (__bridge CFDictionaryRef)attrs, nullptr, &session) != noErr)
        return false;
    VTSessionSetProperty(session, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    return true;
}
bool Decoder::feed(const LDMedia& f) {
    auto nals = splitAnnexB(f.data, f.len);
    Nal params[3]{};
    Bytes access;
    access.reserve(f.len + 64);
    for (auto n : nals) {
        auto type = nalKind(n, f.codec);
        int i = parameterIndex(type, f.codec);
        if (i >= 0)
            params[i] = n;
        else
            appendLength(access, n);
    }
    if (f.key && !configure(params, f.codec, f.width, f.height))
        return false;
    if (!session || !desc || format != f.codec || access.empty())
        return false;
    size_t n = access.size();
    CMBlockBufferRef block = nullptr;
    if (CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, n, kCFAllocatorDefault, nullptr, 0, n, 0,
                                           &block) != noErr)
        return false;
    CMSampleBufferRef sample = nullptr;
    auto result = CMBlockBufferReplaceDataBytes(access.data(), block, 0, n);
    if (!result)
        result = CMSampleBufferCreateReady(nullptr, block, desc, 1, 0, nullptr, 1, &n, &sample);
    CFRelease(block);
    if (result || !sample)
        return false;
    // No B frames: decode on the dedicated receiver thread and display immediately.
    __block bool success = false;
    result = VTDecompressionSessionDecodeFrameWithOutputHandler(
        session, sample, 0, nullptr,
        ^(OSStatus status, VTDecodeInfoFlags, CVImageBufferRef pixel, CMTime, CMTime) {
          if (!status && pixel) {
              output(pixel);
              success = true;
          }
        });
    CFRelease(sample);
    return !result && success;
}
} // namespace luma
