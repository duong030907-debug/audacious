/*
 * Windows System Media Transport Controls integration.
 *
 * This module is intentionally isolated from the rest of Audacious and is
 * compiled when the Windows C++/WinRT capability probe succeeds.
 */

#include "windows-smtc.h"

#ifdef HAVE_WINDOWS_SMTC

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Security.Cryptography.h>
#include <atomic>
#include <mutex>
#include <cstring>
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
std::string last_title, last_artist, last_album, last_file, last_album_artist, last_genre;
int last_track = 0;
bool settings_enabled = true;
bool artwork_dirty = true;
RandomAccessStreamReference current_thumbnail{nullptr};
unsigned long long artwork_generation = 0;
std::atomic<bool> accept_commands{false};
std::mutex callback_mutex;
struct ArtworkResult
{
    unsigned long long generation;
    RandomAccessStreamReference thumbnail{nullptr};
};
const char * const playback_hooks[] = {"playback begin", "playback ready", "playback stop", "playback pause", "playback unpause", "playback seek", "title change", "tuple change"};

void log_failure(const char * operation)
{
    try { throw; }
    catch (const hresult_error & e) { AUDWARN("SMTC %s: 0x%08x %s\n", operation, static_cast<unsigned>(e.code().value), to_string(e.message()).c_str()); }
    catch (...) { AUDWARN("SMTC %s failed\n", operation); }
}
bool metadata_valid = false;
int last_timeline_length = -1;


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
    if (started && settings_enabled && aud_drct_get_playing() && aud_drct_get_ready() && length > 0)
    {
        int position = std::clamp(*static_cast<int *>(data), 0, length);
        AUDDBG("SMTC seek requested: %d ms\n", position);
        aud_drct_seek(position);
    }
}

void seek_requested(SystemMediaTransportControls const &,
                    PlaybackPositionChangeRequestedEventArgs const & args)
{
    std::lock_guard<std::mutex> lock(callback_mutex);
    if (!accept_commands.load()) return;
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
    std::lock_guard<std::mutex> lock(callback_mutex);
    if (!accept_commands.load()) return;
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

void artwork_received(void * data, void *)
{
    auto result = static_cast<ArtworkResult *>(data);
    if (!started || !settings_enabled || result->generation != artwork_generation) return;
    try
    {
        auto updater = controls.DisplayUpdater();
        updater.Thumbnail(result->thumbnail);
        updater.Update();
        current_thumbnail = result->thumbnail;
        AUDDBG("SMTC artwork published\n");
    }
    catch (...) { log_failure("artwork publication"); }
}

// The memory stream owns a copy of the image, independent of Audacious's cache.
// Use a C++17 completion handler rather than blocking the GUI COM apartment.
void publish_artwork(Windows::Storage::Streams::IBuffer bytes,
                     unsigned long long generation)
{
    try
    {
        InMemoryRandomAccessStream stream;
        auto operation = stream.WriteAsync(bytes);
        operation.Completed([stream, generation](auto const & result,
                                                  Windows::Foundation::AsyncStatus status)
        {
            try
            {
                if (status != Windows::Foundation::AsyncStatus::Completed)
                {
                    result.GetResults(); // report the underlying error
                    return;
                }
                result.GetResults();
                stream.Seek(0);
                auto thumbnail = RandomAccessStreamReference::CreateFromStream(stream);
                std::lock_guard<std::mutex> lock(callback_mutex);
                if (accept_commands.load())
                    event_queue("windows smtc artwork", new ArtworkResult{generation, thumbnail},
                                [](void * p) { delete static_cast<ArtworkResult *>(p); });
            }
            catch (...) { log_failure("artwork stream completion"); }
        });
    }
    catch (...) { log_failure("artwork stream"); }
}

void update_metadata(void *)
{
    if (!started)
        return;

    bool enabled = aud_get_bool("windows_smtc_enabled");
    if (enabled != settings_enabled)
    {
        settings_enabled = enabled;
        { std::lock_guard<std::mutex> lock(callback_mutex); accept_commands.store(enabled); }
        ++artwork_generation;
        metadata_valid = false;
        last_timeline_length = -1;
        artwork_dirty = true;
    }
    if (!enabled)
    {
        try { controls.IsEnabled(false); } catch (...) { log_failure("disable"); }
        return;
    }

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
        const bool ready = aud_drct_get_playing() && aud_drct_get_ready();
        const int length = ready ? std::max(0, aud_drct_get_length()) : 0;
        const int position = length > 0 ? std::clamp(aud_drct_get_time(), 0, length) : 0;

        SystemMediaTransportControlsTimelineProperties timeline;
        timeline.StartTime(std::chrono::milliseconds(0));
        timeline.MinSeekTime(std::chrono::milliseconds(0));
        timeline.EndTime(std::chrono::milliseconds(length));
        timeline.MaxSeekTime(std::chrono::milliseconds(length));
        timeline.Position(std::chrono::milliseconds(position));
        controls.UpdateTimelineProperties(timeline);
        if (last_timeline_length != length)
        {
            AUDINFO("SMTC timeline published: position=%d ms, duration=%d ms\\n", position, length);
            last_timeline_length = length;
        }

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
    auto album_artist = tuple.get_str(Tuple::AlbumArtist);
    auto genre = tuple.get_str(Tuple::Genre);
    std::string aa = playing && album_artist ? (const char *)album_artist : "";
    std::string g = playing && genre ? (const char *)genre : "";
    int track = playing ? std::max(0, tuple.get_int(Tuple::Track)) : 0;
    auto filename = playing ? aud_drct_get_filename() : String();
    std::string f = filename ? (const char *)filename : "";
    if (!metadata_valid || f != last_file || artwork_dirty || t != last_title || a != last_artist || b != last_album || aa != last_album_artist || g != last_genre || track != last_track)
    {
        auto updater = controls.DisplayUpdater();
        updater.Type(MediaPlaybackType::Music);
        auto music = updater.MusicProperties();
        music.Title(to_hstring(t));
        music.Artist(to_hstring(a));
        music.AlbumTitle(to_hstring(b));
        music.AlbumArtist(to_hstring(aa));
        music.TrackNumber(static_cast<uint32_t>(track));
        music.Genres().Clear();
        if (!g.empty()) music.Genres().Append(to_hstring(g));
        if (f != last_file || artwork_dirty || !metadata_valid)
        {
            ++artwork_generation;
            updater.Thumbnail(nullptr);
            current_thumbnail = nullptr;
            if (filename && aud_drct_get_ready())
            {
                auto art = aud_art_request(filename, AUD_ART_DATA);
                auto data = art.data();
                if (data && data->len())
                {
                    auto first = reinterpret_cast<const uint8_t *>(data->begin());
                    auto bytes = Windows::Security::Cryptography::CryptographicBuffer::CreateFromByteArray(
                        array_view<const uint8_t>(first, first + data->len()));
                    publish_artwork(bytes, artwork_generation);
                }
                else AUDDBG("SMTC: no album art available for current track\n");
            }
        }
        updater.Update();
        last_file = f;
        artwork_dirty = false;
        last_title = t;
        last_artist = a;
        last_album = b;
        last_album_artist = aa;
        last_genre = g;
        last_track = track;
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

void artwork_changed(void * data, void *)
{
    auto filename = aud_drct_get_filename();
    if (data && (!filename || std::strcmp(static_cast<const char *>(data), static_cast<const char *>(filename)))) return;
    artwork_dirty = true;
    update_metadata(nullptr);
}
void playback_artwork_ready(void *, void *)
{
    artwork_changed(nullptr, nullptr);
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
        hook_associate("playback ready", playback_artwork_ready, nullptr);
        hook_associate("windows smtc artwork", artwork_received, nullptr);
        timer_add(TimerRate::Hz1, update_metadata, nullptr);
        AUDINFO("SMTC initialized (enabled=%d)\n", aud_get_bool("windows_smtc_enabled"));
        started = true;
        settings_enabled = aud_get_bool("windows_smtc_enabled");
        accept_commands.store(settings_enabled);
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
    {
        std::lock_guard<std::mutex> lock(callback_mutex);
        accept_commands.store(false);
    }
    ++artwork_generation;
    started = false;
    hook_dissociate("windows smtc artwork", artwork_received);
    event_queue_cancel("windows smtc artwork");
    for (auto name : playback_hooks)
        hook_dissociate(name, playback_changed);
    hook_dissociate("art ready", artwork_changed);
    hook_dissociate("playback ready", playback_artwork_ready);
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
    current_thumbnail = nullptr;
    controls = nullptr;
    player = nullptr;
    button_registered = seek_registered = metadata_valid = false;
    artwork_dirty = true;
    last_timeline_length = -1;
    if (apartment)
    {
        uninit_apartment();
        apartment = false;
    }
}

#endif // HAVE_WINDOWS_SMTC
