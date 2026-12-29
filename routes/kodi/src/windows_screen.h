// windows_screen.h: Windows' own word on the screen Kodi's window is on, for our own engines, by the one reader (platform/display/reader.h). Its thread runs for the plan's answer, and then
// only while HDR goes out. Kodi waits for none of it longer than kPatience: a call of Windows' that stands keeps its thread and this library, and the screen is not known for the rest of the film
#pragma once
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <utility>
#include "screen_hdr.h"
#include "../../../platform/display/reader.h"
#include "../../../platform/os/stay_loaded.h"

namespace pmk {

class WindowsScreenReader {
public:
    static constexpr int kPatienceMs = 3000, kLookMs = 2;
    static constexpr std::chrono::milliseconds kPatience{ kPatienceMs }, kLook{ kLookMs };
    static pm::DisplayIo Io() { pm::DisplayIo io; io.driver = [](pm::Display&, HWND, const MONITORINFOEXW&, pm::VrrMode, bool) {}; return io; }   // what the graphics driver adds is variable refresh: not asked for here
    explicit WindowsScreenReader(pm::DisplayIo io = Io()) : m_reader([this](std::function<void()> f) { Spawn(std::move(f)); }, std::move(io)) {}
    ~WindowsScreenReader() { Stop(); }
    WindowsScreenReader(const WindowsScreenReader&) = delete;
    WindowsScreenReader& operator=(const WindowsScreenReader&) = delete;

    ScreenHdr Plan(HWND wnd)
    {
        m_wnd = wnd; pm::DisplayReader::AnswerPtr is; Stop();
        if (!m_stands) {
            m_reader.Start({ .wnd = m_wnd });
            for (const auto until = std::chrono::steady_clock::now() + kPatience; !(is = m_reader.Latest()) && std::chrono::steady_clock::now() < until;) std::this_thread::sleep_for(kLook);
            Stop(is ? kPatience : std::chrono::milliseconds(0));
        }
        if (!is) return WindowsScreen(false, false, 0, 0);
        const bool on = is->d.hdr;
        return WindowsScreen(is->d.hdrRead, on, on ? is->light.peakNits : 0, on ? is->light.fullFrameNits : 0);
    }
    int On()   // 1 / 0 / -1 (not known); never waits
    {
        if (m_stands) return -1;
        m_reader.Start({ .wnd = m_wnd }); const auto is = m_reader.Latest();
        return is && is->d.hdrRead ? int(is->d.hdr) : -1;
    }
    void Rest() { m_reader.Stop(); }   // HDR goes out no more, and nobody asks; never waits

private:
    void Spawn(std::function<void()> f)
    {
        End(std::chrono::milliseconds(0));   // the one that was sent to rest
        std::promise<void> over; m_over = over.get_future();
        m_thread = std::thread([f = std::move(f), over = std::move(over)]() mutable { f(); over.set_value(); });
    }
    void Stop(std::chrono::milliseconds patience = kPatience)
    {
        m_reader.Stop(); End(patience);
    }
    void End(std::chrono::milliseconds patience)
    {
        if (!m_thread.joinable()) return;
        if (m_over.wait_for(patience) == std::future_status::ready) return m_thread.join();
        static const char here = 0; pm::StayLoaded(&here); m_thread.detach(); m_stands = true;
    }
    std::thread m_thread; std::future<void> m_over;
    HWND m_wnd = nullptr; bool m_stands = false;
    pm::DisplayReader m_reader;
};

} // namespace pmk
