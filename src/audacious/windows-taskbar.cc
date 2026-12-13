#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <algorithm>
#include <cwchar>
#include <cstdlib>
#ifdef USE_QT
#include <QApplication>
#include <QWidget>
#include <QAbstractNativeEventFilter>
#include <QMainWindow>
#endif
#include <libaudcore/drct.h>
#include <libaudcore/hook.h>
#include <libaudcore/runtime.h>

namespace
{
ITaskbarList3 * taskbar = nullptr;
HWND window = nullptr;
UINT taskbar_created = 0;
bool apartment = false, buttons_added = false;
HICON icons[4]{};
constexpr UINT first_button = 0x7e10;
constexpr UINT_PTR subclass_id = 0x415544;
bool active = false;
HHOOK message_hook = nullptr;
bool taskbar_ready = false;
HRESULT last_progress_error = S_OK;
bool add_failure_logged = false;

HICON make_icon(int kind)
{
    // Monochrome 16x16 icon: transparent background, contrasting glyph.
    BYTE and_mask[32], xor_mask[32]{};
    for (auto & b : and_mask) b = 0xff;
    for (int y = 3; y < 13; ++y)
        for (int x = 3; x < 13; ++x)
        {
            bool on = false;
            if (kind == 0) on = x == 3 || (x >= 5 && x <= 12 && std::abs(y - 7) <= (x - 4) / 2);
            if (kind == 1) on = x <= 5 || x >= 10;
            if (kind == 2) on = x <= 12 && std::abs(y - 7) <= (13 - x) / 2;
            if (kind == 3) on = x == 12 || (x <= 10 && std::abs(y - 7) <= (11 - x) / 2);
            if (on) xor_mask[y * 2 + x / 8] |= BYTE(0x80 >> (x % 8));
        }
    return CreateIcon(GetModuleHandleW(nullptr), 16, 16, 1, 1, and_mask, xor_mask);
}

void refresh(void *);
#ifdef USE_QT
bool is_player_window(HWND hwnd)
{
    auto widget = QWidget::find(reinterpret_cast<WId>(hwnd));
    return widget && widget->isWindow() &&
        (qobject_cast<QMainWindow *>(widget) ||
         (widget->windowType() == Qt::Window && !widget->parentWidget()));
}
#endif
LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                             UINT_PTR, DWORD_PTR)
{
    if (msg == taskbar_created)
    {
        buttons_added = false;
        taskbar_ready = true;
        refresh(nullptr);
    }
    else if (msg == WM_COMMAND && HIWORD(wp) == THBN_CLICKED &&
             aud_get_bool("windows_taskbar_controls"))
    {
        switch (LOWORD(wp))
        {
        case first_button: aud_drct_pl_prev(); return 0;
        case first_button + 1: aud_drct_play_pause(); return 0;
        case first_button + 2: aud_drct_pl_next(); return 0;
        }
    }
    else if (msg == WM_NCDESTROY)
    {
        RemoveWindowSubclass(hwnd, window_proc, subclass_id);
        if (window == hwnd) { window = nullptr; buttons_added = false; taskbar_ready = false; }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// Observe the shell's readiness message on the GUI thread before dispatch.
LRESULT CALLBACK observe_message(int code, WPARAM wp, LPARAM lp)
{
    if (code >= 0 && active)
    {
        auto msg = reinterpret_cast<const CWPSTRUCT *>(lp);
        if (msg->message == taskbar_created && msg->hwnd &&
            GetAncestor(msg->hwnd, GA_ROOT) == msg->hwnd &&
            !GetWindow(msg->hwnd, GW_OWNER)
#ifdef USE_QT
            && (!qApp || is_player_window(msg->hwnd))
#endif
            )
        {
            if (!window)
            {
                if (SetWindowSubclass(msg->hwnd, window_proc, subclass_id, 0))
                {
                    window = msg->hwnd;
                    AUDINFO("Windows taskbar: attached to shell-confirmed window %p\n", static_cast<void *>(window));
                }
            }
            if (window == msg->hwnd)
            {
                taskbar_ready = true;
                buttons_added = false;
                add_failure_logged = false;
            }
        }
    }
    return CallNextHookEx(message_hook, code, wp, lp);
}

#ifdef USE_QT
// Qt delivers native shell messages even when they bypass WH_CALLWNDPROC.
class NativeFilter : public QAbstractNativeEventFilter
{
public:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    bool nativeEventFilter(const QByteArray &, void * message, qintptr *) override
#else
    bool nativeEventFilter(const QByteArray &, void * message, long *) override
#endif
    {
        auto msg = static_cast<MSG *>(message);
        if (active && msg && msg->message == taskbar_created &&
            is_player_window(msg->hwnd) && (!window || window == msg->hwnd))
        {
            if (!window && SetWindowSubclass(msg->hwnd, window_proc, subclass_id, 0))
            {
                window = msg->hwnd;
                AUDINFO("Windows taskbar: Qt player HWND %p\\n", static_cast<void *>(window));
            }
            if (window == msg->hwnd && !taskbar_ready)
            {
                taskbar_ready = true;
                buttons_added = false;
                refresh(nullptr);
            }
        }
        return false;
    }
};
NativeFilter native_filter;
bool filter_installed = false;
#endif

void refresh(void *)
{
    if (!active || !taskbar) return;
#ifdef USE_QT
    if (qApp && !filter_installed)
    {
        qApp->installNativeEventFilter(&native_filter);
        filter_installed = true;
    }
#endif
    if (!window || !taskbar_ready) return;
    bool playing = aud_drct_get_playing();
    bool paused = playing && aud_drct_get_paused();
    bool show = aud_get_bool("windows_taskbar_controls");
    THUMBBUTTON buttons[3]{};
    const wchar_t * tips[] = {L"Previous", playing && !paused ? L"Pause" : L"Play", L"Next"};
    HICON selected[] = {icons[0], playing && !paused ? icons[1] : icons[2], icons[3]};
    for (UINT i = 0; i < 3; ++i)
    {
        buttons[i].dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        buttons[i].iId = first_button + i;
        buttons[i].hIcon = selected[i];
        buttons[i].dwFlags = show ? THBF_ENABLED : THBF_HIDDEN;
        std::wcsncpy(buttons[i].szTip, tips[i], 259);
    }
    if (!buttons_added && show)
    {
        HRESULT hr = taskbar->ThumbBarAddButtons(window, 3, buttons);
        buttons_added = SUCCEEDED(hr);
        if (buttons_added) AUDWARN("Windows taskbar: thumbnail buttons added\n");
        else if (!add_failure_logged)
        {
            AUDWARN("Windows taskbar: ThumbBarAddButtons failed (0x%08x)\n", static_cast<unsigned>(hr));
            add_failure_logged = true;
        }
    }
    else if (buttons_added)
    {
        HRESULT hr = taskbar->ThumbBarUpdateButtons(window, 3, buttons);
        if (FAILED(hr) && !add_failure_logged) { AUDWARN("Windows taskbar: update buttons failed (0x%08x)\n", static_cast<unsigned>(hr)); add_failure_logged = true; }
    }

    int length = playing && aud_drct_get_ready() ? aud_drct_get_length() : 0;
    HRESULT progress_hr;
    if (!aud_get_bool("windows_taskbar_progress") || !playing || length <= 0)
        progress_hr = taskbar->SetProgressState(window, TBPF_NOPROGRESS);
    else
    {
        progress_hr = taskbar->SetProgressState(window, paused ? TBPF_PAUSED : TBPF_NORMAL);
        if (SUCCEEDED(progress_hr)) progress_hr = taskbar->SetProgressValue(window, std::clamp(aud_drct_get_time(), 0, length), length);
    }
    if (FAILED(progress_hr) && progress_hr != last_progress_error)
        AUDWARN("Windows taskbar: progress failed (0x%08x)\n", static_cast<unsigned>(progress_hr));
    last_progress_error = progress_hr;
}

void changed(void *, void *) { refresh(nullptr); }
const char * const hooks[] = {"playback begin", "playback ready", "playback pause",
                              "playback unpause", "playback seek", "playback stop"};
}

void windows_taskbar_init()
{
    if (active || aud_get_headless_mode()) return;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    apartment = SUCCEEDED(hr);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) return;
    hr = CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER,
                          IID_ITaskbarList3, reinterpret_cast<void **>(&taskbar));
    if (FAILED(hr) || FAILED(taskbar->HrInit()))
    {
        if (taskbar) { taskbar->Release(); taskbar = nullptr; }
        if (apartment) { CoUninitialize(); apartment = false; }
        AUDWARN("Windows taskbar initialization failed\n");
        return;
    }
    taskbar_created = RegisterWindowMessageW(L"TaskbarButtonCreated");
    for (int i = 0; i < 4; ++i) icons[i] = make_icon(i);
    message_hook = SetWindowsHookExW(WH_CALLWNDPROC, observe_message, nullptr, GetCurrentThreadId());
    if (!message_hook) AUDWARN("Windows taskbar: cannot install readiness hook\n");
    active = true;
    AUDWARN("Windows taskbar: initialized (buttons=%d, progress=%d)\n", aud_get_bool("windows_taskbar_controls"), aud_get_bool("windows_taskbar_progress"));
    for (auto hook : hooks) hook_associate(hook, changed, nullptr);
    timer_add(TimerRate::Hz1, refresh, nullptr);
    refresh(nullptr);
}

void windows_taskbar_cleanup()
{
    if (!active) return;
    active = false;
#ifdef USE_QT
    if (qApp && filter_installed) qApp->removeNativeEventFilter(&native_filter);
    filter_installed = false;
#endif
    if (message_hook) { UnhookWindowsHookEx(message_hook); message_hook = nullptr; }
    timer_remove(TimerRate::Hz1, refresh, nullptr);
    for (auto hook : hooks) hook_dissociate(hook, changed);
    if (window && IsWindow(window) && taskbar_ready)
    {
        taskbar->SetProgressState(window, TBPF_NOPROGRESS);
        if (buttons_added)
        {
            THUMBBUTTON buttons[3]{};
            for (UINT i = 0; i < 3; ++i)
            {
                buttons[i].iId = first_button + i;
                buttons[i].dwMask = THB_FLAGS;
                buttons[i].dwFlags = THBF_HIDDEN;
            }
            taskbar->ThumbBarUpdateButtons(window, 3, buttons);
        }
        RemoveWindowSubclass(window, window_proc, subclass_id);
    }
    window = nullptr;
    buttons_added = false;
    taskbar_ready = false;
    taskbar->Release();
    taskbar = nullptr;
    for (auto & icon : icons) { if (icon) DestroyIcon(icon); icon = nullptr; }
    if (apartment) { CoUninitialize(); apartment = false; }
}
