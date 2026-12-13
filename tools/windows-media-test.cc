#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <shobjidl.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Playback.h>
#include <cstdio>
#include <chrono>

using namespace winrt;
using namespace Windows::Media;
using namespace Windows::Media::Playback;
static ITaskbarList3 * taskbar = nullptr;
static UINT ready_message;
static bool ready = false;
static bool paused = false;
static unsigned position = 0;
static MediaPlayer player{nullptr};
static SystemMediaTransportControls controls{nullptr};
static event_token token{};
static bool registered = false;
static constexpr UINT media_command = WM_APP + 1;

static void report(const char * name, HRESULT hr)
{
    std::printf("%s: 0x%08lx %s\n", name, static_cast<unsigned long>(hr),
                SUCCEEDED(hr) ? "OK" : "FAILED");
    std::fflush(stdout);
}
static void update(HWND hwnd)
{
    if (ready && taskbar)
    {
        report("SetProgressState", taskbar->SetProgressState(hwnd, paused ? TBPF_PAUSED : TBPF_NORMAL));
        report("SetProgressValue", taskbar->SetProgressValue(hwnd, position, 100));
    }
    if (controls)
    {
        try
        {
            controls.PlaybackStatus(paused ? MediaPlaybackStatus::Paused : MediaPlaybackStatus::Playing);
            SystemMediaTransportControlsTimelineProperties timeline;
            timeline.StartTime(std::chrono::seconds(0));
            timeline.MinSeekTime(std::chrono::seconds(0));
            timeline.EndTime(std::chrono::seconds(100));
            timeline.MaxSeekTime(std::chrono::seconds(100));
            timeline.Position(std::chrono::seconds(position));
            controls.UpdateTimelineProperties(timeline);
        }
        catch (const hresult_error & e) { report("SMTC timeline/status", e.code().value); }
    }
}
static LRESULT CALLBACK wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == ready_message && ready_message)
    {
        std::puts("TaskbarButtonCreated received");
        ready = true;
        if (taskbar)
        {
            THUMBBUTTON button{};
            button.dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
            button.iId = 1;
            button.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            lstrcpyW(button.szTip, L"Toggle playback");
            button.dwFlags = THBF_ENABLED;
            report("ThumbBarAddButtons", taskbar->ThumbBarAddButtons(hwnd, 1, &button));
        }
        update(hwnd);
        return 0;
    }
    if (msg == WM_TIMER)
    {
        if (!paused) position = (position + 5) % 100;
        update(hwnd);
        return 0;
    }
    if ((msg == WM_COMMAND && HIWORD(wp) == THBN_CLICKED && LOWORD(wp) == 1) || msg == media_command)
    {
        if (msg == media_command) paused = wp == 0;
        else paused = !paused;
        std::printf("Playback command: %s\n", paused ? "pause" : "play");
        update(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY)
    {
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
int main()
{
    try { init_apartment(apartment_type::single_threaded); }
    catch (const hresult_error & e) { report("COM initialization", e.code().value); return 1; }
    ready_message = RegisterWindowMessageW(L"TaskbarButtonCreated");
    report("CoCreateInstance TaskbarList", CoCreateInstance(CLSID_TaskbarList, nullptr,
        CLSCTX_INPROC_SERVER, IID_ITaskbarList3, reinterpret_cast<void **>(&taskbar)));
    if (taskbar) report("HrInit", taskbar->HrInit());
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AudaciousMediaDiagnostic";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Audacious Windows API diagnostic",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 480, 240,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) { std::printf("CreateWindow failed: %lu\n", GetLastError()); if(taskbar) taskbar->Release(); uninit_apartment(); return 1; }
    try
    {
        player = MediaPlayer();
        player.CommandManager().IsEnabled(false);
        controls = player.SystemMediaTransportControls();
        controls.IsEnabled(true);
        controls.IsPlayEnabled(true);
        controls.IsPauseEnabled(true);
        auto updater = controls.DisplayUpdater();
        updater.Type(MediaPlaybackType::Music);
        updater.MusicProperties().Title(L"Windows API diagnostic");
        updater.MusicProperties().Artist(L"Audacious test");
        std::printf("DisplayUpdater.Update: %s\n", updater.Update() ? "true" : "false");
        token = controls.ButtonPressed([hwnd](auto const &, auto const & args) {
            if (args.Button() == SystemMediaTransportControlsButton::Play)
                PostMessageW(hwnd, media_command, 1, 0);
            else if (args.Button() == SystemMediaTransportControlsButton::Pause)
                PostMessageW(hwnd, media_command, 0, 0);
        });
        registered = true;
        update(hwnd);
    }
    catch (const hresult_error & e) { report("SMTC initialization", e.code().value); }
    ShowWindow(hwnd, SW_SHOW);
    SetTimer(hwnd, 1, 5000, nullptr);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    try { if (registered) controls.ButtonPressed(token); if (controls) controls.IsEnabled(false); if (player) player.Close(); } catch (...) {}
    controls = nullptr;
    player = nullptr;
    if (taskbar) taskbar->Release();
    uninit_apartment();
    return 0;
}
