// See small.h. The weights are those of FFmpeg's swscale, bicubic with its own numbers, which made the pictures the network was taught on
#include "small.h"
#include <d3d11_4.h>
#include <array>
#include <cmath>
#include "../../base/clock.h"
#include "../../platform/gpu/adapter.h"
#include "../../platform/gpu/last_in_line.h"
#include "d3d11_built.h"

namespace pm::ahead {
namespace {
using Microsoft::WRL::ComPtr;
constexpr float kHundred = 100.0f;      // cd/m2 at 1.0 of the shader's linear light
constexpr int kGroup = 8;

struct Numbers { uint32_t size[2], how; float peak, lift[2], stretch[2], red[4], green[4], blue[4]; };
struct RowNumbers { uint32_t reach, pad[3]; };

// red, green, blue out of light and colour differences by the share of red and blue in the light
void Matrix(Colours::Matrix m, Numbers& n)
{
    struct Shares { float red, blue; };
    static constexpr Shares kOf[] = { { 0.299f, 0.114f }, { 0.2126f, 0.0722f }, { 0.2627f, 0.0593f }, { 0.212f, 0.087f }, { 0.30f, 0.11f } };   // by Colours::Matrix
    const auto [r, b] = kOf[size_t(m)]; const float g = 1 - r - b;
    const float red = 2 * (1 - r), blue = 2 * (1 - b);
    const float rows[][4] = { { 1, 0, red, 0 }, { 1, -b * blue / g, -r * red / g, 0 }, { 1, blue, 0, 0 } };
    std::memcpy(n.red, rows[0], sizeof n.red); std::memcpy(n.green, rows[1], sizeof n.green); std::memcpy(n.blue, rows[2], sizeof n.blue);
}
// a code in the texture (0..1 over 8 bits, or over 16 with the 10 bits at the top) as light and colour differences
void Codes(bool ten, bool full, Numbers& n)
{
    constexpr float kBlack = 16, kLumaSpan = 219, kChromaSpan = 224, kMiddle = 128;
    const float step = ten ? 256.0f / 65535.0f : 1 / kByte;   // one 8-bit code of the texture's range
    n.lift[0] = full ? 0 : kBlack * step; n.lift[1] = kMiddle * step;
    n.stretch[0] = 1 / ((full ? kByte : kLumaSpan) * step); n.stretch[1] = 1 / ((full ? kByte : kChromaSpan) * step);
}

// swscale's bicubic (its param 0 and 0.6), stretched over the places that one of the small picture covers
double Cubic(double d)
{
    constexpr double kC = 0.6, kThree = 3, kFive = 5;
    return d < 1 ? ((2 - kC) * d - (kThree - kC)) * d * d + 1 : d < 2 ? ((-kC * d + kFive * kC) * d - 8 * kC) * d + 4 * kC : 0;
}
struct Rows { uint32_t reach = 0; std::vector<float> weights; std::vector<uint32_t> first; };
void Add(Rows& r, int from, int to)
{
    const double each = double(from) / to, span = std::max(1.0, each);
    for (int i = 0; i < to; ++i) {
        const double middle = (i + 0.5) * each - 0.5;
        const int first = std::clamp(int(std::floor(middle)) - int(r.reach) / 2 + 1, 0, from - int(r.reach));
        double sum = 0; std::vector<double> w(r.reach);
        for (int k = int(std::floor(middle - 2 * span)); k <= int(std::ceil(middle + 2 * span)); ++k) {   // what lies beyond the edge counts for the edge
            const double v = Cubic(std::fabs(k - middle) / span);
            w[size_t(std::clamp(std::clamp(k, 0, from - 1) - first, 0, int(r.reach) - 1))] += v; sum += v;
        }
        r.first.push_back(uint32_t(first));
        for (const double v : w) r.weights.push_back(float(v / sum));
    }
}
Rows RowsOf(int from, int to, int pairs)   // pairs: the second set, of so many places
{
    Rows r; r.reach = uint32_t(std::min(from, 2 * (2 * int(std::ceil(double(from) / (pairs ? pairs : to))) + 1)));
    Add(r, from, to);
    if (pairs) Add(r, from, pairs);
    return r;
}
template <class T> HRESULT Constants(ID3D11Device* d, const T& v, ComPtr<ID3D11Buffer>& out)
{
    const D3D11_BUFFER_DESC b{ sizeof v, D3D11_USAGE_IMMUTABLE, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0 }; const D3D11_SUBRESOURCE_DATA s{ &v, 0, 0 };
    return d->CreateBuffer(&b, &s, out.ReleaseAndGetAddressOf());
}
template <class T> HRESULT List(ID3D11Device* d, const std::vector<T>& v, DXGI_FORMAT f, ComPtr<ID3D11ShaderResourceView>& out)
{
    const D3D11_BUFFER_DESC b{ UINT(v.size() * sizeof(T)), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0 }; const D3D11_SUBRESOURCE_DATA s{ v.data(), 0, 0 };
    ComPtr<ID3D11Buffer> buffer;
    if (const HRESULT hr = d->CreateBuffer(&b, &s, &buffer); FAILED(hr)) return hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC view{}; view.Format = f; view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; view.Buffer.NumElements = UINT(v.size());
    return d->CreateShaderResourceView(buffer.Get(), &view, out.ReleaseAndGetAddressOf());
}
D3D11_TEXTURE2D_DESC Texture(int w, int h, DXGI_FORMAT f, UINT bind) { D3D11_TEXTURE2D_DESC d{}; d.Width = UINT(w); d.Height = UINT(h); d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1; d.Format = f; d.BindFlags = bind; return d; }
}  // namespace

bool SmallMaker::Open(uint64_t card, std::string& why)
{
    const auto no = [&](std::string w) { why = std::move(w); return false; };
    ComPtr<IDXGIAdapter> adapter;
    if (card) adapter.Attach(AdapterWithLuid(card));
    if (!adapter) return no("the player's graphics card was not found");
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    const auto make = [&](UINT how) { return D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, how, &level, 1, D3D11_SDK_VERSION, device_.ReleaseAndGetAddressOf(), nullptr, context_.ReleaseAndGetAddressOf()); };
    HRESULT hr = make(D3D11_CREATE_DEVICE_VIDEO_SUPPORT);
    video_ = SUCCEEDED(hr);
    if (!video_) hr = make(0);
    if (FAILED(hr)) return no(pushmpc::shaders::Failed("Direct3D 11", hr));
    if (ComPtr<ID3D11Multithread> m; SUCCEEDED(context_.As(&m))) m->SetMultithreadProtected(TRUE);   // the decoder uses it too
    if (const long failed = pm::LastInLine(); failed < 0) return no(pushmpc::shaders::Failed("the card's line", HRESULT(failed)));   // never beside the player's own work
    video_ = video_ && SUCCEEDED(device_.As(&videoDevice_)) && SUCCEEDED(context_.As(&videoContext_));
    namespace built = pushmpc::shaders::built; HRESULT why2 = S_OK;
    if (const char* bad = pushmpc::shaders::Create(device_.Get(), { { &toLight_.shader, &built::CS_SmallLight }, { &toNarrow_.shader, &built::CS_SmallNarrow }, { &toLow_.shader, &built::CS_SmallLow } }, why2))
        return no(pushmpc::shaders::Failed(bad, why2));
    return true;
}

std::pair<int, int> SmallMaker::Middle(const Layout& l)
{
    constexpr int kSdrX = 960, kSdrY = 540, kHdrX = 480, kHdrY = 270;
    const bool sdr = l.colours.how == Colours::How::Sdr;
    return { std::max(2, std::min(sdr ? kSdrX : kHdrX, l.width) & ~1), std::max(2, std::min(sdr ? kSdrY : kHdrY, l.height) & ~1) };
}

bool SmallMaker::Ready(const Layout& l)
{
    if (l == layout_ && middle_) return true;
    layout_ = l; middle_.Reset(); scaler_.Reset(); views_.clear(); pending_.clear();
    std::tie(width_, height_) = Middle(l);
    const bool ten = l.format == DXGI_FORMAT_P010;
    HRESULT hr = S_OK; const auto ok = [&](HRESULT r) { return SUCCEEDED(hr = r); };
    ComPtr<ID3D11Texture2D> middle, light, narrow;
    auto d = Texture(width_, height_, ten ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12, D3D11_BIND_SHADER_RESOURCE | (video_ ? D3D11_BIND_RENDER_TARGET : 0));
    if (!ok(device_->CreateTexture2D(&d, nullptr, &middle))) return No("the picture's texture", hr);
    const auto plane = [&](DXGI_FORMAT f, ComPtr<ID3D11ShaderResourceView>& out) { const CD3D11_SHADER_RESOURCE_VIEW_DESC v(D3D11_SRV_DIMENSION_TEXTURE2D, f); return device_->CreateShaderResourceView(middle.Get(), &v, out.ReleaseAndGetAddressOf()); };
    if (!ok(plane(ten ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM, luma_)) || !ok(plane(ten ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM, chroma_))) return No("the picture's planes", hr);
    const auto step = [&](int w, int h, DXGI_FORMAT f, ComPtr<ID3D11Texture2D>& t, Pass& p, ComPtr<ID3D11ShaderResourceView>* read) {
        const auto x = Texture(w, h, f, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE);
        return ok(device_->CreateTexture2D(&x, nullptr, t.ReleaseAndGetAddressOf())) && ok(device_->CreateUnorderedAccessView(t.Get(), nullptr, p.out.ReleaseAndGetAddressOf()))
            && (!read || ok(device_->CreateShaderResourceView(t.Get(), nullptr, read->ReleaseAndGetAddressOf()))); };
    if (!step(width_, height_, DXGI_FORMAT_R16G16B16A16_FLOAT, light, toLight_, &light_) || !step(kSmallX, height_, DXGI_FORMAT_R32G32B32A32_FLOAT, narrow, toNarrow_, &narrow_)
        || !step(kSmallX, kSmallY, DXGI_FORMAT_R8G8B8A8_UNORM, small_, toLow_, nullptr)) return No("the small picture's textures", hr);
    for (auto& b : back_) { auto x = Texture(kSmallX, kSmallY, DXGI_FORMAT_R8G8B8A8_UNORM, 0); x.Usage = D3D11_USAGE_STAGING; x.CPUAccessFlags = D3D11_CPU_ACCESS_READ; if (!ok(device_->CreateTexture2D(&x, nullptr, b.ReleaseAndGetAddressOf()))) return No("the way back", hr); }
    Numbers n{ { uint32_t(width_), uint32_t(height_) }, uint32_t(l.colours.how), l.colours.peak / kHundred, {}, {}, {}, {}, {} };
    Codes(ten, l.colours.full, n); Matrix(l.colours.matrix, n);
    if (!ok(Constants(device_.Get(), n, toLight_.constants)) || !ok(Constants(device_.Get(), n, toNarrow_.constants))) return No("the numbers", hr);
    if (l.colours.how != Colours::How::Sdr) Matrix(Colours::Matrix::Bt709, n);   // what the first step makes of HDR
    if (!ok(Constants(device_.Get(), n, toLow_.constants))) return No("the numbers", hr);
    const auto rows = [&](const Rows& r, Pass& p) { return ok(Constants(device_.Get(), RowNumbers{ r.reach, {} }, p.reach)) && ok(List(device_.Get(), r.weights, DXGI_FORMAT_R32_FLOAT, p.weights)) && ok(List(device_.Get(), r.first, DXGI_FORMAT_R32_UINT, p.first)); };
    if (!rows(RowsOf(width_, kSmallX, kSmallX / 2), toNarrow_) || !rows(RowsOf(height_, kSmallY, 0), toLow_)) return No("the weights", hr);
    middle_ = middle;
    return true;
}

// the card's video unit brings the decoder's picture to the middle size and leaves its luma and chroma what they are
bool SmallMaker::Scaler(const Layout& l, int w, int h)
{
    if (scaler_) return true;
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC c{}; c.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE; c.InputFrameRate = c.OutputFrameRate = { 1, 1 };
    c.InputWidth = UINT(l.width); c.InputHeight = UINT(l.height); c.OutputWidth = UINT(w); c.OutputHeight = UINT(h); c.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HRESULT hr = videoDevice_->CreateVideoProcessorEnumerator(&c, &kinds_);
    if (FAILED(hr)) return No("the video unit", hr);
    if (FAILED(hr = videoDevice_->CreateVideoProcessor(kinds_.Get(), 0, &scaler_))) return No("the video unit", hr);
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC o{}; o.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    if (FAILED(hr = videoDevice_->CreateVideoProcessorOutputView(middle_.Get(), kinds_.Get(), &o, &scaled_))) { scaler_.Reset(); return No("the video unit's output", hr); }
    constexpr int kSdHeight = 576;
    const DXGI_COLOR_SPACE_TYPE space = l.colours.how == Colours::How::Hlg ? DXGI_COLOR_SPACE_YCBCR_STUDIO_GHLG_TOPLEFT_P2020 : l.colours.how == Colours::How::Pq ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G2084_LEFT_P2020
        : l.height <= kSdHeight ? DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;   // the same in and out, so that nothing is converted
    videoContext_->VideoProcessorSetStreamColorSpace1(scaler_.Get(), 0, space); videoContext_->VideoProcessorSetOutputColorSpace1(scaler_.Get(), space);
    videoContext_->VideoProcessorSetStreamFrameFormat(scaler_.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(scaler_.Get(), 0, FALSE);
    const RECT from{ 0, 0, l.width, l.height }, to{ 0, 0, w, h };
    videoContext_->VideoProcessorSetStreamSourceRect(scaler_.Get(), 0, TRUE, &from);
    videoContext_->VideoProcessorSetStreamDestRect(scaler_.Get(), 0, TRUE, &to); videoContext_->VideoProcessorSetOutputTargetRect(scaler_.Get(), TRUE, &to);
    return true;
}

bool SmallMaker::Take(ID3D11Texture2D* pictures, UINT slice, const Layout& l, int64_t at)
{
    if (!Ready(l) || !Scaler(l, width_, height_)) return false;
    auto& view = views_[{ pictures, slice }];
    HRESULT hr = S_OK;
    if (!view) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC v{}; v.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D; v.Texture2D.ArraySlice = slice;
        if (FAILED(hr = videoDevice_->CreateVideoProcessorInputView(pictures, kinds_.Get(), &v, &view))) return No("the decoder's picture", hr);
    }
    D3D11_VIDEO_PROCESSOR_STREAM s{}; s.Enable = TRUE; s.pInputSurface = view.Get();
    if (FAILED(hr = videoContext_->VideoProcessorBlt(scaler_.Get(), scaled_.Get(), 0, 1, &s))) return No("the video unit's scaling", hr);
    return Make(at);
}
bool SmallMaker::Take(const uint8_t* luma, UINT lumaRow, const uint8_t* chroma, UINT chromaRow, const Layout& l, int64_t at)
{
    if (!Ready(l)) return false;
    std::vector<uint8_t> whole(size_t(lumaRow) * size_t(height_) + size_t(lumaRow) * size_t(height_ / 2));   // one block: the colours follow the luma with its row length
    std::memcpy(whole.data(), luma, size_t(lumaRow) * size_t(height_));
    for (int y = 0; y < height_ / 2; ++y) std::memcpy(whole.data() + size_t(lumaRow) * size_t(height_ + y), chroma + size_t(chromaRow) * size_t(y), std::min(lumaRow, chromaRow));
    context_->UpdateSubresource(middle_.Get(), 0, nullptr, whole.data(), lumaRow, 0);
    return Make(at);
}

bool SmallMaker::Make(int64_t at)
{
    const auto run = [&](const Pass& p, std::initializer_list<ID3D11ShaderResourceView*> in, int w, int h) {
        ID3D11ShaderResourceView* const none[] = { nullptr, nullptr, nullptr, nullptr, nullptr }; ID3D11UnorderedAccessView* const noOut = nullptr;
        context_->CSSetShaderResources(0, UINT(std::size(none)), none);
        ID3D11Buffer* const k[] = { p.constants.Get(), p.reach.Get() };
        context_->CSSetConstantBuffers(0, UINT(std::size(k)), k);
        context_->CSSetUnorderedAccessViews(0, 1, p.out.GetAddressOf(), nullptr);
        context_->CSSetShaderResources(0, UINT(in.size()), in.begin());
        context_->CSSetShader(p.shader.Get(), nullptr, 0);
        context_->Dispatch(UINT(w + kGroup - 1) / kGroup, UINT(h + kGroup - 1) / kGroup, 1);
        context_->CSSetUnorderedAccessViews(0, 1, &noOut, nullptr);
    };
    run(toLight_, { luma_.Get(), chroma_.Get() }, width_, height_);
    run(toNarrow_, { nullptr, nullptr, light_.Get(), toNarrow_.weights.Get(), toNarrow_.first.Get() }, kSmallX, height_);
    run(toLow_, { nullptr, nullptr, narrow_.Get(), toLow_.weights.Get(), toLow_.first.Get() }, kSmallX, kSmallY);
    context_->CopyResource(back_[next_].Get(), small_.Get());
    context_->Flush();
    pending_.push_back({ next_, at }); next_ = (next_ + 1) % kRing;
    return true;
}
bool SmallMaker::Give(Small& out)
{
    const Pending p = pending_.front(); pending_.pop_front();
    D3D11_MAPPED_SUBRESOURCE m{};
    const double from = MonoMs();
    const HRESULT hr = context_->Map(back_[p.slot].Get(), 0, D3D11_MAP_READ, 0, &m);
    waitedMs_ += MonoMs() - from;
    if (FAILED(hr)) return No("reading the small picture", hr);
    out.at = p.at;
    constexpr size_t kThree = 3, kFour = 4;
    for (size_t y = 0; y < size_t(kSmallY); ++y) for (size_t x = 0; x < size_t(kSmallX); ++x)
        std::memcpy(&out.rgb[(y * size_t(kSmallX) + x) * kThree], static_cast<const uint8_t*>(m.pData) + y * m.RowPitch + x * kFour, kThree);
    context_->Unmap(back_[p.slot].Get(), 0);
    return true;
}

}  // namespace pm::ahead
