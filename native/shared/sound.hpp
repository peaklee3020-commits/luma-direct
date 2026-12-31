#pragma once
#include "common.hpp"
#include <opus.h>
#include <array>

namespace luma {
constexpr unsigned sampleHz = 48000, blockFrames = 480;
constexpr unsigned stereoSamples = 2 * blockFrames;

// Ten milliseconds per packet. Only the audio capture thread owns this codec.
class SoundSender {
    Connection link;
    OpusEncoder* encoder = nullptr;
    std::array<float, stereoSamples> block{};
    unsigned used = 0;
    unsigned previousHz = 0;
    double position = 0;
    float lastLeft = 0, lastRight = 0;
    void append(float l, float r) {
        block[used++] = l;
        block[used++] = r;
        if (used < block.size())
            return;
        used = 0;
        uint8_t data[LD_MAX_AUDIO];
        auto len = opus_encode_float(encoder, block.data(), blockFrames, data, sizeof(data));
        if (len > 0 && !link->stop && ld_audio_send(link->s, link->audioSeq++, data, len)) {
            ++link->soundPackets;
            link->soundState = 1;
        } else if (len < 0)
            link->soundState = 2;
    }

  public:
    explicit SoundSender(Connection c) : link(std::move(c)) {
        int err = 0;
        encoder = opus_encoder_create(sampleHz, 2, OPUS_APPLICATION_RESTRICTED_LOWDELAY, &err);
        if (!encoder || err != OPUS_OK) {
            link->soundState = 2;
            return;
        }
        opus_encoder_ctl(encoder, OPUS_SET_BITRATE(160000));
        opus_encoder_ctl(encoder, OPUS_SET_COMPLEXITY(6));
        opus_encoder_ctl(encoder, OPUS_SET_VBR(1));
        opus_encoder_ctl(encoder, OPUS_SET_VBR_CONSTRAINT(1));
        link->soundState = 1;
    }
    SoundSender(const SoundSender&) = delete;
    ~SoundSender() {
        if (encoder)
            opus_encoder_destroy(encoder);
    }
    bool ready() const { return encoder != nullptr; }
    void frame(float l, float r, unsigned hz = sampleHz) {
        if (!encoder || hz < 8000 || hz > 384000)
            return;
        l = std::isfinite(l) ? std::clamp(l, -1.0f, 1.0f) : 0;
        r = std::isfinite(r) ? std::clamp(r, -1.0f, 1.0f) : 0;
        if (hz == sampleHz) {
            append(l, r);
            previousHz = hz;
            return;
        }
        if (previousHz != hz) {
            previousHz = hz;
            position = 0;
            lastLeft = l;
            lastRight = r;
        }
        // Preserve the fractional position across endpoint buffers.
        while (position < 1) {
            append(float(lastLeft + (l - lastLeft) * position),
                   float(lastRight + (r - lastRight) * position));
            position += double(hz) / sampleHz;
        }
        position -= 1;
        lastLeft = l;
        lastRight = r;
    }
};
class SoundReceiver {
    Connection link;
    OpusDecoder* decoder = nullptr;
    std::array<float, stereoSamples> block{};
    unsigned offset = stereoSamples, missed = 0;
    bool prime = true;
    bool decode() {
        uint8_t data[LD_MAX_AUDIO];
        uint32_t seq = 0;
        auto size = ld_audio_read(link->s, prime, &seq, data, sizeof(data));
        if (size) {
            if (opus_packet_get_nb_samples(data, (int)size, sampleHz) != blockFrames)
                return false;
            auto n = opus_decode_float(decoder, data, (int)size, block.data(), blockFrames, 0);
            if (n != blockFrames)
                return false;
            ++link->soundPackets;
            prime = false;
            missed = 0;
            return true;
        }
        if (!prime && missed++ < 2) {
            auto n = opus_decode_float(decoder, nullptr, 0, block.data(), blockFrames, 0);
            return n == blockFrames;
        }
        prime = true;
        return false;
    }

  public:
    explicit SoundReceiver(Connection c) : link(std::move(c)) {
        int err = 0;
        decoder = opus_decoder_create(sampleHz, 2, &err);
        link->soundState = decoder && err == OPUS_OK ? 1 : 2;
    }
    SoundReceiver(const SoundReceiver&) = delete;
    ~SoundReceiver() {
        if (decoder)
            opus_decoder_destroy(decoder);
    }
    bool ready() const { return decoder != nullptr; }
    void render(float* out, unsigned frames) {
        if (!decoder || link->stop) {
            std::fill_n(out, frames * 2, 0.f);
            return;
        }
        unsigned remain = frames * 2;
        while (remain) {
            if (offset == stereoSamples) {
                if (!decode())
                    block.fill(0.f);
                offset = 0;
            }
            auto count = std::min(remain, stereoSamples - offset);
            if (link->muted)
                std::fill_n(out, count, 0.f);
            else
                std::copy_n(block.data() + offset, count, out);
            out += count;
            offset += count;
            remain -= count;
        }
    }
};
} // namespace luma
