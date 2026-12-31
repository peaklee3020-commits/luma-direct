#pragma once
#include "soft.hpp"
#include <icodecapi.h>
#include <codecapi.h>

namespace luma {
// One transform and all its state live on one MTA worker. Hardware MFTs
// are event driven, the inbox software transform is request driven.
class Transform {
  public:
    using Output = std::function<bool(IMFSample*, Size)>;
    Transform(bool encode, Output fn) : encode(encode), output(std::move(fn)) {}
    ~Transform() { close(); }
    bool open(Device&, Size, LDConfig, unsigned codec, bool hardware, bool d3d);
    void close();
    bool pump();
    bool feed(IMFSample*, bool key, unsigned kbps);
    bool ready() const { return !async || credits > 0; }
    VideoPath path(bool hardware) const {
        if (software)
            return VideoPath::OpenH264;
        if (hardware)
            return VideoPath::Hardware;
        return usesGpu ? VideoPath::D3D11 : VideoPath::MediaFoundation;
    }
    bool direct() const { return usesGpu; }
    bool asynchronous() const { return async; }
    LONGLONG nextTimestamp() const { return index * 10000000 / fps; }
    Bytes header() const;

  private:
    bool encode = false, async = false, usesGpu = false;
    Output output;
    std::unique_ptr<SoftwareAVC> software;
    ComPtr<IMFTransform> mft;
    ComPtr<IMFMediaEventGenerator> events;
    ComPtr<IMFActivate> activation;
    ComPtr<ICodecAPI> api;
    unsigned credits = 0, codec = 0, fps = 60, rate = 0, pitch = 0;
    LONGLONG index = 0;
    Size size{}, coded{};
    DWORD inID = 0, outID = 0;
    MFT_OUTPUT_STREAM_INFO outputInfo{};
    bool configure(Device&, bool d3d);
    bool outputFormat();
    HRESULT drain();
    void set(const GUID&, unsigned value, bool boolean = false);
};
class Bitstream {
    Bytes parameter[3];
    unsigned format;
    void inspect(const Bytes&, bool& key, bool& params);

  public:
    explicit Bitstream(unsigned codec) : format(codec) {}
    void updateHeader(const Bytes&);
    bool access(IMFSample*, Bytes&, bool& key);
};
} // namespace luma
