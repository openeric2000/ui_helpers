#pragma once

#include <atomic>
#include <thread>

#include <windows.h>
#include <dwmapi.h>

namespace uih {

// Nocturne：細捲軸淡入淡出的時脈（2026-12-22：原本 16 ms 的 SetTimer 只有約每秒 64 格，主螢幕 240 Hz、副螢幕 144 Hz）。
// 做法跟 Columns UI 的 nocturne_segment::FrameClock 一樣：有動畫才開一條執行緒，每次 DwmFlush（等到下一次畫面合成）
// 送一則 message() 給浮層視窗；浮層算完一格呼叫 frame_done 才會送下一則，不會堆積。
// 同一份內容放在兩個地方（album_list_panel 的 foo_uie_albumlist/thin_scrollbar_clock.h 也有一份），改的時候兩邊一起改
class ThinScrollbarClock {
public:
    ThinScrollbarClock() = default;
    ThinScrollbarClock(const ThinScrollbarClock&) = delete;
    ThinScrollbarClock& operator=(const ThinScrollbarClock&) = delete;
    ~ThinScrollbarClock() { stop(); }

    static UINT message()
    {
        static const UINT id = RegisterWindowMessage(L"Nocturne.ThinScrollbarFrame");
        return id;
    }

    // 已經在跑就不做事
    void ensure(HWND wnd)
    {
        if (m_running || !wnd)
            return;

        if (m_thread.joinable())
            m_thread.join();

        m_pending = false;
        m_running = true;
        m_thread = std::thread([this, wnd, msg = message()] {
            while (m_running) {
                // DWM 不能用時退回約 4 ms
                if (FAILED(DwmFlush()))
                    Sleep(4);

                if (m_running && !m_pending.exchange(true))
                    PostMessage(wnd, msg, 0, 0);
            }
        });
    }

    // 要等背景執行緒結束，最久等一次畫面合成（240 Hz 約 4 ms）；停掉之後還可能收到已經送出的那一則，處理時先看 active()
    void stop()
    {
        m_running = false;

        if (m_thread.joinable())
            m_thread.join();
    }

    void frame_done() { m_pending = false; }
    bool active() const { return m_running; }

private:
    std::thread m_thread;
    std::atomic<bool> m_running{};
    std::atomic<bool> m_pending{};
};

} // namespace uih
