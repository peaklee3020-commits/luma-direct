#include "audio.hpp"
#import <CoreAudio/CoreAudio.h>
namespace luma {
void AudioOutput::fill(void* ctx, AudioQueueRef q, AudioQueueBufferRef buffer) {
    auto self = static_cast<AudioOutput*>(ctx);
    self->receiver.render(static_cast<float*>(buffer->mAudioData), blockFrames);
    buffer->mAudioDataByteSize = stereoSamples * sizeof(float);
    AudioQueueEnqueueBuffer(q, buffer, 0, nullptr);
}
static uint32_t outputDevice() {
    AudioObjectPropertyAddress property{kAudioHardwarePropertyDefaultOutputDevice,
                                        kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    AudioDeviceID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    return AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, 0, nullptr, &size, &id) == noErr
               ? id
               : 0;
}
bool AudioOutput::running() const {
    UInt32 active = 0, size = sizeof(active);
    auto current = outputDevice();
    return queue && (!current || !device || current == device) &&
           AudioQueueGetProperty(queue, kAudioQueueProperty_IsRunning, &active, &size) == noErr && active;
}
bool AudioOutput::start() {
    device = outputDevice();
    if (!receiver.ready())
        return false;
    AudioStreamBasicDescription fmt{};
    fmt.mSampleRate = sampleHz;
    fmt.mFormatID = kAudioFormatLinearPCM;
    fmt.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    fmt.mBitsPerChannel = 32;
    fmt.mChannelsPerFrame = 2;
    fmt.mFramesPerPacket = 1;
    fmt.mBytesPerFrame = fmt.mBytesPerPacket = 2 * sizeof(float);
    if (AudioQueueNewOutput(&fmt, fill, this, nullptr, nullptr, 0, &queue))
        return false;
    for (int i = 0; i < 2; ++i) {
        AudioQueueBufferRef b = nullptr;
        if (AudioQueueAllocateBuffer(queue, stereoSamples * sizeof(float), &b))
            return false;
        fill(this, queue, b);
    }
    return AudioQueueStart(queue, nullptr) == noErr;
}
AudioOutput::~AudioOutput() {
    if (queue) {
        AudioQueueStop(queue, true);
        AudioQueueDispose(queue, true);
    }
}
// ScreenCaptureKit supplies linear PCM. Accept interleaved and planar floats.
bool captureAudio(SoundSender& tx, CMSampleBufferRef sample) {
    auto description = CMSampleBufferGetFormatDescription(sample);
    if (!description)
        return false;
    auto f = CMAudioFormatDescriptionGetStreamBasicDescription(description);
    if (!f || f->mFormatID != kAudioFormatLinearPCM || !(f->mFormatFlags & kAudioFormatFlagIsFloat) ||
        f->mBitsPerChannel != 32 || f->mChannelsPerFrame < 1 || f->mChannelsPerFrame > 2)
        return false;
    auto count = CMSampleBufferGetNumSamples(sample);
    if (count <= 0 || count > 48000)
        return false;
    alignas(16) uint8_t storage[sizeof(AudioBufferList) + sizeof(AudioBuffer)]{};
    auto list = reinterpret_cast<AudioBufferList*>(storage);
    CMBlockBufferRef block = nullptr;
    // CoreMedia can return ArrayTooSmall even for an oversized list.
    // Use the exact size for interleaved mono/stereo or two planar buffers.
    size_t needed = 0;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, &needed, nullptr, 0, nullptr, nullptr,
                                                                0, nullptr) != noErr ||
        needed < sizeof(AudioBufferList) || needed > sizeof(storage))
        return false;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sample, nullptr, list, needed, nullptr, nullptr,
            kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &block) != noErr)
        return false;
    const unsigned n = (unsigned)count, hz = (unsigned)f->mSampleRate;
    bool ok = false;
    auto& a = list->mBuffers[0];
    const auto left = static_cast<const float*>(a.mData);
    if (list->mNumberBuffers == 2 && a.mDataByteSize >= n * 4 && list->mBuffers[1].mDataByteSize >= n * 4 &&
        left && list->mBuffers[1].mData) {
        const auto right = static_cast<const float*>(list->mBuffers[1].mData);
        for (unsigned i = 0; i < n; ++i)
            tx.frame(left[i], right[i], hz);
        ok = true;
    } else if (list->mNumberBuffers == 1 && left && a.mNumberChannels >= 1 && a.mNumberChannels <= 2 &&
               a.mDataByteSize >= n * 4 * a.mNumberChannels) {
        auto step = a.mNumberChannels;
        for (unsigned i = 0; i < n; ++i)
            tx.frame(left[i * step], left[(i + 1) * step - 1], hz);
        ok = true;
    }
    if (block)
        CFRelease(block);
    return ok;
}
} // namespace luma
