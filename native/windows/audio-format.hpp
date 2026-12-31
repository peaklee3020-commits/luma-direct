#pragma once
#include "platform.hpp"
#include "../shared/sound.hpp"
#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
namespace luma {
struct LoopbackFormat {
    unsigned channels = 0, step = 0, hz = 0;
    bool floating = false;
    bool setup(const WAVEFORMATEX* f) {
        if (!f || f->nChannels < 1 || f->nChannels > 32 || f->nSamplesPerSec < 8000 ||
            f->nSamplesPerSec > 384000)
            return false;
        channels = f->nChannels;
        hz = f->nSamplesPerSec;
        step = f->wBitsPerSample / 8;
        if (f->wBitsPerSample % 8 || f->nBlockAlign != step * channels)
            return false;
        if (f->wFormatTag == WAVE_FORMAT_EXTENSIBLE && f->cbSize >= 22) {
            auto ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(f);
            floating = ext->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
            if (!floating && ext->SubFormat != KSDATAFORMAT_SUBTYPE_PCM)
                return false;
        } else {
            floating = f->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
            if (!floating && f->wFormatTag != WAVE_FORMAT_PCM)
                return false;
        }
        return floating ? step == 4 : step >= 2 && step <= 4;
    }
    float get(const BYTE* p, unsigned ch) const {
        p += ch * step;
        if (floating) {
            float v;
            memcpy(&v, p, 4);
            return v;
        }
        // Copy little-endian PCM into the most significant bits, preserving sign.
        int32_t value = 0;
        memcpy(reinterpret_cast<BYTE*>(&value) + 4 - step, p, step);
        return float(value / 2147483648.);
    }
    void push(SoundSender& output, const BYTE* p, UINT32 frames) const {
        for (UINT32 i = 0; i < frames; ++i) {
            if (!p) {
                output.frame(0, 0, hz);
                continue;
            }
            float l = get(p, 0), r = channels > 1 ? get(p, 1) : l;
            if (channels >= 6) {
                float c = get(p, 2) * .707f;
                l += c + get(p, 4) * .5f;
                r += c + get(p, 5) * .5f;
                if (channels >= 8) {
                    l += .5f * get(p, 6);
                    r += .5f * get(p, 7);
                }
                l *= .6f;
                r *= .6f;
            }
            output.frame(l, r, hz);
            p += step * channels;
        }
    }
};

} // namespace luma
