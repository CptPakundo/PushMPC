// own_methods.h: the maker's files the core's graph opens itself (part_methods.h Files::Core): one start and one note per method and graph, as an engine part's method has them
// (pushmpc/method_host.h Start). The graph opens them all in one call: the piece that failed says which of them said no, and after a crash only the ones that never ran here are to
// blame, where there are such. With the device gone (a GPU reset, a driver change) no method is at fault: nothing is said of it.
#pragma once
#include "engine/src/part_methods.h"
#include "veyra/engine/BackendRecovery.h"
#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace pushmpc::core {

struct OwnMethod { const char* method; veyra::engine::FailedBackend piece; };   // piece: of the graph
class OwnMethods {
public:
    using Piece = veyra::engine::FailedBackend;
    using Live = std::function<bool(Piece)>;   // this piece of the graph runs, and not a substitute for it
    explicit OwnMethods(const parts::Part& core = parts::itself()) : core_(&core) {}

    // "" = the graph may open them, else why one may not, and its piece
    std::string plan(const std::vector<OwnMethod>& l, const parts::On& on, Piece& piece, std::function<bool()> deviceLost = [] { return false; }) {
        starts_.clear(); asked_ = l; deviceLost_ = std::move(deviceLost);
        for (const OwnMethod& m : l) if (std::string no = parts::barred(*core_, m.method, &on); !no.empty()) { piece = m.piece; return no; }
        if (!core_->why.empty()) return {};   // no install, no record: no note
        const auto ran = [&, &p = core_->passed](const OwnMethod& m) { return p.core == core_->core && p.driver == on.driver && std::find(p.methods.begin(), p.methods.end(), core_->id + "/" + m.method) != p.methods.end(); };
        const bool all = std::all_of(l.begin(), l.end(), ran);
        for (const OwnMethod& m : l) if (all || !ran(m)) starts_.emplace_back(parts::Start(*core_, m.method, on), m.piece);
        return {};
    }
    bool asks(std::string_view method) const { return std::any_of(asked_.begin(), asked_.end(), [&](const OwnMethod& m) { return method == m.method; }); }   // this graph is built for it
    std::string names() const { std::string l; for (const OwnMethod& m : asked_) l += (l.empty() ? "" : ", ") + std::string(m.method); return l; }
    int32_t open(const std::function<int32_t()>& graph, size_t from = 0) {
        return from == starts_.size() ? graph() : starts_[from].first.watch([&] { return open(graph, from + 1); });
    }
    void lost(Piece piece, const std::string& why) {   // the graph goes on without it. DLAA is the upscaler at the film's own size: one method, two pieces of the graph
        if (piece == Piece::Dlaa) piece = Piece::Sr;
        const bool device = deviceLost_();
        for (auto& [start, of] : starts_) if (of == piece) { if (!device) start.failed(why); else if (start.waits()) start.none(); }
    }
    void failed(Piece piece, const std::string& why) {   // and takes the graph with it: the others that had no word yet said nothing
        lost(piece, why);
        for (auto& [start, of] : starts_) if (start.waits()) start.none();
        starts_.clear();
    }
    void picture(const Live& live) { for (auto& [start, of] : starts_) if (start.waits() && live(of) && start.steady()) tell(start, madeBy(start)); }
    // the graph goes in good order: which of them ran, and on whose file, is asked while it is there, the word is given when it is gone
    std::function<void()> closing(const Live& live) {
        std::vector<std::optional<std::string>> by; const bool device = deviceLost_(); for (const auto& [start, of] : starts_) by.push_back(!device && live(of) ? madeBy(start) : std::nullopt);
        return [this, by] { for (size_t i = 0; i < by.size() && i < starts_.size(); ++i) if (parts::Start& s = starts_[i].first; s.waits()) { tell(s, by[i]); } starts_.clear(); };
    }

private:
    static std::optional<std::string> madeBy(const parts::Start& s) { return parts::madeBy(*parts::known(parts::kOwnPart, s.method())); }
    static void tell(parts::Start& s, const std::optional<std::string>& by) { if (by) s.passed(*by); else s.none(); }   // on none of its makers' files: nothing is known of them
    const parts::Part* core_;
    std::function<bool()> deviceLost_ = [] { return false; };   // asked when a word is due
    std::vector<OwnMethod> asked_;
    std::vector<std::pair<parts::Start, Piece>> starts_;
};

}  // namespace pushmpc::core
