/*
 * Windows System Media Transport Controls integration.
 *
 * This module is intentionally isolated from the rest of Audacious and is
 * compiled when the Windows C++/WinRT capability probe succeeds.
 */

#include "windows-smtc.h"

#ifdef HAVE_WINDOWS_SMTC

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Media.Playback.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <string>
#include <libaudcore/drct.h>
#include <libaudcore/hook.h>
#include <libaudcore/mainloop.h>
#include <libaudcore/tuple.h>
#include <libaudcore/probe.h>
#include <libaudcore/runtime.h>
#include <libaudcore/audstrings.h>

using namespace winrt;
using namespace Windows::Media;
using namespace Windows::Media::Playback;
using namespace Windows::Storage::Streams;

namespace
{
MediaPlayer player{nullptr};
SystemMediaTransportControls controls{nullptr};
event_token button_token{};
bool started = false;
bool apartment = false;
bool button_registered = false;
bool seek_registered = false;
event_token seek_token{};
std::string last_title, last_artist, last_album, last_file;
bool artwork_dirty = true;
AudArtPtr current_art;
const char * const playback_hooks[] = {"playback begin", "playback ready", "playback stop", "playback pause", "playback unpause", "playback seek", "title change", "tuple change"};

void log_failure(const char * operation)
{
    try { throw; }
    catch (const hresult_error & e) { AUDWARN("SMTC %s: 0x%08x %s\n", operation, static_cast<unsigned>(e.code().value), to_string(e.message()).c_str()); }
    catch (...) { AUDWARN("SMTC %s failed\n", operation); }
}
bool metadata_valid = false;

void dispatch_play(void *, void *)
{
    if (aud_drct_get_paused() || !aud_drct_get_playing())
        aud_drct_play();
}

void dispatch_pause(void *, void *)
{
    if (aud_drct_get_playing() && !aud_drct_get_paused())
        aud_drct_pause();
}

void dispatch_stop(void *, void *)
{
    aud_drct_stop();
}

void dispatch_seek(void * data, void *)
{
    int length = aud_drct_get_length();
    if (aud_drct_get_ready() && length > 0)
        aud_drct_seek(std::clamp(*static_cast<int *>(data), 0, length));
}

void seek_requested(SystemMediaTransportControls const &,
                    PlaybackPositionChangeRequestedEventArgs const & args)
{
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(args.RequestedPlaybackPosition()).count();
    auto value = new int(static_cast<int>(std::clamp<decltype(ms)>(ms, 0, 2147483647)));
    event_queue("windows smtc seek", value, [](void * p) { delete static_cast<int *>(p); });
}

void dispatch_previous(void *, void *)
{
    aud_drct_pl_prev();
}

void dispatch_next(void *, void *)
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
    case SystemMediaTransportControlsButton::Stop:
        event_queue("windows smtc stop", nullptr);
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

    try
    {
    const bool playing = aud_drct_get_playing();
    const bool paused = aud_drct_get_paused();

    controls.IsEnabled(playing);
    controls.PlaybackStatus(playing
        ? (paused ? MediaPlaybackStatus::Paused : MediaPlaybackStatus::Playing)
        : MediaPlaybackStatus::Stopped);

    }
    catch (...) { log_failure("playback status"); }
    try
    {
    const bool playing = aud_drct_get_playing();
    int length = playing && aud_drct_get_ready() ? aud_drct_get_length() : 0;
    SystemMediaTransportControlsTimelineProperties timeline;
    auto end = std::chrono::milliseconds(std::max(0, length));
    timeline.StartTime(std::chrono::milliseconds(0));
    timeline.MinSeekTime(std::chrono::milliseconds(0));
    timeline.EndTime(end);
    timeline.MaxSeekTime(end);
    timeline.Position(std::chrono::milliseconds(std::clamp(aud_drct_get_time(), 0, std::max(0, length))));
    controls.UpdateTimelineProperties(timeline);

    }
    catch (...) { log_failure("timeline"); }
    try
    {
    const bool playing = aud_drct_get_playing();
    auto tuple = aud_drct_get_tuple();
    auto title = tuple.valid() ? tuple.get_str(Tuple::Title) : aud_drct_get_title();
    if (!title)
        title = aud_drct_get_title();
    auto artist = tuple.get_str(Tuple::Artist);
    auto album = tuple.get_str(Tuple::Album);
    std::string t = playing && title ? (const char *)title : "";
    std::string a = playing && artist ? (const char *)artist : "";
    std::string b = playing && album ? (const char *)album : "";
    auto filename = playing ? aud_drct_get_filename() : String();
    std::string f = filename ? (const char *)filename : "";
    if (!metadata_valid || f != last_file || artwork_dirty || t != last_title || a != last_artist || b != last_album)
    {
        auto updater = controls.DisplayUpdater();
        updater.Type(MediaPlaybackType::Music);
        auto music = updater.MusicProperties();
        music.Title(to_hstring(t));
        music.Artist(to_hstring(a));
        music.AlbumTitle(to_hstring(b));
        if (f != last_file || artwork_dirty || !metadata_valid)
        {
            updater.Thumbnail(nullptr);
            current_art = AudArtPtr();
            if (filename && aud_drct_get_ready())
            {
                auto art = aud_art_request(filename, AUD_ART_FILE);
                if (art.file())
                {
                    auto uri = Windows::Foundation::Uri(to_hstring(art.file()));
                    updater.Thumbnail(RandomAccessStreamReference::CreateFromUri(uri));
                    current_art = std::move(art);
                }
                else
                    current_art = AudArtPtr();
            }
        }
        updater.Update();
        last_file = f;
        artwork_dirty = false;
        last_title = t;
        last_artist = a;
        last_album = b;
        metadata_valid = true;
    }
    }
    catch (...)
    {
        log_failure("metadata");
    }
}
void playback_changed(void *, void *)
{
    update_metadata(nullptr);
}

void artwork_changed(void *, void *)
{
    artwork_dirty = true;
    update_metadata(nullptr);
}
} // namespace

void windows_smtc_init()
{
    if (started)
        return;

    try
    {
        try
        {
            init_apartment(apartment_type::multi_threaded);
            apartment = true;
        }
        catch (const hresult_error & e)
        {
            if (e.code().value != static_cast<int32_t>(0x80010106u))
                throw;
            // The GUI thread already owns an STA apartment; do not uninitialize it.
        }

        player = MediaPlayer();
        controls = player.SystemMediaTransportControls();
        player.CommandManager().IsEnabled(false);
        controls.IsEnabled(true);
        controls.IsPlayEnabled(true);
        controls.IsPauseEnabled(true);
        controls.IsStopEnabled(true);
        controls.IsPreviousEnabled(true);
        controls.IsNextEnabled(true);

        button_token = controls.ButtonPressed(button_pressed);
        button_registered = true;
        seek_token = controls.PlaybackPositionChangeRequested(seek_requested);
        seek_registered = true;

        hook_associate("windows smtc play", dispatch_play, nullptr);
        hook_associate("windows smtc pause", dispatch_pause, nullptr);
        hook_associate("windows smtc stop", dispatch_stop, nullptr);
        hook_associate("windows smtc seek", dispatch_seek, nullptr);
        hook_associate("windows smtc previous", dispatch_previous, nullptr);
        hook_associate("windows smtc next", dispatch_next, nullptr);

        for (auto name : playback_hooks)
            hook_associate(name, playback_changed, nullptr);
        hook_associate("art ready", artwork_changed, nullptr);
        hook_associate("playback ready", artwork_changed, nullptr);
        timer_add(TimerRate::Hz1, update_metadata, nullptr);
        started = true;
        update_metadata(nullptr);
    }
    catch (...)
    {
        log_failure("initialization");
        windows_smtc_cleanup();
    }
}

void windows_smtc_cleanup()
{
    started = false;
    for (auto name : playback_hooks)
        hook_dissociate(name, playback_changed);
    hook_dissociate("art ready", artwork_changed);
    hook_dissociate("playback ready", artwork_changed);
    timer_remove(TimerRate::Hz1, update_metadata, nullptr);
    hook_dissociate("windows smtc play", dispatch_play);
    hook_dissociate("windows smtc pause", dispatch_pause);
    hook_dissociate("windows smtc stop", dispatch_stop);
    hook_dissociate("windows smtc seek", dispatch_seek);
    hook_dissociate("windows smtc previous", dispatch_previous);
    hook_dissociate("windows smtc next", dispatch_next);

    try { if (button_registered) controls.ButtonPressed(button_token); } catch (...) {}
    try { if (seek_registered) controls.PlaybackPositionChangeRequested(seek_token); } catch (...) {}
    try { if (controls) controls.IsEnabled(false); } catch (...) {}
    try { if (player) player.Close(); } catch (...) {}
    for (auto name : {"windows smtc play", "windows smtc pause", "windows smtc stop",
                      "windows smtc previous", "windows smtc next", "windows smtc seek"})
        event_queue_cancel(name);
    current_art = AudArtPtr();
    controls = nullptr;
    player = nullptr;
    button_registered = seek_registered = metadata_valid = false;
    artwork_dirty = true;
    if (apartment)
    {
        uninit_apartment();
        apartment = false;
    }
}

#endif // HAVE_WINDOWS_SMTC
