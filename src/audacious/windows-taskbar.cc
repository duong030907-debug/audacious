#include <windows.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <algorithm>
#include <cwchar>
#include <cstdlib>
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
bool waiting_logged = false;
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
LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                             UINT_PTR, DWORD_PTR)
{
    if (msg == taskbar_created)
    {
        buttons_added = false;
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
        if (window == hwnd) { window = nullptr; buttons_added = false; }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

BOOL CALLBACK find_window(HWND hwnd, LPARAM param)
{
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || tid != GetCurrentThreadId() ||
        !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) ||
        (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW))
        return TRUE;
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect)) return TRUE;
    auto candidate = reinterpret_cast<HWND *>(param);
    RECT old{};
    if (*candidate) GetWindowRect(*candidate, &old);
    if (!*candidate || (rect.right-rect.left)*(rect.bottom-rect.top) >
        (old.right-old.left)*(old.bottom-old.top))
        *candidate = hwnd;
    return TRUE;
}

void refresh(void *)
{
    if (!active || !taskbar) return;
    if (!window)
    {
        HWND candidate = nullptr;
        EnumWindows(find_window, reinterpret_cast<LPARAM>(&candidate));
        if (!candidate)
        {
            if (!waiting_logged) AUDWARN("Windows taskbar: waiting for main window\n");
            waiting_logged = true;
            return;
        }
        if (!SetWindowSubclass(candidate, window_proc, subclass_id, 0))
        {
            AUDWARN("Windows taskbar: window subclass failed (%lu)\n", static_cast<unsigned long>(GetLastError()));
            return;
        }
        AUDWARN("Windows taskbar: attached to window %p\n", static_cast<void *>(candidate));
        waiting_logged = false;
        add_failure_logged = false;
        window = candidate;
        buttons_added = false;
    }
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
        taskbar->ThumbBarUpdateButtons(window, 3, buttons);

    int length = playing && aud_drct_get_ready() ? aud_drct_get_length() : 0;
    if (!aud_get_bool("windows_taskbar_progress") || !playing || length <= 0)
        taskbar->SetProgressState(window, TBPF_NOPROGRESS);
    else
    {
        taskbar->SetProgressState(window, paused ? TBPF_PAUSED : TBPF_NORMAL);
        taskbar->SetProgressValue(window, std::clamp(aud_drct_get_time(), 0, length), length);
    }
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
    timer_remove(TimerRate::Hz1, refresh, nullptr);
    for (auto hook : hooks) hook_dissociate(hook, changed);
    if (window && IsWindow(window))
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
    taskbar->Release();
    taskbar = nullptr;
    for (auto & icon : icons) { if (icon) DestroyIcon(icon); icon = nullptr; }
    if (apartment) { CoUninitialize(); apartment = false; }
}
