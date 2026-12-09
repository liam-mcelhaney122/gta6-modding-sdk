// gta6mod/draw_png.hpp: load PNG (or JPEG, BMP, GIF, TIFF) files into RGBA pixels for gta6mod/draw.hpp images.
// Header-only, Windows (Windows Imaging Component; links windowscodecs and ole32).
//
//   g6::draw::Pixels logo;                                   // in g6_plugin_load (NOT on a game thread):
//   g6::draw::load_png(L"C:\\...\\logo.png", logo);           // decodes the file into memory
//
//   g6::draw::Image img;                                     // in your script tick:
//   if (!img && logo) img = g6::draw::image(draw, logo);     // makes the game texture once
//   img.draw(1800, 40, 64, 64);
//
// Decode at plugin load or on a thread of your own: decoding starts COM on the calling thread, which should not be
// one of the game's threads. Making the image (Draw::image) belongs in the script tick, like all drawing.
#pragma once
#include "gta6mod/draw.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <wincodec.h>

#include <cstdint>
#include <vector>

#if defined(_MSC_VER)
#  pragma comment(lib, "windowscodecs.lib")
#  pragma comment(lib, "ole32.lib")
#endif

namespace g6::draw {

// Decoded pixels: R, G, B, A bytes, rows top to bottom, width * 4 bytes per row.
struct Pixels {
    std::uint32_t width = 0, height = 0;
    std::vector<std::uint8_t> rgba;
    explicit operator bool() const noexcept { return width && height && rgba.size() == std::size_t{ width } * height * 4; }
};

// Reads an image file into `out` (straight alpha). False when the file is missing, not an image, or larger than
// 4096 x 4096 (the draw layer's limit).
inline bool load_png(const wchar_t* path, Pixels& out) {
    out = Pixels{};
    if (!path) return false;
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninit = SUCCEEDED(init);   // S_OK / S_FALSE: ours to balance; RPC_E_CHANGED_MODE: COM already up
    bool ok = false;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICBitmapSource* rgba = nullptr;
    UINT w = 0, h = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) &&
        SUCCEEDED(decoder->GetFrame(0, &frame)) &&
        SUCCEEDED(WICConvertBitmapSource(GUID_WICPixelFormat32bppRGBA, frame, &rgba)) &&
        SUCCEEDED(rgba->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        out.rgba.resize(std::size_t{ w } * h * 4);
        if (SUCCEEDED(rgba->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.rgba.size()), out.rgba.data()))) {
            out.width = w;
            out.height = h;
            ok = true;
        } else {
            out.rgba.clear();
        }
    }
    if (rgba) rgba->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (uninit) CoUninitialize();
    return ok;
}

// Makes a game image from decoded pixels (script tick). Empty Image on failure.
inline Image image(const Draw& draw, const Pixels& px) {
    return px ? draw.image(px.width, px.height, px.rgba.data()) : Image{};
}

}  // namespace g6::draw
