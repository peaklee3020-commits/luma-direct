#include "codec.hpp"
#include "decode-order.hpp"
namespace luma {
static const GUID& subtype(unsigned codec) {
    if (codec == LD_AVC)
        return MFVideoFormat_H264;
    if (codec == LD_HEVC)
        return MFVideoFormat_HEVC;
    return MFVideoFormat_NV12;
}
static ComPtr<IMFMediaType> typeFor(Size s, unsigned fps, unsigned codec, unsigned kbps) {
    ComPtr<IMFMediaType> type;
    if (FAILED(MFCreateMediaType(&type)))
        return {};
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, subtype(codec));
    type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, s.w, s.h);
    MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    if (codec && kbps) {
        type->SetUINT32(MF_MT_AVG_BITRATE, kbps * 1000);
        type->SetUINT32(MF_MT_MPEG2_PROFILE, codec == LD_HEVC ? 1 : 100);
    } else if (!codec) {
        type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
        type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
        type->SetUINT32(MF_MT_SAMPLE_SIZE, s.w * s.h * 3 / 2);
        type->SetUINT32(MF_MT_DEFAULT_STRIDE, s.w);
    }
    type->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    type->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    type->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    return type;
}
void Transform::set(const GUID& id, unsigned n, bool boolean) {
    if (!api)
        return;
    VARIANT v{};
    if (boolean) {
        v.vt = VT_BOOL;
        v.boolVal = n ? VARIANT_TRUE : VARIANT_FALSE;
    } else {
        v.vt = VT_UI4;
        v.ulVal = n;
    }
    api->SetValue(&id, &v);
}
void Transform::close() {
    software.reset();
    if (mft) {
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        if (usesGpu)
            mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
    }
    api.Reset();
    events.Reset();
    mft.Reset();
    if (activation) {
        activation->ShutdownObject();
        activation.Reset();
    }
    credits = 0;
    index = 0;
    usesGpu = false;
    async = false;
    inID = 0;
    outID = 0;
    outputInfo = {};
    pitch = 0;
}
bool Transform::open(Device& gpu, Size dims, LDConfig cfg, unsigned fmt, bool hardware, bool d3d) {
    close();
    size = coded = dims;
    fps = cfg.fps;
    codec = fmt;
    rate = cfg.mbps * 1000;
    if (!hardware && !d3d && fmt == LD_AVC) {
        software = std::make_unique<SoftwareAVC>();
        if (software->setup(encode, dims, cfg))
            return true;
        software.reset();
    }
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, subtype(encode ? 0 : codec)};
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, subtype(encode ? codec : 0)};
    IMFActivate** list = nullptr;
    UINT count = 0;
    UINT flags = MFT_ENUM_FLAG_SORTANDFILTER |
                 (hardware ? MFT_ENUM_FLAG_HARDWARE : MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_LOCALMFT);
    if (FAILED(MFTEnumEx(encode ? MFT_CATEGORY_VIDEO_ENCODER : MFT_CATEGORY_VIDEO_DECODER, flags, &in, &out,
                         &list, &count)))
        return false;
    bool ok = false;
    for (UINT i = 0; i < count; ++i) {
        if (!ok) {
            activation = list[i];
            if (SUCCEEDED(activation->ActivateObject(IID_PPV_ARGS(&mft))))
                ok = configure(gpu, d3d);
            if (!ok)
                close();
        }
        list[i]->Release();
    }
    CoTaskMemFree(list);
    return ok;
}
bool Transform::configure(Device& gpu, bool d3d) {
    ComPtr<IMFAttributes> attrs;
    if (SUCCEEDED(mft->GetAttributes(&attrs))) {
        async = MFGetAttributeUINT32(attrs.Get(), MF_TRANSFORM_ASYNC, FALSE) != 0;
        if (async) {
            if (FAILED(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE)) || FAILED(mft.As(&events)))
                return false;
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
        if (d3d && gpu.manager && MFGetAttributeUINT32(attrs.Get(), MF_SA_D3D11_AWARE, FALSE)) {
            usesGpu = SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,
                                                    reinterpret_cast<ULONG_PTR>(gpu.manager.Get())));
        }
    }
    if (d3d && !usesGpu)
        return false;
    mft->GetStreamIDs(1, &inID, 1, &outID);
    mft.As(&api);
    auto lowLatency = [&] {
        return api && setInteractiveLatency(encode, codec, [&](VARIANT& v) {
                   return SUCCEEDED(api->SetValue(&CODECAPI_AVLowLatencyMode, &v));
               });
    };
    const bool configured = lowLatency();
    if (encode) {
        set(CODECAPI_AVEncCommonRealTime, 1, true);
        set(CODECAPI_AVEncCommonRateControlMode, eAVEncCommonRateControlMode_CBR);
        set(CODECAPI_AVEncCommonMeanBitRate, rate * 1000);
        set(CODECAPI_AVEncMPVDefaultBPictureCount, 0);
        set(CODECAPI_AVEncMPVGOPSize, fps * 2);
        set(CODECAPI_AVEncCommonQualityVsSpeed, 28);
        auto out = typeFor(size, fps, codec, rate), in = typeFor(size, fps, 0, 0);
        if (!in || !out)
            return false;
        if (FAILED(mft->SetOutputType(outID, out.Get(), 0))) {
            out->SetUINT32(MF_MT_MPEG2_PROFILE, codec == LD_HEVC ? 1 : 77);
            if (FAILED(mft->SetOutputType(outID, out.Get(), 0)))
                return false;
        }
        if (FAILED(mft->SetInputType(inID, in.Get(), 0)))
            return false;
    } else {
        auto in = typeFor(size, fps, codec, 0);
        if (!in || FAILED(mft->SetInputType(inID, in.Get(), 0)))
            return false;
        if (!outputFormat())
            return false;
    }
    // Some hardware transforms expose this property only after negotiation.
    if (!configured)
        lowLatency();
    if (FAILED(mft->GetOutputStreamInfo(outID, &outputInfo)))
        return false;
    if (FAILED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)))
        return false;
    return SUCCEEDED(mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0));
}
bool Transform::outputFormat() {
    coded = size;
    pitch = 0;
    for (unsigned i = 0; i < 64; ++i) {
        ComPtr<IMFMediaType> type;
        if (FAILED(mft->GetOutputAvailableType(outID, i, &type)))
            break;
        GUID kind{};
        if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &kind)) || kind != MFVideoFormat_NV12)
            continue;
        if (FAILED(mft->SetOutputType(outID, type.Get(), 0)))
            continue;
        ComPtr<IMFMediaType> actual;
        if (SUCCEEDED(mft->GetOutputCurrentType(outID, &actual)) && actual)
            type = actual;
        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h)) && w && h) {
            if (w > size.w + 64 || h > size.h + 64 || w < size.w || h < size.h || ((w | h) & 1))
                return false;
            coded = {w, h};
        }
        pitch = MFGetAttributeUINT32(type.Get(), MF_MT_DEFAULT_STRIDE, 0);
        if (pitch && ((pitch & 1) || pitch < coded.w || pitch > 16384))
            return false;
        return SUCCEEDED(mft->GetOutputStreamInfo(outID, &outputInfo));
    }
    return false;
}
HRESULT Transform::drain() {
    for (int tries = 0; tries < 4; ++tries) {
        MFT_OUTPUT_DATA_BUFFER out{};
        out.dwStreamID = outID;
        Sample owned;
        if (!(outputInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) &&
            !(usesGpu && (outputInfo.dwFlags & MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES))) {
            size_t n = encode ? std::max(512u * 1024u, size.w * size.h)
                              : size_t(std::max(pitch, coded.w)) * coded.h * 3 / 2;
            owned = systemSample(std::max(n, size_t(outputInfo.cbSize)), outputInfo.cbAlignment);
            if (!owned)
                return E_OUTOFMEMORY;
            out.pSample = owned.Get();
        }
        DWORD status = 0;
        auto hr = mft->ProcessOutput(0, 1, &out, &status);
        if (out.pEvents)
            out.pEvents->Release();
        Sample produced;
        if (out.pSample && out.pSample != owned.Get())
            produced.Attach(out.pSample);
        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (encode || !outputFormat())
                return E_FAIL;
            continue;
        }
        if (FAILED(hr))
            return hr;
        if (!out.pSample ||
            (out.dwStatus & MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE) == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)
            return MF_E_TRANSFORM_NEED_MORE_INPUT;
        if (!encode && pitch && pitch != coded.w) {
            // Preserve the negotiated row pitch on ordinary memory samples.
            // IMF2DBuffer::Lock presents a packed copy and GPU surfaces
            // have a separate DXGI pitch, so neither uses this attribute.
            ComPtr<IMFMediaBuffer> buffer;
            ComPtr<IMF2DBuffer> surface;
            ComPtr<IMFDXGIBuffer> dx;
            if (SUCCEEDED(out.pSample->GetBufferByIndex(0, &buffer)) && FAILED(buffer.As(&surface)) &&
                FAILED(buffer.As(&dx)) && FAILED(out.pSample->SetUINT32(MF_MT_DEFAULT_STRIDE, pitch)))
                return E_FAIL;
        }
        return output(out.pSample, coded) ? S_OK : E_FAIL;
    }
    return E_FAIL;
}
bool Transform::pump() {
    if (!mft)
        return false;
    for (unsigned i = 0; i < 32; ++i) {
        if (async) {
            ComPtr<IMFMediaEvent> ev;
            auto hr = events->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (hr == MF_E_NO_EVENTS_AVAILABLE)
                return true;
            if (FAILED(hr))
                return false;
            MediaEventType type = MEUnknown;
            HRESULT status = S_OK;
            ev->GetType(&type);
            ev->GetStatus(&status);
            if (FAILED(status) || type == MEError)
                return false;
            if (type == METransformNeedInput)
                ++credits;
            if (type != METransformHaveOutput)
                continue;
        }
        auto hr = drain();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) {
            if (!async)
                return true;
        } else if (FAILED(hr))
            return false;
    }
    return true;
}
bool Transform::feed(IMFSample* sample, bool key, unsigned kbps) {
    if (!sample || !ready())
        return false;
    if (software) {
        auto result = software->process(sample, key, kbps);
        return result && output(result.Get(), size);
    }
    if (!mft)
        return false;
    if (encode) {
        if (key)
            set(CODECAPI_AVEncVideoForceKeyFrame, 1);
        if (kbps && rate != kbps) {
            rate = kbps;
            set(CODECAPI_AVEncCommonMeanBitRate, kbps * 1000);
        }
    } else {
        if (key)
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
        if (!index)
            sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
    }
    if (FAILED(sample->SetSampleTime(nextTimestamp())))
        return false;
    sample->SetSampleDuration(10000000 / fps);
    auto hr = mft->ProcessInput(inID, sample, 0);
    if (hr == MF_E_NOTACCEPTING && !async && pump())
        hr = mft->ProcessInput(inID, sample, 0);
    if (FAILED(hr))
        return false;
    if (async)
        --credits;
    ++index;
    return pump();
}
Bytes Transform::header() const {
    ComPtr<IMFMediaType> type;
    UINT32 n = 0;
    if (!mft || FAILED(mft->GetOutputCurrentType(outID, &type)) ||
        FAILED(type->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &n)) || !n || n > 65536)
        return {};
    Bytes data(n);
    if (FAILED(type->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, data.data(), n, nullptr)))
        return {};
    return data;
}

void Bitstream::inspect(const Bytes& b, bool& key, bool& params) {
    for (auto n : splitAnnexB(b.data(), b.size())) {
        unsigned kind = nalKind(n, format);
        if ((format == LD_AVC && kind == 5) || (format == LD_HEVC && kind >= 16 && kind <= 21))
            key = true;
        int i = parameterIndex(kind, format);
        if (i >= 0 && n.len < 65536) {
            parameter[i].assign(n.data, n.data + n.len);
            params = true;
        }
    }
}
void Bitstream::updateHeader(const Bytes& h) {
    bool key = false, params = false;
    inspect(h, key, params);
}
bool Bitstream::access(IMFSample* s, Bytes& data, bool& key) {
    ComPtr<IMFMediaBuffer> b;
    if (FAILED(s->ConvertToContiguousBuffer(&b)))
        return false;
    DWORD len = 0;
    BYTE* ptr = nullptr;
    if (FAILED(b->Lock(&ptr, nullptr, &len)))
        return false;
    if (len && len <= 8 * 1024 * 1024) {
        if (len >= 4 && ptr[0] == 0 && ptr[1] == 0 && (ptr[2] == 1 || (ptr[2] == 0 && ptr[3] == 1)))
            data.assign(ptr, ptr + len);
        else if (!toAnnexB(ptr, len, 4, data))
            data.clear();
    }
    b->Unlock();
    if (data.empty())
        return false;
    key = MFGetAttributeUINT32(s, MFSampleExtension_CleanPoint, FALSE) != 0;
    bool params = false;
    inspect(data, key, params);
    if (key) {
        Bytes header;
        for (int i = 0; i < (format == LD_HEVC ? 3 : 2); ++i) {
            if (parameter[i].empty())
                return false;
            appendAnnex(header, {parameter[i].data(), parameter[i].size()});
        }
        if (!params)
            data.insert(data.begin(), header.begin(), header.end());
    }
    return true;
}
} // namespace luma
