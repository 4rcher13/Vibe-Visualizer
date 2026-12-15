#include "metadata.h"
#include <windows.h>
#include <string.h>

typedef int (*media_init_fn)(void);
typedef int (*media_read_fn)(MediaInfo *out);
typedef void (*media_shutdown_fn)(void);

static HMODULE g_hMediaDll = NULL;
static media_init_fn g_mediaInit = NULL;
static media_read_fn g_mediaRead = NULL;
static media_shutdown_fn g_mediaShutdown = NULL;

int init_metadata(void) {
    if (g_hMediaDll != NULL) {
        return 1;
    }

    g_hMediaDll = LoadLibraryA("media_helper.dll");
    if (g_hMediaDll == NULL) {
        return 0;
    }

    g_mediaInit = (media_init_fn)(void *)GetProcAddress(g_hMediaDll, "media_init");
    g_mediaRead = (media_read_fn)(void *)GetProcAddress(g_hMediaDll, "media_read");
    g_mediaShutdown = (media_shutdown_fn)(void *)GetProcAddress(g_hMediaDll, "media_shutdown");

    if (!g_mediaInit || !g_mediaRead || !g_mediaShutdown || !g_mediaInit()) {
        FreeLibrary(g_hMediaDll);
        g_hMediaDll = NULL;
        g_mediaInit = NULL;
        g_mediaRead = NULL;
        g_mediaShutdown = NULL;
        return 0;
    }

    return 1;
}

void shutdown_metadata(void) {
    if (g_hMediaDll != NULL) {
        if (g_mediaShutdown) {
            g_mediaShutdown();
        }
        FreeLibrary(g_hMediaDll);
        g_hMediaDll = NULL;
        g_mediaInit = NULL;
        g_mediaRead = NULL;
        g_mediaShutdown = NULL;
    }
}

int read_shared_metadata_full(MediaInfo *info) {
    if (!info || !g_mediaRead) {
        return 0;
    }
    return g_mediaRead(info);
}

int read_shared_metadata(char *title, char *artist, int max_len) {
    MediaInfo info;
    memset(&info, 0, sizeof(info));

    if (!read_shared_metadata_full(&info)) {
        return 0;
    }

    if (title && max_len > 0) {
        strncpy(title, info.title, (size_t)(max_len - 1));
        title[max_len - 1] = '\0';
    }
    if (artist && max_len > 0) {
        strncpy(artist, info.artist, (size_t)(max_len - 1));
        artist[max_len - 1] = '\0';
    }

    return 1;
}
