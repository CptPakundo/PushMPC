// engines/ahead/small.h: pictures of a film, as they come from the decoder, become the small ones the network sees: made by Direct3D 11 on the device that decoded them (a picture the processor
// decoded goes there too), and read back a few pictures later, so that neither waits for the other.
#pragma once
#include <d3d11_1.h>
#include <wrl/client.h>
#include <deque>
#include <map>
#include <string>
#include <utility>
#include "../../engine/src/PushCoreShaderBlobs.h"
#include "../../logic/picture/ahead_read.h"

namespace pm::ahead {

// what a picture's numbers mean
struct Colours {
    enum class How : uint32_t { Sdr, Pq, Hlg } how = How::Sdr;   // engine/shaders/small_picture.hlsl HOW_*
    enum class Matrix { Bt601, Bt709, Bt2020, Smpte240, Fcc } matrix = Matrix::Bt709;
    bool full = false;
    float peak = 1000;   // the brightest it was made for, cd/m2
    bool operator==(const Colours&) const = default;
};
struct Layout { int width = 0, height = 0; DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN; Colours colours; bool operator==(const Layout&) const = default; };

class SmallMaker {
public:
    // a card by its LUID. false: why says what is missing. Not without one: Windows' own Direct3D on the processor takes 80 ms of it a picture
    bool Open(uint64_t card, std::string& why);
    ID3D11Device* Device() const { return device_.Get(); }
    bool Decodes() const { return video_; }   // it has a video unit that Direct3D 11 can ask
    // the size a picture is brought to first. An SDR one is scaled by the card's own video unit in its own luma and chroma, and a larger step there than to 960 x 540 moved the scores
    static std::pair<int, int> Middle(const Layout& l);
    // a decoder's picture (a slice of its textures), or planes in memory of Middle's size: luma, then both colours side by side, of Layout's format
    bool Take(ID3D11Texture2D* pictures, UINT slice, const Layout& l, int64_t at);
    bool Take(const uint8_t* luma, UINT lumaRow, const uint8_t* chroma, UINT chromaRow, const Layout& l, int64_t at);
    bool Due(bool rest) const { return pending_.size() > (rest ? 0 : kLag); }   // rest: no further picture comes that would push the last ones out
    bool Give(Small& out);
    void Forget() { pending_.clear(); }
    std::string Why() const { return why_; }
    double WaitedMs() const { return waitedMs_; }   // for the card, all of it so far

private:
    template <class T> using Com = Microsoft::WRL::ComPtr<T>;
    static constexpr size_t kLag = 3, kRing = kLag + 2;
    struct Pass { Com<ID3D11ComputeShader> shader; Com<ID3D11Buffer> constants, reach; Com<ID3D11ShaderResourceView> weights, first; Com<ID3D11UnorderedAccessView> out; };
    bool Ready(const Layout& l);
    bool Scaler(const Layout& l, int w, int h);
    bool Make(int64_t at);
    bool No(const char* what, HRESULT hr) { why_ = pushmpc::shaders::Failed(what, hr); return false; }

    Com<ID3D11Device> device_; Com<ID3D11DeviceContext> context_;
    Com<ID3D11VideoDevice> videoDevice_; Com<ID3D11VideoContext1> videoContext_;
    Com<ID3D11VideoProcessorEnumerator> kinds_; Com<ID3D11VideoProcessor> scaler_; Com<ID3D11VideoProcessorOutputView> scaled_;
    std::map<std::pair<ID3D11Texture2D*, UINT>, Com<ID3D11VideoProcessorInputView>> views_;
    Com<ID3D11Texture2D> middle_, small_, back_[kRing];
    Com<ID3D11ShaderResourceView> luma_, chroma_, light_, narrow_;
    Pass toLight_, toNarrow_, toLow_;
    Layout layout_; int width_ = 0, height_ = 0;
    struct Pending { size_t slot; int64_t at; };
    std::deque<Pending> pending_; size_t next_ = 0;
    bool video_ = false; std::string why_; double waitedMs_ = 0;
};

}  // namespace pm::ahead
