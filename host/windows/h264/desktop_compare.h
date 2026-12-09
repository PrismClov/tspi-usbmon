// SPDX-License-Identifier: MIT
#pragma once
#include <d3d11.h>
#include <wrl/client.h>
#include "desktop-diff.h" // Compiled from desktop-diff.hlsl with fxc.

class DesktopCompare {
    template<class T> using ComPtr = Microsoft::WRL::ComPtr<T>;
    ComPtr<ID3D11Texture2D> reference;
    ComPtr<ID3D11ShaderResourceView> currentView, referenceView;
    ComPtr<ID3D11ComputeShader> shader;
    ComPtr<ID3D11Buffer> flag, readback;
    ComPtr<ID3D11UnorderedAccessView> flagView;
    bool attempted = false;
    bool initialized = false;

    bool initialize(ID3D11Device *device, ID3D11Texture2D *input) {
        D3D11_TEXTURE2D_DESC tex = {};
        input->GetDesc(&tex);
        tex.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(device->CreateTexture2D(&tex, nullptr, &reference)) ||
            FAILED(device->CreateShaderResourceView(input, nullptr, &currentView)) ||
            FAILED(device->CreateShaderResourceView(reference.Get(), nullptr, &referenceView)) ||
            FAILED(device->CreateComputeShader(desktopDiffShader, sizeof(desktopDiffShader), nullptr, &shader)))
            return false;

        D3D11_BUFFER_DESC buf = {};
        buf.ByteWidth = sizeof(UINT);
        buf.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        buf.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        D3D11_UNORDERED_ACCESS_VIEW_DESC view = {};
        view.Format = DXGI_FORMAT_R32_TYPELESS;
        view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        view.Buffer.NumElements = 1;
        view.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
        if (FAILED(device->CreateBuffer(&buf, nullptr, &flag)) ||
            FAILED(device->CreateUnorderedAccessView(flag.Get(), &view, &flagView)))
            return false;
        buf.Usage = D3D11_USAGE_STAGING;
        buf.BindFlags = buf.MiscFlags = 0;
        buf.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(device->CreateBuffer(&buf, nullptr, &readback));
    }

public:
    bool available() const { return initialized; }
    // Compare uncompressed BGRA, before the predictive encoder sees the frame.
    // The immediate context belongs exclusively to this swap chain processor.
    bool unchanged(ID3D11Device *device, ID3D11DeviceContext *ctx,
                   ID3D11Texture2D *input, UINT width, UINT height, bool forceUpdate) {
        if (!attempted) {
            attempted = true;
            initialized = initialize(device, input);
            forceUpdate = true;
        }
        if (!initialized) return false;
        if (!forceUpdate) {
            const UINT zero[4] = {};
            ctx->ClearUnorderedAccessViewUint(flagView.Get(), zero);
            ID3D11ShaderResourceView *images[] = {currentView.Get(), referenceView.Get()};
            ctx->CSSetShaderResources(0, 2, images);
            ctx->CSSetUnorderedAccessViews(0, 1, flagView.GetAddressOf(), nullptr);
            ctx->CSSetShader(shader.Get(), nullptr, 0);
            ctx->Dispatch((width + 127) / 128, (height + 127) / 128, 1);
            ID3D11ShaderResourceView *emptyViews[2] = {};
            ID3D11UnorderedAccessView *emptyUav = nullptr;
            ctx->CSSetShaderResources(0, 2, emptyViews);
            ctx->CSSetUnorderedAccessViews(0, 1, &emptyUav, nullptr);
            ctx->CSSetShader(nullptr, nullptr, 0);
            ctx->CopyResource(readback.Get(), flag.Get());
            D3D11_MAPPED_SUBRESOURCE data = {};
            if (SUCCEEDED(ctx->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &data))) {
                bool same = *static_cast<const UINT *>(data.pData) == 0;
                ctx->Unmap(readback.Get(), 0);
                if (same) return true;
            }
        }
        ctx->CopyResource(reference.Get(), input);
        return false;
    }
};
