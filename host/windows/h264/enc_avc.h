// SPDX-License-Identifier: MIT
// NVENC lives on the NVIDIA adapter even if IddCx supplies an Intel surface.
#pragma once
#include <d3d11.h>
#include <cstring>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include "nvEncodeAPI.h"
#include "desktop_compare.h"

// A complete product token such as _Hevc28 selects HEVC and its constant QP.
inline int hevcQuantizerFromProduct(const char *product) {
    const char *token = std::strstr(product, "_Hevc");
    if (!token) return -1;
    const char *digit = token + 5;
    if (*digit < '0' || *digit > '9') return -1;
    int qp = *digit++ - '0';
    if (*digit >= '0' && *digit <= '9') {
        if (!qp) return -1;
        qp = qp * 10 + (*digit++ - '0');
    }
    return qp <= 51 && (!*digit || *digit == '_') ? qp : -1;
}

inline bool usbVideoSize(unsigned width, unsigned height) {
    return height == 1080 && (width == 1920 || width == 2160);
}

class NvVideoEncoder {
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> input;
    HMODULE module = nullptr;
    NV_ENCODE_API_FUNCTION_LIST api = {};
    void *session = nullptr;
    NV_ENC_REGISTERED_PTR resource = nullptr;
    NV_ENC_OUTPUT_PTR bitstream = nullptr;
    unsigned width = 0, height = 0;
    bool forceIDR = true;
    const bool hevc;
    const unsigned gop;
    const bool fastPreset;
    DesktopCompare comparison;
    const bool compareDesktop;
    const uint32_t quantizer;
    uint32_t lastAverageQP = 0;
public:
    NvVideoEncoder(bool useHevc, unsigned gopLength, bool fast, ID3D11Device *captureDevice, bool compare, uint32_t qp)
        : device(captureDevice), hevc(useHevc), gop(gopLength), fastPreset(fast), compareDesktop(compare), quantizer(qp) {}
    NvVideoEncoder(const NvVideoEncoder&) = delete;
    ~NvVideoEncoder() {
        if (bitstream) api.nvEncDestroyBitstreamBuffer(session, bitstream);
        if (resource) api.nvEncUnregisterResource(session, resource);
        if (session) api.nvEncDestroyEncoder(session);
        if (module) FreeLibrary(module);
    }
    void requestIDR() { forceIDR = true; }
    uint32_t averageQP() const { return lastAverageQP; }
    bool exactCompareAvailable() const { return comparison.available(); }
    bool capturedImageUnchanged() {
        return compareDesktop && comparison.unchanged(device.Get(), context.Get(), input.Get(),
                                                      width, height, false);
    }
    bool isRepeatCandidate(size_t encodedBytes) {
        // Small access units include mouse/text updates and genuinely repeated
        // images. Confirm exact equality before marking any AU as redundant.
        // Large AUs refresh the reference without waiting for GPU readback.
        return compareDesktop && comparison.unchanged(device.Get(), context.Get(), input.Get(), width, height,
                                                      encodedBytes > 32 * 1024);
    }

    bool open(unsigned w, unsigned h) {
        if (width || height) return bitstream && w == width && h == height;
        width = w; height = h;
        if (device) {
            device->GetImmediateContext(&context);
        } else {
            ComPtr<IDXGIFactory1> factory;
            if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
            for (UINT i = 0; ; ++i) {
                ComPtr<IDXGIAdapter1> adapter;
                if (factory->EnumAdapters1(i, &adapter) != S_OK) return false;
                DXGI_ADAPTER_DESC1 desc = {};
                if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de &&
                    SUCCEEDED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                        &device, nullptr, &context))) break;
            }
        }
        module = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module) return false;
        using Create = NVENCSTATUS (NVENCAPI *)(NV_ENCODE_API_FUNCTION_LIST *);
        auto create = reinterpret_cast<Create>(GetProcAddress(module, "NvEncodeAPICreateInstance"));
        api.version = NV_ENCODE_API_FUNCTION_LIST_VER;
        if (!create || create(&api) != NV_ENC_SUCCESS) return false;
        NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op = {NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER};
        op.apiVersion = NVENCAPI_VERSION;
        op.deviceType = NV_ENC_DEVICE_TYPE_DIRECTX;
        op.device = device.Get();
        if (api.nvEncOpenEncodeSessionEx(&op, &session) != NV_ENC_SUCCESS) return false;
        NV_ENC_PRESET_CONFIG preset = {NV_ENC_PRESET_CONFIG_VER};
        preset.presetCfg.version = NV_ENC_CONFIG_VER;
        const GUID presetGUID = fastPreset ? NV_ENC_PRESET_P1_GUID : NV_ENC_PRESET_P4_GUID;
        const GUID codec = hevc ? NV_ENC_CODEC_HEVC_GUID : NV_ENC_CODEC_H264_GUID;
        if (api.nvEncGetEncodePresetConfigEx(session, codec,
                presetGUID, NV_ENC_TUNING_INFO_LOW_LATENCY, &preset)) return false;
        auto &cfg = preset.presetCfg;
        cfg.profileGUID = hevc ? NV_ENC_HEVC_PROFILE_MAIN_GUID : NV_ENC_H264_PROFILE_HIGH_GUID;
        cfg.gopLength = gop;
        cfg.frameIntervalP = 1;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        cfg.rcParams.constQP = {quantizer, quantizer, quantizer};
        cfg.rcParams.enableLookahead = 0;
        cfg.rcParams.lookaheadDepth = 0;
        cfg.rcParams.enableAQ = cfg.rcParams.enableTemporalAQ = 0;
        cfg.rcParams.zeroReorderDelay = 1;
        if (hevc) {
            auto &params = cfg.encodeCodecConfig.hevcConfig;
            params.idrPeriod = cfg.gopLength;
            params.repeatSPSPPS = 1;
            params.chromaFormatIDC = 1;
            params.inputBitDepth = params.outputBitDepth = NV_ENC_BIT_DEPTH_8;
        } else {
            auto &params = cfg.encodeCodecConfig.h264Config;
            params.idrPeriod = cfg.gopLength;
            params.repeatSPSPPS = 1;
            params.chromaFormatIDC = 1;
        }
        NV_ENC_INITIALIZE_PARAMS init = {NV_ENC_INITIALIZE_PARAMS_VER};
        init.encodeGUID = codec;
        init.presetGUID = presetGUID;
        init.tuningInfo = NV_ENC_TUNING_INFO_LOW_LATENCY;
        init.encodeWidth = init.darWidth = w;
        init.encodeHeight = init.darHeight = h;
        init.frameRateNum = 60; init.frameRateDen = 1;
        init.enablePTD = 1;
        init.encodeConfig = &cfg;
        if (api.nvEncInitializeEncoder(session, &init)) return false;
        D3D11_TEXTURE2D_DESC tex = {};
        tex.Width = w; tex.Height = h;
        tex.MipLevels = tex.ArraySize = tex.SampleDesc.Count = 1;
        tex.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        tex.Usage = D3D11_USAGE_DEFAULT;
        tex.BindFlags = D3D11_BIND_RENDER_TARGET | (compareDesktop ? D3D11_BIND_SHADER_RESOURCE : 0);
        if (FAILED(device->CreateTexture2D(&tex, nullptr, &input))) return false;
        NV_ENC_REGISTER_RESOURCE reg = {NV_ENC_REGISTER_RESOURCE_VER};
        reg.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX;
        reg.width = w; reg.height = h;
        reg.bufferFormat = NV_ENC_BUFFER_FORMAT_ARGB;
        reg.resourceToRegister = input.Get();
        if (api.nvEncRegisterResource(session, &reg)) return false;
        resource = reg.registeredResource;
        NV_ENC_CREATE_BITSTREAM_BUFFER buf = {NV_ENC_CREATE_BITSTREAM_BUFFER_VER};
        if (api.nvEncCreateBitstreamBuffer(session, &buf)) return false;
        bitstream = buf.bitstreamBuffer;
        return true;
    }

    bool copyDesktop(ID3D11Texture2D *surface, const D3D11_TEXTURE2D_DESC &spec) {
        if (!usbVideoSize(spec.Width, spec.Height) || spec.MipLevels != 1 ||
            spec.ArraySize != 1 || spec.SampleDesc.Count != 1 ||
            (spec.Format != DXGI_FORMAT_B8G8R8A8_UNORM && spec.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) ||
            !open(spec.Width, spec.Height)) return false;
        context->CopyResource(input.Get(), surface);
        context->Flush();
        return true;
    }

    bool readPrivateCopy(uint8_t *pixels) {
        D3D11_TEXTURE2D_DESC spec = {};
        input->GetDesc(&spec);
        spec.Usage = D3D11_USAGE_STAGING;
        spec.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        spec.BindFlags = spec.MiscFlags = 0;
        ComPtr<ID3D11Texture2D> staging;
        if (FAILED(device->CreateTexture2D(&spec, nullptr, &staging))) return false;
        context->CopyResource(staging.Get(), input.Get());
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        for (unsigned row = 0; row < height; ++row)
            memcpy(pixels + size_t(row) * width * 4, (BYTE *)mapped.pData + size_t(row) * mapped.RowPitch, width * 4);
        context->Unmap(staging.Get(), 0);
        return true;
    }

    int encode(const uint8_t *pixels, unsigned w, unsigned h, uint8_t *dst, size_t capacity) {
        if (!open(w,h)) return -1;
        if (pixels) context->UpdateSubresource(input.Get(), 0, nullptr, pixels, w * 4, 0);
        NV_ENC_MAP_INPUT_RESOURCE map = {NV_ENC_MAP_INPUT_RESOURCE_VER};
        map.registeredResource = resource;
        if (api.nvEncMapInputResource(session, &map)) return -1;
        NV_ENC_PIC_PARAMS pic = {NV_ENC_PIC_PARAMS_VER};
        pic.inputWidth = w; pic.inputHeight = h;
        pic.inputBuffer = map.mappedResource;
        pic.outputBitstream = bitstream;
        pic.bufferFmt = map.mappedBufferFmt;
        pic.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
        if (forceIDR) pic.encodePicFlags = NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
        int bytes = -1;
        if (!api.nvEncEncodePicture(session, &pic)) {
            NV_ENC_LOCK_BITSTREAM lock = {NV_ENC_LOCK_BITSTREAM_VER};
            lock.outputBitstream = bitstream;
            if (!api.nvEncLockBitstream(session, &lock)) {
                if (lock.bitstreamSizeInBytes && lock.bitstreamSizeInBytes <= capacity) {
                    bytes = (int)lock.bitstreamSizeInBytes;
                    lastAverageQP = lock.frameAvgQP;
                    memcpy(dst, lock.bitstreamBufferPtr, bytes);
                    forceIDR = false;
                }
                api.nvEncUnlockBitstream(session, bitstream);
            }
        }
        api.nvEncUnmapInputResource(session, map.mappedResource);
        return bytes;
    }
};
