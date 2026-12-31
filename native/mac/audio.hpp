#pragma once
#include "../shared/sound.hpp"
#import <AudioToolbox/AudioToolbox.h>
#import <CoreMedia/CoreMedia.h>
namespace luma {
class AudioOutput {
    SoundReceiver receiver;
    AudioQueueRef queue = nullptr;
    uint32_t device = 0;
    static void fill(void*, AudioQueueRef, AudioQueueBufferRef);

  public:
    explicit AudioOutput(Connection c) : receiver(std::move(c)) {}
    ~AudioOutput();
    bool start();
    bool running() const;
};
bool captureAudio(SoundSender&, CMSampleBufferRef);
} // namespace luma
