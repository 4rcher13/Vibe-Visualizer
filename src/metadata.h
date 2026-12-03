#ifndef METADATA_H
#define METADATA_H

#include <stdint.h>

#define SHM_NAME "VibeVisualizerMetadata"
#define SHM_SIZE 65536

// Keep the original cover at a high-enough resolution and fit it to the
// terminal at render time.  A terminal character is roughly twice as tall as
// it is wide, so an 80x80 source becomes an 80x40 character cover.
#define ART_SOURCE_WIDTH 80
#define ART_SOURCE_HEIGHT 80

#define VIBE_MAGIC 0x56494245 // 'VIBE'

#pragma pack(push, 1)
typedef struct {
    uint32_t magic;      // VIBE_MAGIC
    uint32_t version;    // 4
    uint32_t sequence;   // Increments on each update
    char title[128];
    char artist[128];
    int32_t has_art;
    uint8_t art_pixels[ART_SOURCE_HEIGHT][ART_SOURCE_WIDTH][3]; // RGB cover pixels
    char album[128];
    int32_t playback_status; // 0 = IDLE, 1 = PLAYING, 2 = PAUSED
} SharedPayload;
#pragma pack(pop)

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

// Lee los metadatos completos (título, artista y líneas de carátula en ASCII/ANSI)
// Retorna 1 si es exitoso, 0 si no
int read_shared_metadata_full(MediaInfo *info);

// Mantiene compatibilidad con la firma previa
int read_shared_metadata(char *title, char *artist, int max_len);

#endif // METADATA_H
