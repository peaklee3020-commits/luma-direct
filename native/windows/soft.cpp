#include "soft.hpp"
#include "decode-spare.hpp"
#ifdef __SSE2__
#include <emmintrin.h>
#endif
namespace luma {
// OpenH264 owns the planes only until its next DecodeFrame call. Pack into
// one owned NV12 lease, respecting both independent pitches and the visible
// width. No rounding or colour conversion is involved.
static void packNV12(uint8_t* dst, unsigned w, unsigned h, uint8_t* const planes[3], size_t pitchY,
                     size_t pitchUV) {
    if (pitchY == w)
        memcpy(dst, planes[0], size_t(w) * h);
    else
        for (unsigned y = 0; y < h; ++y)
            memcpy(dst + y * w, planes[0] + y * pitchY, w);
    auto uv = dst + w * h;
    for (unsigned y = 0; y < h / 2; ++y) {
        const auto u = planes[1] + y * pitchUV, v = planes[2] + y * pitchUV;
        unsigned x = 0;
#ifdef __SSE2__
        for (; x + 16 <= w / 2; x += 16) {
            const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(u + x));
            const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(v + x));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(uv + 2 * x), _mm_unpacklo_epi8(a, b));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(uv + 2 * x + 16), _mm_unpackhi_epi8(a, b));
        }
#endif
        for (; x < w / 2; ++x) {
            uv[2 * x] = u[x];
            uv[2 * x + 1] = v[x];
        }
        uv += w;
    }
}
SoftwareAVC::~SoftwareAVC() {
    if (encoder) {
        encoder->Uninitialize();
        WelsDestroySVCEncoder(encoder);
    }
    if (decoder) {
        decoder->Uninitialize();
        WelsDestroyDecoder(decoder);
    }
}
bool SoftwareAVC::setup(bool compress, Size dims, LDConfig cfg) {
    w = dims.w;
    h = dims.h;
    fps = std::min(60u, cfg.fps);
    kbps = cfg.mbps * 1000;
    if ((w | h) & 1 || !w || !h || w > 4096 || h > 4096 || !fps)
        return false;
    int log = WELS_LOG_QUIET;
    if (!compress) {
        spare = std::make_shared<DecodeSpare>();
        if (WelsCreateDecoder(&decoder) || !decoder)
            return false;
        decoder->SetOption(DECODER_OPTION_TRACE_LEVEL, &log);
        SDecodingParam params{};
        params.sVideoProperty.size = sizeof(params.sVideoProperty);
        params.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
        params.eEcActiveIdc = ERROR_CON_DISABLE;
        return decoder->Initialize(&params) == 0;
    }
    if (WelsCreateSVCEncoder(&encoder) || !encoder)
        return false;
    encoder->SetOption(ENCODER_OPTION_TRACE_LEVEL, &log);
    SEncParamExt param{};
    if (encoder->GetDefaultParams(&param))
        return false;
    param.iUsageType = CAMERA_VIDEO_REAL_TIME;
    param.iPicWidth = w;
    param.iPicHeight = h;
    param.fMaxFrameRate = (float)fps;
    param.iTargetBitrate = kbps * 1000;
    param.iMaxBitrate = kbps * 1000;
    param.iRCMode = RC_BITRATE_MODE;
    param.iTemporalLayerNum = 1;
    param.iSpatialLayerNum = 1;
    param.uiIntraPeriod = 2 * fps;
    param.iNumRefFrame = 1;
    param.bEnableFrameSkip = false;
    param.bEnableDenoise = false;
    param.bEnableSceneChangeDetect = false;
    param.bEnableBackgroundDetection = false;
    param.iComplexityMode = LOW_COMPLEXITY;
    param.iMultipleThreadIdc = w * h >= 1280 * 720 ? 4 : 1;
    auto& layer = param.sSpatialLayers[0];
    layer.iVideoWidth = w;
    layer.iVideoHeight = h;
    layer.fFrameRate = param.fMaxFrameRate;
    layer.iSpatialBitrate = param.iTargetBitrate;
    layer.iMaxSpatialBitrate = param.iMaxBitrate;
    layer.uiProfileIdc = PRO_BASELINE;
    layer.bVideoSignalTypePresent = true;
    layer.bColorDescriptionPresent = true;
    layer.uiColorPrimaries = 1;
    layer.uiTransferCharacteristics = 1;
    layer.uiColorMatrix = 1;
    if (param.iMultipleThreadIdc > 1) {
        layer.sSliceArgument.uiSliceMode = SM_FIXEDSLCNUM_SLICE;
        layer.sSliceArgument.uiSliceNum = param.iMultipleThreadIdc;
    }
    if (encoder->InitializeExt(&param) != cmResultSuccess)
        return false;
    planar.resize(w * h / 2);
    return true;
}
Sample SoftwareAVC::process(IMFSample* sample, bool key, unsigned target) {
    ComPtr<IMFMediaBuffer> b;
    BYTE* p = nullptr;
    DWORD length = 0;
    if (FAILED(sample->ConvertToContiguousBuffer(&b)) || FAILED(b->Lock(&p, nullptr, &length)))
        return {};
    auto result = encoder ? encode(p, length, key, target) : decode(p, length);
    b->Unlock();
    return result;
}
Sample SoftwareAVC::encode(const uint8_t* raw, DWORD length, bool key, unsigned target) {
    if (length < w * h * 3 / 2)
        return {};
    if (target && kbps != target) {
        SBitrateInfo rate{SPATIAL_LAYER_ALL, int(target * 1000)};
        if (!encoder->SetOption(ENCODER_OPTION_BITRATE, &rate))
            kbps = target;
    }
    if (key)
        encoder->ForceIntraFrame(true);
    SSourcePicture pic{};
    pic.iColorFormat = videoFormatI420;
    pic.iPicWidth = w;
    pic.iPicHeight = h;
    pic.uiTimeStamp = 1000 * frame++ / fps;
    pic.iStride[0] = w;
    pic.iStride[1] = pic.iStride[2] = w / 2;
    pic.pData[0] = const_cast<uint8_t*>(raw);
    pic.pData[1] = planar.data();
    pic.pData[2] = planar.data() + w * h / 4;
    auto uv = raw + w * h;
    for (unsigned i = 0; i < w * h / 4; i++) {
        pic.pData[1][i] = uv[i * 2];
        pic.pData[2][i] = uv[i * 2 + 1];
    }
    SFrameBSInfo info{};
    if (encoder->EncodeFrame(&pic, &info) != cmResultSuccess || info.eFrameType == videoFrameTypeSkip)
        return {};
    Bytes bytes;
    bytes.reserve(info.iFrameSizeInBytes);
    for (int i = 0; i < info.iLayerNum; i++) {
        auto& layer = info.sLayerInfo[i];
        size_t size = 0;
        for (int n = 0; n < layer.iNalCount; ++n)
            size += layer.pNalLengthInByte[n];
        if (size)
            bytes.insert(bytes.end(), layer.pBsBuf, layer.pBsBuf + size);
    }
    auto s = sampleWithBytes(bytes.data(), bytes.size());
    if (s && info.eFrameType == videoFrameTypeIDR)
        s->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
    return s;
}
Sample SoftwareAVC::decode(const uint8_t* bytes, DWORD length) {
    unsigned char* yuv[3]{};
    SBufferInfo info{};
    auto result = decoder->DecodeFrameNoDelay(bytes, int(length), yuv, &info);
    // Apple High Profile streams may advertise a reorder queue even when
    // encoded without B frames. Our wire carries one complete AU per call.
    if (result == dsErrorFree && !info.iBufferStatus) {
        int remaining = 0;
        decoder->GetOption(DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER, &remaining);
        if (remaining > 0)
            result = decoder->FlushFrame(yuv, &info);
    }
    const auto& mem = info.UsrData.sSystemBuffer;
    if (result != dsErrorFree || info.iBufferStatus != 1 || mem.iWidth != int(w) || mem.iHeight != int(h) ||
        !yuv[0] || !yuv[1] || !yuv[2] || mem.iStride[0] < int(w) || mem.iStride[1] < int(w / 2))
        return {};
    auto sample = DecodeLease::acquire(spare, w * h * 3 / 2);
    ComPtr<IMFMediaBuffer> b;
    BYTE* dst = nullptr;
    DWORD capacity = 0;
    if (!sample || FAILED(sample->GetBufferByIndex(0, &b)) || FAILED(b->Lock(&dst, &capacity, nullptr)))
        return {};
    if (!dst || capacity < w * h * 3 / 2) {
        b->Unlock();
        return {};
    }
    packNV12(dst, w, h, yuv, mem.iStride[0], mem.iStride[1]);
    if (FAILED(b->Unlock()) || FAILED(b->SetCurrentLength(w * h * 3 / 2)))
        return {};
    return sample;
}
} // namespace luma
