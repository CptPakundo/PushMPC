// What the component requests (component_requests.h) ask of this PC: the install root, its facts, and the start of the one program that
// changes components: the updater on Windows (--components), the engine's own program on Linux and macOS (app/components, which
// setup.sh keeps in the install folder). Both take the same words (logic/components/commands.h).
#pragma once
#include "../../engine/include/pushmpc/pm_data_root.h"
#include "../../logic/components/components.h"
#include "../../platform/os/child.h"
#ifdef _WIN32
#include "../../platform/os/metered.h"
#include "../../platform/gpu/adapter.h"
#include "../../platform/os/pc_arch.h"
#include "../../platform/store/unlocks.h"   // ReadUnlockMode: the one reader of the unlock switches
#endif
#include "component_requests.h"

namespace pm { namespace app {

struct HostComponents {
#ifdef _WIN32
    static std::filesystem::path Root() { return InstallRoot(); }
    static std::filesystem::path Pins() { return Root() / components::kPinsFolder / components::kPinsFile; }
    static std::filesystem::path Program() { return Root() / names::kUpdaterExe; }
#else
    // setup.sh's folder: the first data root, on a Mac the one behind Application Support
    static std::filesystem::path Root()
    {
        const std::vector<std::string> all = DataRoots();
        constexpr size_t kAt = std::string_view(components::kThisOs) == "macos" ? 1 : 0;
        return all.empty() ? "" : all[std::min(kAt, all.size() - 1)];
    }
    static std::filesystem::path Pins() { return Root() / components::kPinsFile; }
    static std::filesystem::path Program() { return Root() / names::kComponentsExeA; }
#endif
    // Windows: the first hardware adapter (Setup's pick) and the unlocks switched off; elsewhere the parts ask the PC themselves (setup.sh)
    static components::Facts Facts()
    {
        components::Facts f;
#ifdef _WIN32
        const GpuAdapter a = FirstGpu();
        f.vendor = a.vendor; f.device = a.device; f.name = a.name;
        f.arch = PcArch();
        for (int u = 0; u < int(pmu::Unlock::Count); u++)
            if (pmu::ReadUnlockMode(pmu::Unlock(u)) == pmu::UnlockMode::Off) { const std::wstring n = pmu::UnlockName(pmu::Unlock(u)); f.unlocksOff.emplace_back(n.begin(), n.end()); }
#endif
        return f;
    }
    // the user pays for this connection by the byte: parts wait for a click. Elsewhere nothing is loaded without one
    static bool Metered()
    {
#ifdef _WIN32
        return pm::Metered();
#else
        return false;
#endif
    }
    // the runs this window started, one per part (id kAllParts = about every part)
    struct Run {
        std::string op, id; Child program;
#ifdef _WIN32
        std::shared_ptr<void> stop;   // the event that ends its downloads (the updater's --stop-event)
#else
        static constexpr std::nullptr_t stop = nullptr;
#endif
    };
    static inline std::vector<Run> runs;
    static std::vector<RunText> Runs()
    {
        std::vector<RunText> r;
        for (const Run& x : runs) { const bool running = x.program.Running(); r.push_back({ x.op, x.id, running, x.program.Text(), x.program.Code(), x.stop != nullptr }); }
        return r;
    }
    static bool Stop(const std::string& id)
    {
#ifdef _WIN32
        for (const Run& x : runs) if (x.id == id && x.stop && x.program.Running()) return SetEvent(x.stop.get()) != 0;
#endif
        return false;
    }
    static bool Start(std::vector<std::string> words, const std::string& op, const std::string& id)
    {
        const std::filesystem::path root = Root();
        if (root.empty()) return false;
#ifdef _WIN32
        words.insert(words.begin(), "--components");
#endif
        words.insert(words.end(), { "--json", "--install-dir", stored::Text(root), "--pins", stored::Text(Pins()) });
        Run r{ op, id, {} };
#ifdef _WIN32
        static int count = 0;
        const std::string name = "Local\\components-run-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(++count);
        if (const HANDLE e = CreateEventA(nullptr, TRUE, FALSE, name.c_str())) { r.stop.reset(e, CloseHandle); words.insert(words.end(), { "--stop-event", name }); }
#endif
        if (!r.program.Start(Program(), words)) return false;
        std::erase_if(runs, [&](const Run& x) { return x.id == id; });
        runs.push_back(std::move(r));
        return true;
    }
};

} }  // namespace pm::app
