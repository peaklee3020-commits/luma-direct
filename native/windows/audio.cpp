#include "audio-format.hpp"
#include <mmdeviceapi.h>

namespace luma {
namespace {
struct Format {
    WAVEFORMATEX* value = nullptr;
    ~Format() { CoTaskMemFree(value); }
};
void playOrCapture(const Connection& c, bool host) {
    ComPtr<IMMDeviceEnumerator> devices;
    ComPtr<IMMDevice> endpoint;
    ComPtr<IAudioClient> client;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&devices))) ||
        FAILED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)) ||
        FAILED(endpoint->Activate(__uuidof(IAudioClient), CLSCTX_INPROC_SERVER, nullptr,
                                  reinterpret_cast<void**>(client.GetAddressOf()))))
        return;
    Format format;
    LoopbackFormat reader;
    WAVEFORMATEX pcm{WAVE_FORMAT_IEEE_FLOAT, 2, sampleHz, sampleHz * 8, 8, 32, 0};
    auto flags = host ? AUDCLNT_STREAMFLAGS_LOOPBACK
                      : (AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY);
    if (host && (FAILED(client->GetMixFormat(&format.value)) || !reader.setup(format.value)))
        return;
    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 300000, 0, host ? format.value : &pcm,
                                  nullptr)))
        return;
    ComPtr<IAudioCaptureClient> source;
    ComPtr<IAudioRenderClient> sink;
    UINT32 capacity = 0;
    std::unique_ptr<SoundSender> tx;
    std::unique_ptr<SoundReceiver> rx;
    if (host) {
        if (FAILED(client->GetService(IID_PPV_ARGS(&source))))
            return;
        tx = std::make_unique<SoundSender>(c);
        if (!tx->ready())
            return;
    } else {
        if (FAILED(client->GetService(IID_PPV_ARGS(&sink))) || FAILED(client->GetBufferSize(&capacity)) ||
            !capacity)
            return;
        rx = std::make_unique<SoundReceiver>(c);
        if (!rx->ready())
            return;
    }
    if (FAILED(client->Start()))
        return;
    c->soundState = 1;
    auto check = Clock::now();
    while (!c->stop) {
        if (Clock::now() - check > std::chrono::seconds(2)) {
            check = Clock::now();
            ComPtr<IMMDevice> latest;
            LPWSTR before = nullptr, after = nullptr;
            bool same = SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eConsole, &latest)) &&
                        SUCCEEDED(endpoint->GetId(&before)) && SUCCEEDED(latest->GetId(&after)) &&
                        !wcscmp(before, after);
            CoTaskMemFree(before);
            CoTaskMemFree(after);
            if (!same)
                break;
        }

        if (host) {
            UINT32 count = 0;
            if (FAILED(source->GetNextPacketSize(&count)))
                break;
            if (count) {
                BYTE* data = nullptr;
                DWORD mask = 0;
                if (FAILED(source->GetBuffer(&data, &count, &mask, nullptr, nullptr)))
                    break;
                reader.push(*tx, (mask & AUDCLNT_BUFFERFLAGS_SILENT) ? nullptr : data, count);
                if (FAILED(source->ReleaseBuffer(count)))
                    break;
                continue;
            }
        } else {
            UINT32 filled = 0;
            if (FAILED(client->GetCurrentPadding(&filled)) || filled > capacity)
                break;
            UINT32 want = std::min(capacity, blockFrames * 2);
            if (filled < want) {
                UINT32 n = want - filled;
                BYTE* data = nullptr;
                if (FAILED(sink->GetBuffer(n, &data)))
                    break;
                rx->render(reinterpret_cast<float*>(data), n);
                if (FAILED(sink->ReleaseBuffer(n, 0)))
                    break;
            }
        }
        Sleep(3);
    }
    client->Stop();
}
} // namespace
void soundWorker(Connection link, bool host) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        link->soundState = 2;
        return;
    }
    while (!link->stop) {
        playOrCapture(link, host);
        if (link->stop)
            break;
        link->soundState = 2;
        // A disconnected speaker must not tear down an otherwise useful session.
        for (unsigned i = 0; i < 40 && !link->stop; ++i)
            Sleep(50);
    }
    CoUninitialize();
}
} // namespace luma
