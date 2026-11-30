/*
 * Windows System Media Transport Controls integration.
 *
 * This module is intentionally isolated from the rest of Audacious and is
 * compiled only for native MSVC Windows builds with the Windows SDK.
 */

#include "windows-smtc.h"

#ifdef HAVE_WINDOWS_SMTC

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Media.Playback.h>

#include <libaudcore/drct.h>
#include <libaudcore/hook.h>
#include <libaudcore/mainloop.h>
#include <libaudcore/tuple.h>

using namespace winrt;
using namespace Windows::Media;
using namespace Windows::Media::Playback;
using namespace Windows::Media::Control;

namespace
{
MediaPlayer player{nullptr};
SystemMediaTransportControls controls{nullptr};
event_token button_token{};
bool started = false;

void dispatch_play(void *)
{
    if (aud_drct_get_paused() || !aud_drct_get_playing())
        aud_drct_play();
}

void dispatch_pause(void *)
{
    if (aud_drct_get_playing() && !aud_drct_get_paused())
        aud_drct_pause();
}

void dispatch_toggle(void *)
{
    aud_drct_play_pause();
}

void dispatch_previous(void *)
{
    aud_drct_pl_prev();
}

void dispatch_next(void *)
{
    aud_drct_pl_next();
}

void button_pressed(SystemMediaTransportControls const &,
                    SystemMediaTransportControlsButtonPressedEventArgs const & args)
{
    switch (args.Button())
    {
    case SystemMediaTransportControlsButton::Play:
        event_queue("windows smtc play", nullptr);
        break;
    case SystemMediaTransportControlsButton::Pause:
        event_queue("windows smtc pause", nullptr);
        break;
    case SystemMediaTransportControlsButton::PlayPause:
        event_queue("windows smtc toggle", nullptr);
        break;
    case SystemMediaTransportControlsButton::Previous:
        event_queue("windows smtc previous", nullptr);
        break;
    case SystemMediaTransportControlsButton::Next:
        event_queue("windows smtc next", nullptr);
        break;
    default:
        break;
    }
}

void update_metadata(void *)
{
    if (!started)
        return;

    const bool playing = aud_drct_get_playing();
    const bool paused = aud_drct_get_paused();

    controls.PlaybackStatus(playing
        ? (paused ? MediaPlaybackStatus::Paused : MediaPlaybackStatus::Playing)
        : MediaPlaybackStatus::Stopped);

    auto tuple = aud_drct_get_tuple();
    auto updater = controls.DisplayUpdater();
    updater.Type(MediaPlaybackType::Music);

    auto music = updater.MusicProperties();
    if (tuple.valid())
    {
        auto title = tuple.get_str(Tuple::Title);
        auto artist = tuple.get_str(Tuple::Artist);
        auto album = tuple.get_str(Tuple::Album);

        music.Title(to_hstring(title ? (const char *)title : ""));
        music.Artist(to_hstring(artist ? (const char *)artist : ""));
        music.AlbumTitle(to_hstring(album ? (const char *)album : ""));
    }
    else
    {
        auto title = aud_drct_get_title();
        music.Title(to_hstring(title ? (const char *)title : ""));
        music.Artist(L"");
        music.AlbumTitle(L"");
    }

    updater.Update();
}
} // namespace

void windows_smtc_init()
{
    if (started)
        return;

    try
    {
        init_apartment(apartment_type::multi_threaded);

        player = MediaPlayer();
        controls = player.SystemMediaTransportControls();
        controls.IsEnabled(true);
        controls.IsPlayEnabled(true);
        controls.IsPauseEnabled(true);
        controls.IsPlayPauseToggleEnabled(true);
        controls.IsPreviousEnabled(true);
        controls.IsNextEnabled(true);

        button_token = controls.ButtonPressed(button_pressed);

        hook_associate("windows smtc play", dispatch_play, nullptr);
        hook_associate("windows smtc pause", dispatch_pause, nullptr);
        hook_associate("windows smtc toggle", dispatch_toggle, nullptr);
        hook_associate("windows smtc previous", dispatch_previous, nullptr);
        hook_associate("windows smtc next", dispatch_next, nullptr);

        timer_add(TimerRate::Hz1, update_metadata, nullptr);
        started = true;
        update_metadata(nullptr);
    }
    catch (...)
    {
        controls = nullptr;
        player = nullptr;
    }
}

void windows_smtc_cleanup()
{
    if (!started)
        return;

    timer_remove(TimerRate::Hz1, update_metadata, nullptr);
    hook_dissociate("windows smtc play", dispatch_play);
    hook_dissociate("windows smtc pause", dispatch_pause);
    hook_dissociate("windows smtc toggle", dispatch_toggle);
    hook_dissociate("windows smtc previous", dispatch_previous);
    hook_dissociate("windows smtc next", dispatch_next);

    try
    {
        controls.ButtonPressed(button_token);
        controls.IsEnabled(false);
        player.Close();
        controls = nullptr;
        player = nullptr;
        uninit_apartment();
    }
    catch (...)
    {
    }

    started = false;
}

#endif // HAVE_WINDOWS_SMTC
