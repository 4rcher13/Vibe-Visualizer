#include <windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Graphics.Imaging.h>

#include <cstring>

#include "metadata.h"

#pragma comment(lib, "windowsapp.lib")

using namespace winrt;
using namespace Windows::Media::Control;
using namespace Windows::Storage::Streams;
using namespace Windows::Graphics::Imaging;

static CRITICAL_SECTION g_cs;
static MediaInfo g_media;
static HANDLE g_thread = NULL;
static HANDLE g_stopEvent = NULL;
static HANDLE g_updateEvent = NULL;
static volatile LONG g_initialized = 0;
static volatile LONG g_sessionDirty = 0;

static void hstring_to_utf8(hstring const& src, char* dst, int dstSize) {
    if (!dst || dstSize <= 0) return;
    dst[0] = '\0';
    if (src.empty()) return;

    int written = WideCharToMultiByte(
        CP_UTF8, 0,
        src.c_str(), (int)src.size(),
        dst, dstSize - 1,
        NULL, NULL
    );
    if (written <= 0) {
        dst[0] = '\0';
        return;
    }
    dst[written] = '\0';

    // Trim trailing whitespace
    while (written > 0 && (dst[written - 1] == ' ' || dst[written - 1] == '\t' ||
                           dst[written - 1] == '\r' || dst[written - 1] == '\n')) {
        dst[--written] = '\0';
    }

    // Trim leading whitespace
    int start = 0;
    while (dst[start] == ' ' || dst[start] == '\t' ||
           dst[start] == '\r' || dst[start] == '\n') {
        start++;
    }
    if (start > 0) {
        memmove(dst, dst + start, (size_t)(written - start + 1));
    }
}

static bool extract_art_pixels(IRandomAccessStreamReference const& thumbRef,
                               uint8_t art_pixels[ART_SOURCE_HEIGHT][ART_SOURCE_WIDTH][3]) {
    try {
        if (!thumbRef) return false;

        auto stream = thumbRef.OpenReadAsync().get();
        if (!stream || stream.Size() == 0) return false;

        auto decoder = BitmapDecoder::CreateAsync(stream).get();

        BitmapTransform transform;
        transform.ScaledWidth(ART_SOURCE_WIDTH);
        transform.ScaledHeight(ART_SOURCE_HEIGHT);
        transform.InterpolationMode(BitmapInterpolationMode::Linear);

        auto pixelData = decoder.GetPixelDataAsync(
            BitmapPixelFormat::Rgba8,
            BitmapAlphaMode::Straight,
            transform,
            ExifOrientationMode::RespectExifOrientation,
            ColorManagementMode::DoNotColorManage
        ).get();

        auto pixels = pixelData.DetachPixelData();
        if (pixels.size() < (uint32_t)(ART_SOURCE_WIDTH * ART_SOURCE_HEIGHT * 4)) {
            return false;
        }

        for (int y = 0; y < ART_SOURCE_HEIGHT; y++) {
            for (int x = 0; x < ART_SOURCE_WIDTH; x++) {
                uint32_t idx = (uint32_t)((y * ART_SOURCE_WIDTH + x) * 4);
                art_pixels[y][x][0] = pixels[idx + 0];
                art_pixels[y][x][1] = pixels[idx + 1];
                art_pixels[y][x][2] = pixels[idx + 2];
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

static void detach_session(GlobalSystemMediaTransportControlsSession& session,
                           event_token& mediaToken,
                           event_token& playbackToken) {
    if (!session) return;
    try {
        if (mediaToken.value != 0) {
            session.MediaPropertiesChanged(mediaToken);
            mediaToken.value = 0;
        }
    } catch (...) {}
    try {
        if (playbackToken.value != 0) {
            session.PlaybackInfoChanged(playbackToken);
            playbackToken.value = 0;
        }
    } catch (...) {}
    session = nullptr;
}

static void attach_session(GlobalSystemMediaTransportControlsSessionManager const& manager,
                           GlobalSystemMediaTransportControlsSession& session,
                           event_token& mediaToken,
                           event_token& playbackToken) {
    detach_session(session, mediaToken, playbackToken);
    if (!manager) return;

    try {
        session = manager.GetCurrentSession();
        if (session) {
            mediaToken = session.MediaPropertiesChanged([](auto&&, auto&&) {
                if (g_updateEvent) SetEvent(g_updateEvent);
            });
            playbackToken = session.PlaybackInfoChanged([](auto&&, auto&&) {
                if (g_updateEvent) SetEvent(g_updateEvent);
            });
        }
    } catch (...) {
        session = nullptr;
    }
}

static void refresh_media(GlobalSystemMediaTransportControlsSession const& session,
                          MediaInfo& lastState) {
    char title[128] = {0};
    char artist[128] = {0};
    char album[128] = {0};
    int playbackStatus = MEDIA_STATUS_IDLE;
    bool hasProps = false;
    IRandomAccessStreamReference thumbRef = nullptr;

    if (session) {
        try {
            auto pbInfo = session.GetPlaybackInfo();
            if (pbInfo) {
                auto status = pbInfo.PlaybackStatus();
                if (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing) {
                    playbackStatus = MEDIA_STATUS_PLAYING;
                } else if (status == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused) {
                    playbackStatus = MEDIA_STATUS_PAUSED;
                }
            }
        } catch (...) {}

        try {
            auto props = session.TryGetMediaPropertiesAsync().get();
            if (props) {
                hstring_to_utf8(props.Title(), title, sizeof(title));
                hstring_to_utf8(props.Artist(), artist, sizeof(artist));
                hstring_to_utf8(props.AlbumTitle(), album, sizeof(album));
                thumbRef = props.Thumbnail();
                hasProps = true;
            }
        } catch (...) {}
    }

    if (!hasProps) {
        if (lastState.title[0] != '\0' || lastState.artist[0] != '\0' ||
            lastState.album[0] != '\0' || lastState.playback_status != MEDIA_STATUS_IDLE) {
            uint32_t nextSeq = lastState.sequence + 1;
            memset(&lastState, 0, sizeof(lastState));
            lastState.sequence = nextSeq;
            lastState.playback_status = MEDIA_STATUS_IDLE;

            EnterCriticalSection(&g_cs);
            g_media = lastState;
            LeaveCriticalSection(&g_cs);
        }
        return;
    }

    bool trackChanged = (strcmp(title, lastState.title) != 0 ||
                         strcmp(artist, lastState.artist) != 0 ||
                         strcmp(album, lastState.album) != 0);
    bool statusChanged = (playbackStatus != lastState.playback_status);

    if (trackChanged || statusChanged) {
        lastState.sequence++;
        lastState.playback_status = playbackStatus;

        if (trackChanged) {
            memcpy(lastState.title, title, sizeof(lastState.title));
            memcpy(lastState.artist, artist, sizeof(lastState.artist));
            memcpy(lastState.album, album, sizeof(lastState.album));

            if (thumbRef && extract_art_pixels(thumbRef, lastState.art_pixels)) {
                lastState.has_art = 1;
            } else {
                lastState.has_art = 0;
                memset(lastState.art_pixels, 0, sizeof(lastState.art_pixels));
            }
        }

        EnterCriticalSection(&g_cs);
        g_media = lastState;
        LeaveCriticalSection(&g_cs);
    }
}

static DWORD WINAPI WatcherThreadProc(LPVOID) {
    try {
        init_apartment(apartment_type::multi_threaded);

        auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        GlobalSystemMediaTransportControlsSession session{nullptr};
        event_token sessionToken{};
        event_token mediaToken{};
        event_token playbackToken{};

        MediaInfo lastState;
        memset(&lastState, 0, sizeof(lastState));

        if (manager) {
            sessionToken = manager.CurrentSessionChanged([](auto&&, auto&&) {
                InterlockedExchange(&g_sessionDirty, 1);
                if (g_updateEvent) SetEvent(g_updateEvent);
            });
            attach_session(manager, session, mediaToken, playbackToken);
            refresh_media(session, lastState);
        }

        HANDLE handles[2] = { g_stopEvent, g_updateEvent };
        while (true) {
            DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }
            if (waitRes == WAIT_OBJECT_0 + 1) {
                if (InterlockedExchange(&g_sessionDirty, 0) != 0) {
                    attach_session(manager, session, mediaToken, playbackToken);
                }
                refresh_media(session, lastState);
            } else {
                break;
            }
        }

        detach_session(session, mediaToken, playbackToken);
        if (manager && sessionToken.value != 0) {
            try { manager.CurrentSessionChanged(sessionToken); } catch (...) {}
        }
    } catch (...) {
        // Ignore fatal WinRT initialization errors cleanly
    }

    uninit_apartment();
    return 0;
}

extern "C" {

__declspec(dllexport) int media_init(void) {
    if (InterlockedCompareExchange(&g_initialized, 1, 0) != 0) {
        return 1;
    }

    InitializeCriticalSection(&g_cs);
    memset(&g_media, 0, sizeof(g_media));
    g_media.playback_status = MEDIA_STATUS_IDLE;

    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_updateEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_stopEvent || !g_updateEvent) {
        if (g_stopEvent) { CloseHandle(g_stopEvent); g_stopEvent = NULL; }
        if (g_updateEvent) { CloseHandle(g_updateEvent); g_updateEvent = NULL; }
        DeleteCriticalSection(&g_cs);
        InterlockedExchange(&g_initialized, 0);
        return 0;
    }

    g_thread = CreateThread(NULL, 0, WatcherThreadProc, NULL, 0, NULL);
    if (!g_thread) {
        CloseHandle(g_stopEvent); g_stopEvent = NULL;
        CloseHandle(g_updateEvent); g_updateEvent = NULL;
        DeleteCriticalSection(&g_cs);
        InterlockedExchange(&g_initialized, 0);
        return 0;
    }

    return 1;
}

__declspec(dllexport) int media_read(MediaInfo* out) {
    if (!out || !g_initialized) return 0;

    EnterCriticalSection(&g_cs);
    *out = g_media;
    LeaveCriticalSection(&g_cs);
    return 1;
}

__declspec(dllexport) void media_shutdown(void) {
    if (InterlockedCompareExchange(&g_initialized, 0, 1) != 1) {
        return;
    }

    if (g_stopEvent) {
        SetEvent(g_stopEvent);
    }
    if (g_thread) {
        WaitForSingleObject(g_thread, 2000);
        CloseHandle(g_thread);
        g_thread = NULL;
    }
    if (g_stopEvent) {
        CloseHandle(g_stopEvent);
        g_stopEvent = NULL;
    }
    if (g_updateEvent) {
        CloseHandle(g_updateEvent);
        g_updateEvent = NULL;
    }
    DeleteCriticalSection(&g_cs);
}

} // extern "C"
