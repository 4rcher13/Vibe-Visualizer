#include <windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Graphics.Imaging.h>

#include <iostream>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include <cstring>

#include "metadata.h"

#pragma comment(lib, "windowsapp.lib")

using namespace winrt;
using namespace Windows::Media::Control;
using namespace Windows::Storage::Streams;
using namespace Windows::Graphics::Imaging;

// Extract the cover once at a high source resolution.  The renderer chooses
// the final character grid from the current terminal dimensions.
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
        if (pixels.size() < (size_t)(ART_SOURCE_WIDTH * ART_SOURCE_HEIGHT * 4)) {
            return false;
        }

        for (int y = 0; y < ART_SOURCE_HEIGHT; y++) {
            for (int x = 0; x < ART_SOURCE_WIDTH; x++) {
                size_t idx = (y * ART_SOURCE_WIDTH + x) * 4;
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

// Escribe la estructura SharedPayload en la memoria compartida
static void write_shared_payload(char* pBuf, const SharedPayload& payload) {
    if (!pBuf) return;
    memcpy(pBuf, &payload, sizeof(SharedPayload));
}

int main(int argc, char* argv[]) {
    // Si se pasa el PID del visualizador padre, vigilar su ciclo de vida
    DWORD parentPid = 0;
    if (argc > 1) {
        try {
            parentPid = (DWORD)std::stoul(argv[1]);
        } catch (...) {
            parentPid = 0;
        }
    }

    HANDLE hParent = NULL;
    if (parentPid != 0) {
        hParent = OpenProcess(SYNCHRONIZE, FALSE, parentPid);
    }

    // Crear o abrir la memoria compartida con el nuevo tamaño de 64 KB
    HANDLE hMapFile = CreateFileMappingA(
        INVALID_HANDLE_VALUE,
        NULL,
        PAGE_READWRITE,
        0,
        SHM_SIZE,
        SHM_NAME
    );

    if (hMapFile == NULL) {
        if (hParent) CloseHandle(hParent);
        return 1;
    }

    char* pBuf = (char*)MapViewOfFile(hMapFile, FILE_MAP_ALL_ACCESS, 0, 0, SHM_SIZE);
    if (pBuf == NULL) {
        CloseHandle(hMapFile);
        if (hParent) CloseHandle(hParent);
        return 1;
    }

    // Inicializar memoria compartida con datos limpios
    SharedPayload currentPayload;
    memset(&currentPayload, 0, sizeof(currentPayload));
    currentPayload.magic = VIBE_MAGIC;
    currentPayload.version = 4;
    currentPayload.sequence = 0;
    currentPayload.has_art = 0;
    currentPayload.playback_status = MEDIA_STATUS_IDLE;
    write_shared_payload(pBuf, currentPayload);

    try {
        init_apartment(apartment_type::multi_threaded);
        auto manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();

        std::string lastTitle = "";
        std::string lastArtist = "";
        std::string lastAlbum = "";
        int32_t lastStatus = -1;

        while (true) {
            // Si el proceso padre terminó, salir inmediatamente para evitar procesos huérfanos
            if (hParent != NULL) {
                DWORD waitRes = WaitForSingleObject(hParent, 0);
                if (waitRes == WAIT_OBJECT_0) {
                    break;
                }
            }

            try {
                if (manager) {
                    auto session = manager.GetCurrentSession();
                    if (session) {
                        int32_t playbackStatus = MEDIA_STATUS_IDLE;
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

                        auto props = session.TryGetMediaPropertiesAsync().get();
                        if (props) {
                            std::string title = to_string(props.Title());
                            std::string artist = to_string(props.Artist());
                            std::string album = to_string(props.AlbumTitle());

                            bool trackChanged = (title != lastTitle || artist != lastArtist || album != lastAlbum);
                            bool statusChanged = (playbackStatus != lastStatus);

                            if (trackChanged || statusChanged) {
                                lastTitle = title;
                                lastArtist = artist;
                                lastAlbum = album;
                                lastStatus = playbackStatus;

                                currentPayload.magic = VIBE_MAGIC;
                                currentPayload.version = 4;
                                currentPayload.sequence++;
                                currentPayload.playback_status = playbackStatus;

                                if (trackChanged) {
                                    memset(currentPayload.title, 0, sizeof(currentPayload.title));
                                    memset(currentPayload.artist, 0, sizeof(currentPayload.artist));
                                    memset(currentPayload.album, 0, sizeof(currentPayload.album));

                                    strncpy(currentPayload.title, title.c_str(), sizeof(currentPayload.title) - 1);
                                    strncpy(currentPayload.artist, artist.c_str(), sizeof(currentPayload.artist) - 1);
                                    strncpy(currentPayload.album, album.c_str(), sizeof(currentPayload.album) - 1);

                                    // Intentar extraer la carátula mediante WinRT solo al cambiar de pista
                                    auto thumbRef = props.Thumbnail();
                                    if (thumbRef && extract_art_pixels(thumbRef, currentPayload.art_pixels)) {
                                        currentPayload.has_art = 1;
                                    } else {
                                        currentPayload.has_art = 0;
                                        memset(currentPayload.art_pixels, 0, sizeof(currentPayload.art_pixels));
                                    }
                                }

                                write_shared_payload(pBuf, currentPayload);
                            }
                        }
                    } else {
                        if (!lastTitle.empty() || !lastArtist.empty() || !lastAlbum.empty() || lastStatus != MEDIA_STATUS_IDLE) {
                            lastTitle = "";
                            lastArtist = "";
                            lastAlbum = "";
                            lastStatus = MEDIA_STATUS_IDLE;
                            memset(&currentPayload, 0, sizeof(currentPayload));
                            currentPayload.magic = VIBE_MAGIC;
                            currentPayload.version = 4;
                            currentPayload.sequence++;
                            currentPayload.has_art = 0;
                            currentPayload.playback_status = MEDIA_STATUS_IDLE;
                            write_shared_payload(pBuf, currentPayload);
                        }
                    }
                }
            } catch (...) {
                // Ignorar excepciones transitorias de WinRT / COM al pausar o cambiar de pista
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }

    } catch (...) {
        // En caso de error fatal de inicialización WinRT, limpiar y salir
    }

    if (pBuf) UnmapViewOfFile(pBuf);
    if (hMapFile) CloseHandle(hMapFile);
    if (hParent) CloseHandle(hParent);

    return 0;
}
