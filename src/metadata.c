#include "metadata.h"
#include <windows.h>
#include <string.h>

int read_shared_metadata_full(MediaInfo *info) {
    if (!info) return 0;

    HANDLE hMapFile = OpenFileMappingA(FILE_MAP_READ, FALSE, SHM_NAME);
    if (hMapFile == NULL) {
        return 0;
    }

    char *pBuf = (char *)MapViewOfFile(hMapFile, FILE_MAP_READ, 0, 0, SHM_SIZE);
    if (pBuf == NULL) {
        CloseHandle(hMapFile);
        return 0;
    }

    SharedPayload *payload = (SharedPayload *)pBuf;

    // Verificar si contiene el encabezado estructurado de Vibe-Visualizer
    if (payload->magic == VIBE_MAGIC) {
        strncpy(info->title, payload->title, sizeof(info->title) - 1);
        info->title[sizeof(info->title) - 1] = '\0';

        strncpy(info->artist, payload->artist, sizeof(info->artist) - 1);
        info->artist[sizeof(info->artist) - 1] = '\0';

        info->has_art = payload->has_art ? 1 : 0;
        info->sequence = payload->sequence;
        if (payload->version >= 4) {
            strncpy(info->album, payload->album, sizeof(info->album) - 1);
            info->album[sizeof(info->album) - 1] = '\0';
            info->playback_status = payload->playback_status;
        } else {
            info->album[0] = '\0';
            info->playback_status = MEDIA_STATUS_IDLE;
        }
        if (info->has_art) {
            memcpy(info->art_pixels, payload->art_pixels, sizeof(info->art_pixels));
        } else {
            memset(info->art_pixels, 0, sizeof(info->art_pixels));
        }
    } else {
        // Fallback para formato de texto plano heredado: Title\nArtist\0
        int i = 0;
        int j = 0;

        while (pBuf[i] != '\n' && pBuf[i] != '\0' && i < SHM_SIZE - 1 && j < (int)sizeof(info->title) - 1) {
            info->title[j++] = pBuf[i++];
        }
        info->title[j] = '\0';

        if (pBuf[i] == '\n') i++;

        j = 0;
        while (pBuf[i] != '\0' && i < SHM_SIZE - 1 && j < (int)sizeof(info->artist) - 1) {
            info->artist[j++] = pBuf[i++];
        }
        info->artist[j] = '\0';

        info->has_art = 0;
        info->sequence = 0;
        info->album[0] = '\0';
        info->playback_status = MEDIA_STATUS_IDLE;
        memset(info->art_pixels, 0, sizeof(info->art_pixels));
    }

    UnmapViewOfFile(pBuf);
    CloseHandle(hMapFile);
    return 1;
}

int read_shared_metadata(char *title, char *artist, int max_len) {
    MediaInfo info;
    memset(&info, 0, sizeof(info));

    if (!read_shared_metadata_full(&info)) {
        return 0;
    }

    if (title && max_len > 0) {
        strncpy(title, info.title, max_len - 1);
        title[max_len - 1] = '\0';
    }
    if (artist && max_len > 0) {
        strncpy(artist, info.artist, max_len - 1);
        artist[max_len - 1] = '\0';
    }

    return 1;
}
