#pragma once
#include "../shared/common.hpp"
#include <type_traits>
#include <condition_variable>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

namespace luma {
using Encoded = std::function<bool(const Bytes&, unsigned, bool)>;
using Decoded = std::function<void(CVPixelBufferRef)>;
class Encoder {
    VTCompressionSessionRef session = nullptr;
    unsigned format = 0, rate = 0;
    bool sharpDesktop = false, fineQP = false, webStream = false;
    Encoded output;
    // Encoder backlog is separate from the network's in-flight credits.
    // The desktop capture queue remains the sole producer.
    std::atomic<unsigned> pending{0};
    std::mutex orderMutex;
    std::condition_variable completed;
    std::function<void()> slotWake;
    static int priorVideoPublished(void* context) {
        auto encoder = static_cast<Encoder*>(context);
        if (!encoder->idle()) {
            // Pay a bounded synchronization cost only on a transition to
            // an already-compressed, byte-verified lossless update. No wait
            // for video-only animation or while acquiring an RGB reference.
            std::unique_lock lock(encoder->orderMutex);
            encoder->completed.wait_for(lock, std::chrono::milliseconds(16), [encoder] {
                return !encoder->pending.load() || encoder->needsKey();
            });
        }
        return encoder->idle();
    }
    unsigned capacity = 2;
    bool needsVideoStart = false;
    // A requested repair is still missing from the receiver's reference
    // chain until its output callback successfully hands it off.
    enum class Reference { Ready, Missing, Requested };
    std::atomic<Reference> reference{Reference::Ready};
    static void compressed(void*, void*, OSStatus, VTEncodeInfoFlags, CMSampleBufferRef);
    void applyBitrate(unsigned kbps);
    bool open(Size, LDConfig, unsigned codec, bool desktop60 = false);

  public:
    explicit Encoder(Encoded cb) : output(std::move(cb)) {}
    // In-memory consumers such as the offline self-check always accept.
    template <class Sink>
        requires std::is_void_v<std::invoke_result_t<Sink&, const Bytes&, unsigned, bool>>
    explicit Encoder(Sink cb)
        : Encoder([sink = std::move(cb)](const Bytes& bytes, unsigned codec, bool key) mutable {
              sink(bytes, codec, key);
              return true;
          }) {}
    ~Encoder() { close(); }
    void close();
    bool prepare(Size, LDConfig, bool web = false);
    bool idle() const { return pending.load() == 0 && reference.load() == Reference::Ready; }
    bool firstRGB(LDSession* link, const uint8_t* pixels, size_t stride, unsigned w, unsigned h) {
        if (!idle() || std::max(w, h) < 2560 || !ld_rgb_first(link, pixels, stride, w, h))
            return false;
        needsVideoStart = true;
        return true;
    }
    bool rgb(LDSession* link, const uint8_t* pixels, size_t stride, unsigned w, unsigned h) {
        return reference.load() == Reference::Ready &&
               ld_rgb_ordered(link, pixels, stride, w, h, priorVideoPublished, this);
    }
    bool needsKey() const { return reference.load() == Reference::Missing; }
    bool ready() const { return pending.load() < capacity; }
    // The sole producer already saw a full encoder. Check again while
    // registering with the same lock used to release the next slot.
    bool readyOrNotify(std::function<void()> wake) {
        std::lock_guard lock(orderMutex);
        if (ready())
            return true;
        if (!slotWake)
            slotWake = std::move(wake);
        return false;
    }
    bool submit(CVPixelBufferRef, CMTime pts, bool key, unsigned kbps);
    unsigned codec() const { return format; }
    bool hardware() const;
    void flush();
};
class Decoder {
    VTDecompressionSessionRef session = nullptr;
    CMVideoFormatDescriptionRef desc = nullptr;
    Decoded output;
    unsigned format = 0;
    bool configure(const Nal* params, unsigned codec, unsigned width, unsigned height);

  public:
    explicit Decoder(Decoded cb) : output(std::move(cb)) {}
    ~Decoder() { close(); }
    bool feed(const LDMedia&);
    bool hardware() const;
    void close();
};
} // namespace luma
