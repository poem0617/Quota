#include "glass_capture.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#endif

namespace quota {

namespace {

#ifdef _WIN32
// Fast separable 3x3 box blur on an RGBA8888 buffer (in-place via scratch buffer) for subtle glass diffusion.
void box_blur_rgba(std::uint8_t* pixels, int w, int h) {
    if (w < 3 || h < 3) return;
    std::vector<std::uint8_t> tmp(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);

    // Horizontal pass
    for (int y = 0; y < h; ++y) {
        const std::size_t row = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u;
        for (int x = 0; x < w; ++x) {
            const int xm = std::max(0, x - 1);
            const int xp = std::min(w - 1, x + 1);
            for (int c = 0; c < 4; ++c) {
                const int sum = pixels[row + static_cast<std::size_t>(xm) * 4u + c] +
                                pixels[row + static_cast<std::size_t>(x) * 4u + c] +
                                pixels[row + static_cast<std::size_t>(xp) * 4u + c];
                tmp[row + static_cast<std::size_t>(x) * 4u + c] = static_cast<std::uint8_t>(sum / 3);
            }
        }
    }

    // Vertical pass
    for (int y = 0; y < h; ++y) {
        const int ym = std::max(0, y - 1);
        const int yp = std::min(h - 1, y + 1);
        const std::size_t row_m = static_cast<std::size_t>(ym) * static_cast<std::size_t>(w) * 4u;
        const std::size_t row_c = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4u;
        const std::size_t row_p = static_cast<std::size_t>(yp) * static_cast<std::size_t>(w) * 4u;
        for (int x = 0; x < w; ++x) {
            const std::size_t col = static_cast<std::size_t>(x) * 4u;
            for (int c = 0; c < 3; ++c) {
                const int sum = tmp[row_m + col + c] + tmp[row_c + col + c] + tmp[row_p + col + c];
                pixels[row_c + col + c] = static_cast<std::uint8_t>(sum / 3);
            }
            pixels[row_c + col + 3] = 255;
        }
    }
}
#endif

}  // namespace

void GlassCapture::set_callbacks(FrameCallback on_frame, ErrorCallback on_error) {
    std::lock_guard<std::mutex> lock(mu_);
    on_frame_ = std::move(on_frame);
    on_error_ = std::move(on_error);
}

void GlassCapture::set_rects(std::vector<CaptureRect> rects) {
    std::lock_guard<std::mutex> lock(mu_);
    rects_ = std::move(rects);
}

void GlassCapture::mark_consumed(std::uint64_t epoch) {
    if (epoch == epoch_.load()) {
        in_flight_.store(false);
    }
}

bool GlassCapture::start() {
    if (running_.load()) return true;
    const std::uint64_t my_epoch = epoch_.fetch_add(1) + 1;
    in_flight_.store(false);
    running_.store(true);
#ifdef _WIN32
    worker_ = std::thread(&GlassCapture::capture_loop, this, my_epoch);
#else
    (void)my_epoch;
#endif
    return true;
}

void GlassCapture::stop() {
    if (!running_.exchange(false)) return;
    epoch_.fetch_add(1);
    in_flight_.store(false);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void GlassCapture::capture_loop(std::uint64_t my_epoch) {
#ifdef _WIN32
    using Microsoft::WRL::ComPtr;

    auto notify_error = [&]() {
        ErrorCallback cb;
        {
            std::lock_guard<std::mutex> lock(mu_);
            cb = on_error_;
        }
        running_.store(false);
        if (cb) cb(my_epoch);
    };

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    HRESULT hr = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(hr) || !device || !context) {
        notify_error();
        return;
    }

    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput1> output1;
    ComPtr<IDXGIOutputDuplication> duplication;

    if (FAILED(device.As(&dxgi_device)) ||
        FAILED(dxgi_device->GetAdapter(&adapter)) ||
        FAILED(adapter->EnumOutputs(0, &output)) ||
        FAILED(output.As(&output1)) ||
        FAILED(output1->DuplicateOutput(device.Get(), &duplication)) ||
        !duplication) {
        notify_error();
        return;
    }

    ComPtr<ID3D11Texture2D> staging;
    UINT staging_w = 0;
    UINT staging_h = 0;

    while (running_.load() && epoch_.load() == my_epoch) {
        const auto frame_start = std::chrono::steady_clock::now();

        if (!in_flight_.load()) {
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> desktop_res;
            hr = duplication->AcquireNextFrame(50, &info, &desktop_res);
            if (hr == DXGI_ERROR_ACCESS_LOST) {
                notify_error();
                return;
            }
            if (SUCCEEDED(hr) && desktop_res) {
                ComPtr<ID3D11Texture2D> desktop_tex;
                if (SUCCEEDED(desktop_res.As(&desktop_tex)) && desktop_tex) {
                    D3D11_TEXTURE2D_DESC desc{};
                    desktop_tex->GetDesc(&desc);

                    if (!staging || staging_w != desc.Width || staging_h != desc.Height) {
                        D3D11_TEXTURE2D_DESC sdesc = desc;
                        sdesc.Usage = D3D11_USAGE_STAGING;
                        sdesc.BindFlags = 0;
                        sdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                        sdesc.MiscFlags = 0;
                        staging.Reset();
                        if (SUCCEEDED(device->CreateTexture2D(&sdesc, nullptr, &staging))) {
                            staging_w = desc.Width;
                            staging_h = desc.Height;
                        }
                    }

                    std::vector<CaptureRect> rects;
                    FrameCallback cb;
                    {
                        std::lock_guard<std::mutex> lock(mu_);
                        rects = rects_;
                        cb = on_frame_;
                    }

                    if (staging && cb && !rects.empty()) {
                        context->CopyResource(staging.Get(), desktop_tex.Get());
                        D3D11_MAPPED_SUBRESOURCE mapped{};
                        if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
                            GlassFrame frame;
                            frame.epoch = my_epoch;

                            for (const auto& r : rects) {
                                const int x0 = std::max(0, std::min(static_cast<int>(staging_w), r.x));
                                const int y0 = std::max(0, std::min(static_cast<int>(staging_h), r.y));
                                const int x1 = std::max(x0, std::min(static_cast<int>(staging_w), r.x + r.w));
                                const int y1 = std::max(y0, std::min(static_cast<int>(staging_h), r.y + r.h));
                                const int cw = x1 - x0;
                                const int ch = y1 - y0;
                                frame.dims.emplace_back(cw, ch);
                                if (cw <= 0 || ch <= 0) continue;

                                const std::size_t base = frame.rgba_pixels.size();
                                frame.rgba_pixels.resize(base + static_cast<std::size_t>(cw) * static_cast<std::size_t>(ch) * 4u);
                                const auto* src = static_cast<const std::uint8_t*>(mapped.pData);

                                // Convert BGRA8 -> RGBA8
                                for (int row = 0; row < ch; ++row) {
                                    const std::uint8_t* srow = src + static_cast<std::size_t>(y0 + row) * mapped.RowPitch +
                                                               static_cast<std::size_t>(x0) * 4u;
                                    std::uint8_t* drow = frame.rgba_pixels.data() + base +
                                                         static_cast<std::size_t>(row) * static_cast<std::size_t>(cw) * 4u;
                                    for (int col = 0; col < cw; ++col) {
                                        drow[col * 4 + 0] = srow[col * 4 + 2];
                                        drow[col * 4 + 1] = srow[col * 4 + 1];
                                        drow[col * 4 + 2] = srow[col * 4 + 0];
                                        drow[col * 4 + 3] = 255;
                                    }
                                }
                                box_blur_rgba(frame.rgba_pixels.data() + base, cw, ch);
                            }

                            context->Unmap(staging.Get(), 0);
                            if (!frame.rgba_pixels.empty()) {
                                in_flight_.store(true);
                                cb(std::move(frame));
                            }
                        }
                    }
                }
                duplication->ReleaseFrame();
            }
        }

        const auto elapsed = std::chrono::steady_clock::now() - frame_start;
        const auto target = std::chrono::milliseconds(kFrameIntervalMs);
        if (elapsed < target) {
            std::this_thread::sleep_for(target - elapsed);
        }
    }
#else
    (void)my_epoch;
#endif
}

}  // namespace quota
