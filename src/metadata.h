#ifndef METADATA_H
#define METADATA_H

#include <stdint.h>

// Keep the original cover at a high-enough resolution and fit it to the
// terminal at render time.  A terminal character is roughly twice as tall as
// it is wide, so an 80x80 source becomes an 80x40 character cover.
#define ART_SOURCE_WIDTH 80
#define ART_SOURCE_HEIGHT 80

typedef enum {
    MEDIA_STATUS_IDLE = 0,
    MEDIA_STATUS_PLAYING = 1,
    MEDIA_STATUS_PAUSED = 2
} MediaStatus;

typedef struct {
    char title[128];
    char artist[128];
    char album[128];
    int has_art;
    int playback_status;
    uint32_t sequence;
    uint8_t art_pixels[ART_SOURCE_HEIGHT][ART_SOURCE_WIDTH][3];
} MediaInfo;

// Inicializa el módulo nativo de metadatos (media_helper.dll)
// Retorna 1 si es exitoso, 0 si no
int init_metadata(void);

// Detiene el watcher de metadatos y descarga la DLL
void shutdown_metadata(void);

// Lee los metadatos completos (título, artista, álbum y carátula RGB 80x80)
// Retorna 1 si es exitoso, 0 si no
int read_shared_metadata_full(MediaInfo *info);

// Mantiene compatibilidad con la firma previa
int read_shared_metadata(char *title, char *artist, int max_len);

#endif // METADATA_H
