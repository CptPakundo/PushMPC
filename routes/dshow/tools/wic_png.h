// The test tools' one PNG writer (WIC, 24-bit BGR rows, top-down). Used by osd_picture and page_picture.
#pragma once
#include <windows.h>
#include <wincodec.h>
#include <cstdint>
#include <string>
#include <vector>

inline bool SavePng(const std::wstring& path, const std::vector<uint8_t>& bgr, UINT w, UINT h)
{
    IWICImagingFactory* fac = nullptr; IWICStream* st = nullptr; IWICBitmapEncoder* enc = nullptr; IWICBitmapFrameEncode* fr = nullptr;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&fac)))
           && SUCCEEDED(fac->CreateStream(&st)) && SUCCEEDED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))
           && SUCCEEDED(fac->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) && SUCCEEDED(enc->Initialize(st, WICBitmapEncoderNoCache))
           && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) && SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h));
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    ok = ok && SUCCEEDED(fr->SetPixelFormat(&pf)) && pf == GUID_WICPixelFormat24bppBGR
            && SUCCEEDED(fr->WritePixels(h, w * 3, UINT(bgr.size()), const_cast<BYTE*>(bgr.data()))) && SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
    if (fr) fr->Release(); if (enc) enc->Release(); if (st) st->Release(); if (fac) fac->Release();
    return ok;
}
