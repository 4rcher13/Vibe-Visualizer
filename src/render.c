#include "render.h"
#include <stdio.h>
#include <math.h>
#include <string.h>
#include <windows.h>

#define PI 3.14159265358979323846f

// Noise floor in dB below peak 0 dB level
#define NOISE_FLOOR_DB -36.0f

// Minimum and maximum allowed dynamic sensitivity multipliers
#define SENS_MIN 0.5f
#define SENS_MAX 30.0f

// UTF-8 representations of vertical sub-character block fills
static const char *BLOCKS[] = {
    " ",            // empty
    "\xE2\x96\x81", // 1/8
    "\xE2\x96\x82", // 2/8
    "\xE2\x96\x83", // 3/8
    "\xE2\x96\x84", // 4/8
    "\xE2\x96\x85", // 5/8
    "\xE2\x96\x86", // 6/8
    "\xE2\x96\x87", // 7/8
    "\xE2\x96\x88"  // full 8/8
};

static float clampf(float val, float min_val, float max_val) {
    if (val < min_val) return min_val;
    if (val > max_val) return max_val;
    return val;
}

static int clamp_int(int val, int min_val, int max_val) {
    if (val < min_val) return min_val;
    if (val > max_val) return max_val;
    return val;
}

void set_noise_reduction(RenderState *state, int noise_reduction) {
    state->noise_reduction = clamp_int(noise_reduction, 0, 100);
    float nr = (float)state->noise_reduction / 100.0f;

    // Weight for integral filter: 0.15 (nr=0, fast) to 0.90 (nr=100, ultra smooth)
    state->integral_weight = 0.15f + nr * 0.75f;

    // Gravity acceleration (height_units / sec^2): 180.0 (nr=0, rapid drop) to 20.0 (nr=100, floaty drop)
    state->gravity_accel = 180.0f - nr * 160.0f;
}

void init_render_state(RenderState *state, int noise_reduction, int debug_mode) {
    memset(state->bars, 0, sizeof(state->bars));
    memset(state->fall_velocity, 0, sizeof(state->fall_velocity));
    state->sens = 1.0f;
    state->debug_mode = debug_mode;
    state->last_width = 0;
    state->last_height = 0;
    state->last_media_sequence = UINT32_MAX;
    state->last_art_cols = 0;
    state->last_art_rows = 0;
    state->last_show_art = 0;
    state->initialized = 0;
    set_noise_reduction(state, noise_reduction);
    QueryPerformanceCounter(&state->last_counter);
}

static int append_text(char *buffer, int offset, int capacity, const char *text) {
    int written = snprintf(buffer + offset, (size_t)(capacity - offset), "%s", text);
    if (written < 0 || written >= capacity - offset) return capacity - 1;
    return offset + written;
}

static int append_spaces(char *buffer, int offset, int capacity, int count) {
    while (count-- > 0 && offset < capacity - 1) buffer[offset++] = ' ';
    buffer[offset] = '\0';
    return offset;
}

static int append_divider(char *buffer, int offset, int capacity, int margin, int width) {
    offset = append_spaces(buffer, offset, capacity, margin);
    offset = append_text(buffer, offset, capacity, "\033[38;2;46;54;66m");
    for (int i = 0; i < width && offset < capacity - 16; i++) {
        offset = append_text(buffer, offset, capacity, "\xE2\x94\x80"); // ─
    }
    offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");
    return offset;
}

// Helper to calculate active console width and height
static void get_console_size(int *width_out, int *height_out) {
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    HANDLE hConsole = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetConsoleScreenBufferInfo(hConsole, &csbi)) {
        int w = csbi.srWindow.Right - csbi.srWindow.Left + 1;
        int h = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
        if (w > 0 && h > 0) {
            *width_out = w;
            *height_out = h;
            return;
        }
    }
    HANDLE hConOut = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 NULL, OPEN_EXISTING, 0, NULL);
    if (hConOut != INVALID_HANDLE_VALUE) {
        if (GetConsoleScreenBufferInfo(hConOut, &csbi)) {
            int w = csbi.srWindow.Right - csbi.srWindow.Left + 1;
            int h = csbi.srWindow.Bottom - csbi.srWindow.Top + 1;
            CloseHandle(hConOut);
            if (w > 0 && h > 0) {
                *width_out = w;
                *height_out = h;
                return;
            }
        }
        CloseHandle(hConOut);
    }
    *width_out = 80;
    *height_out = 24;
}

// Calculate visual display width of UTF-8 strings in terminal cells
static int utf8_display_width(const char *s) {
    int width = 0;
    while (*s) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x80) {
            width += 1;
            s += 1;
        } else if ((c & 0xE0) == 0xC0) {
            width += 1;
            s += 2;
        } else if ((c & 0xF0) == 0xE0) {
            width += 1;
            s += 3;
        } else if ((c & 0xF8) == 0xF0) {
            width += 2;
            s += 4;
        } else {
            s++;
        }
    }
    return width;
}

// Truncate UTF-8 string to a maximum display cell width, appending "..." if truncated
static void truncate_to_display_width(const char *src, char *dest, int max_dest_bytes, int max_display_width) {
    int cur_width = 0;
    int s_idx = 0;
    int d_idx = 0;
    int total_width = utf8_display_width(src);

    if (total_width <= max_display_width) {
        strncpy(dest, src, (size_t)(max_dest_bytes - 1));
        dest[max_dest_bytes - 1] = '\0';
        return;
    }

    int target_width = max_display_width - 3;
    if (target_width < 1) target_width = 1;

    while (src[s_idx] && d_idx < max_dest_bytes - 5) {
        unsigned char c = (unsigned char)src[s_idx];
        int char_bytes = 1;
        int char_width = 1;

        if (c < 0x80) {
            char_bytes = 1;
            char_width = 1;
        } else if ((c & 0xE0) == 0xC0) {
            char_bytes = 2;
            char_width = 1;
        } else if ((c & 0xF0) == 0xE0) {
            char_bytes = 3;
            char_width = 1;
        } else if ((c & 0xF8) == 0xF0) {
            char_bytes = 4;
            char_width = 2;
        }

        if (cur_width + char_width > target_width) {
            break;
        }

        for (int b = 0; b < char_bytes && src[s_idx + b]; b++) {
            dest[d_idx++] = src[s_idx + b];
        }
        s_idx += char_bytes;
        cur_width += char_width;
    }

    dest[d_idx++] = '.';
    dest[d_idx++] = '.';
    dest[d_idx++] = '.';
    dest[d_idx] = '\0';
}

// Sample averaged RGB pixel from 80x80 cover art into target grid
static void sample_art_block(const MediaInfo *media, int gx, int gy, int grid_w, int grid_h,
                             int *r_out, int *g_out, int *b_out) {
    int sx0 = (gx * ART_SOURCE_WIDTH) / grid_w;
    int sx1 = ((gx + 1) * ART_SOURCE_WIDTH) / grid_w;
    int sy0 = (gy * ART_SOURCE_HEIGHT) / grid_h;
    int sy1 = ((gy + 1) * ART_SOURCE_HEIGHT) / grid_h;
    if (sx1 <= sx0) sx1 = sx0 + 1;
    if (sy1 <= sy0) sy1 = sy0 + 1;

    int count = 0, r = 0, g = 0, b = 0;
    for (int sy = sy0; sy < sy1; sy++) {
        for (int sx = sx0; sx < sx1; sx++) {
            const uint8_t *px = media->art_pixels[sy][sx];
            r += px[0];
            g += px[1];
            b += px[2];
            count++;
        }
    }
    *r_out = r / count;
    *g_out = g / count;
    *b_out = b / count;
}

// Render one row of the cover art (using Unicode half-blocks '▀' for 2:1 square aspect)
static int append_cover_row(char *buffer, int offset, int capacity, const MediaInfo *media,
                            int row_y, int art_cols, int art_rows) {
    int has_art = (media && media->has_art);
    if (has_art) {
        int pixel_h = art_rows * 2;
        int top_gy = row_y * 2;
        int bot_gy = row_y * 2 + 1;

        for (int x = 0; x < art_cols; x++) {
            int r1, g1, b1, r2, g2, b2;
            sample_art_block(media, x, top_gy, art_cols, pixel_h, &r1, &g1, &b1);
            sample_art_block(media, x, bot_gy, art_cols, pixel_h, &r2, &g2, &b2);

            int written = snprintf(buffer + offset, (size_t)(capacity - offset),
                                   "\033[38;2;%d;%d;%d;48;2;%d;%d;%dm\xE2\x96\x80",
                                   r1, g1, b1, r2, g2, b2);
            if (written < 0 || written >= capacity - offset) return capacity - 1;
            offset += written;
        }
        offset = append_text(buffer, offset, capacity, "\033[0m");
    } else {
        // Placeholder box with centered music note when no cover art is available
        int mid_row = art_rows / 2;
        int mid_col = art_cols / 2;
        offset = append_text(buffer, offset, capacity, "\033[38;2;155;232;181;48;2;26;32;40m");
        for (int x = 0; x < art_cols; x++) {
            if (row_y == mid_row && x == mid_col) {
                offset = append_text(buffer, offset, capacity, "\xE2\x99\xAA"); // ♪
            } else {
                if (offset < capacity - 1) {
                    buffer[offset++] = ' ';
                    buffer[offset] = '\0';
                }
            }
        }
        offset = append_text(buffer, offset, capacity, "\033[0m");
    }
    return offset;
}

// Render Section 1 (Header) and Section 2 (Music Information)
static int append_static_sections(char *buffer, int offset, int capacity,
                                  const MediaInfo *media, int margin, int content_width,
                                  int top_pad, int art_cols, int art_rows,
                                  int show_art_box, int debug_mode,
                                  int console_width, int console_height, float dt, float fps) {
    // Optional top padding
    for (int i = 0; i < top_pad; i++) {
        offset = append_text(buffer, offset, capacity, "\033[K\n");
    }

    // --- 1. HEADER ---
    // Left: VIBE VISUALIZER | Right: Status Pill (PLAYING / PAUSED / IDLE)
    const char *app_title = "VIBE VISUALIZER";
    int title_len = (int)strlen(app_title);

    int status = media ? media->playback_status : MEDIA_STATUS_IDLE;
    const char *badge_text = "   IDLE    ";
    const char *badge_ansi = "\033[1;38;2;195;205;215;48;2;42;50;62m";
    if (status == MEDIA_STATUS_PLAYING) {
        badge_text = "  PLAYING  ";
        badge_ansi = "\033[1;38;2;15;23;26;48;2;155;232;181m";
    } else if (status == MEDIA_STATUS_PAUSED) {
        badge_text = "  PAUSED   ";
        badge_ansi = "\033[1;38;2;15;23;26;48;2;240;196;105m";
    }
    int badge_len = (int)strlen(badge_text);

    offset = append_spaces(buffer, offset, capacity, margin);
    offset = append_text(buffer, offset, capacity, "\033[1;38;2;242;246;250m");
    offset = append_text(buffer, offset, capacity, app_title);
    offset = append_text(buffer, offset, capacity, "\033[0m");

    int gap_header = content_width - title_len - badge_len;
    if (gap_header >= 1) {
        offset = append_spaces(buffer, offset, capacity, gap_header);
        offset = append_text(buffer, offset, capacity, badge_ansi);
        offset = append_text(buffer, offset, capacity, badge_text);
        offset = append_text(buffer, offset, capacity, "\033[0m");
    }
    offset = append_text(buffer, offset, capacity, "\033[K\n");

    // Subtitle: Engine, Version, FPS
    char subtitle[160];
    if (debug_mode) {
        snprintf(subtitle, sizeof(subtitle),
                 "REAL-TIME AUDIO ENGINE \xC2\xB7 %s \xC2\xB7 %.1f FPS (%dx%d, dt=%.3fs)",
                 VIBE_APP_VERSION, fps, console_width, console_height, dt);
    } else {
        snprintf(subtitle, sizeof(subtitle),
                 "REAL-TIME AUDIO ENGINE \xC2\xB7 %s \xC2\xB7 60 FPS",
                 VIBE_APP_VERSION);
    }
    char truncated_sub[160];
    truncate_to_display_width(subtitle, truncated_sub, sizeof(truncated_sub), content_width);

    offset = append_spaces(buffer, offset, capacity, margin);
    offset = append_text(buffer, offset, capacity, "\033[38;2;130;142;156m");
    offset = append_text(buffer, offset, capacity, truncated_sub);
    offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");

    // Divider 1
    offset = append_divider(buffer, offset, capacity, margin, content_width);

    // --- 2. MUSIC INFORMATION ---
    const char *raw_title = (media && strlen(media->title) > 0) ? media->title : "Waiting for audio...";
    const char *raw_artist = (media && strlen(media->artist) > 0) ? media->artist : "No active media session";
    const char *raw_album = (media && strlen(media->album) > 0) ? media->album : "";

    int text_gap = show_art_box ? 3 : 0;
    int max_text_w = content_width - art_cols - text_gap;
    if (max_text_w < 8) max_text_w = 8;

    char disp_title[160], disp_artist[160], disp_album[160];
    truncate_to_display_width(raw_title, disp_title, sizeof(disp_title), max_text_w);
    truncate_to_display_width(raw_artist, disp_artist, sizeof(disp_artist), max_text_w);
    truncate_to_display_width(raw_album, disp_album, sizeof(disp_album), max_text_w);

    if (show_art_box) {
        // Place title, artist, album vertically centered alongside cover art
        int title_row = (art_rows >= 6) ? (art_rows / 2 - 1) : 0;
        int artist_row = title_row + 1;
        int album_row = artist_row + 1;
        if (art_rows >= 8) {
            title_row = 2;
            artist_row = 4;
            album_row = 5;
        }

        for (int y = 0; y < art_rows; y++) {
            offset = append_spaces(buffer, offset, capacity, margin);
            offset = append_cover_row(buffer, offset, capacity, media, y, art_cols, art_rows);

            if (y == title_row) {
                offset = append_spaces(buffer, offset, capacity, text_gap);
                offset = append_text(buffer, offset, capacity, "\033[1;38;2;242;246;250m");
                offset = append_text(buffer, offset, capacity, disp_title);
                offset = append_text(buffer, offset, capacity, "\033[0m");
            } else if (y == artist_row) {
                offset = append_spaces(buffer, offset, capacity, text_gap);
                offset = append_text(buffer, offset, capacity, "\033[38;2;168;178;190m");
                offset = append_text(buffer, offset, capacity, disp_artist);
                offset = append_text(buffer, offset, capacity, "\033[0m");
            } else if (y == album_row && strlen(disp_album) > 0) {
                offset = append_spaces(buffer, offset, capacity, text_gap);
                offset = append_text(buffer, offset, capacity, "\033[38;2;125;224;162m");
                offset = append_text(buffer, offset, capacity, disp_album);
                offset = append_text(buffer, offset, capacity, "\033[0m");
            }
            offset = append_text(buffer, offset, capacity, "\033[K\n");
        }
    } else {
        // Compact text-only metadata for very small terminals
        offset = append_spaces(buffer, offset, capacity, margin);
        offset = append_text(buffer, offset, capacity, "\033[1;38;2;242;246;250m");
        offset = append_text(buffer, offset, capacity, disp_title);
        offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");

        offset = append_spaces(buffer, offset, capacity, margin);
        offset = append_text(buffer, offset, capacity, "\033[38;2;168;178;190m");
        offset = append_text(buffer, offset, capacity, disp_artist);
        offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");

        if (strlen(disp_album) > 0) {
            offset = append_spaces(buffer, offset, capacity, margin);
            offset = append_text(buffer, offset, capacity, "\033[38;2;125;224;162m");
            offset = append_text(buffer, offset, capacity, disp_album);
            offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");
        }
    }

    // Divider 2
    offset = append_divider(buffer, offset, capacity, margin, content_width);

    // --- 3. SPECTRUM LABEL ---
    offset = append_spaces(buffer, offset, capacity, margin);
    offset = append_text(buffer, offset, capacity, "\033[38;2;130;142;156mFREQUENCY SPECTRUM\033[0m\033[K\n");
    offset = append_text(buffer, offset, capacity, "\033[K\n");

    return offset;
}

// Get bar color matching the mint-green / muted-teal palette
static void get_bar_color(int col, int *r_out, int *g_out, int *b_out) {
    if (col % 3 == 0) {
        // Bright Mint Green
        *r_out = 155; *g_out = 232; *b_out = 181;
    } else {
        // Muted Teal
        *r_out = 98; *g_out = 148; *b_out = 142;
    }
}

void render_frame(const Complex *fft_result, int fft_size, RenderState *state, const MediaInfo *media) {
    // 1. Precise dt timing calculation via QueryPerformanceCounter
    LARGE_INTEGER count, freq;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&count);

    float dt = (float)(count.QuadPart - state->last_counter.QuadPart) / (float)freq.QuadPart;
    state->last_counter = count;

    // Clamp dt to reasonable bounds (1ms to 100ms)
    dt = clampf(dt, 0.001f, 0.1f);
    float fps = 1.0f / dt;

    // Detect console size
    int console_width, console_height;
    get_console_size(&console_width, &console_height);

    int resized = !state->initialized || console_width != state->last_width || console_height != state->last_height;
    if (resized) {
        state->last_width = console_width;
        state->last_height = console_height;
    }

    // Layout geometry
    int margin = (console_width >= 60) ? 2 : 1;
    int content_width = console_width - margin * 2;
    if (content_width < 16) content_width = 16;

    int top_pad = (console_height >= 26) ? 1 : 0;

    // Choose square cover art size in terminal cells (2 cols = 1 row)
    int art_rows = 0;
    if (console_height >= 30) {
        art_rows = 8;
    } else if (console_height >= 24) {
        art_rows = 6;
    } else if (console_height >= 18) {
        art_rows = 4;
    }
    int art_cols = art_rows * 2;
    int show_art_box = (art_rows > 0 && content_width >= art_cols + 18);
    if (!show_art_box) {
        art_rows = 0;
        art_cols = 0;
    }

    int has_album_line = (media && strlen(media->album) > 0) ? 1 : 0;
    int music_rows = show_art_box ? art_rows : (2 + has_album_line);

    // Rows before the spectrum bars:
    // top_pad + header(2) + divider1(1) + music_rows + divider2(1) + label(1) + blank(1)
    int static_rows = top_pad + 2 + 1 + music_rows + 1 + 2;
    int active_height = console_height - static_rows - 1;
    if (active_height > MAX_HEIGHT) active_height = MAX_HEIGHT;
    if (active_height < 3) active_height = 3;

    // 2. Group positive frequency bins logarithmically (20 Hz - 18000 Hz)
    int num_bins = fft_size / 2;
    float sample_rate = 44100.0f;
    float delta_f = sample_rate / (float)fft_size;
    float norm_factor = 32768.0f * (fft_size / 2.0f);

    float bin_mags[NUM_BARS] = {0};
    float frame_energy = 0.0f;

    for (int i = 0; i < NUM_BARS; i++) {
        float f_start = 20.0f * powf(18000.0f / 20.0f, (float)i / NUM_BARS);
        float f_end = 20.0f * powf(18000.0f / 20.0f, (float)(i + 1) / NUM_BARS);

        int start_bin = (int)(f_start / delta_f);
        int end_bin = (int)ceilf(f_end / delta_f);
        if (start_bin < 1) start_bin = 1;
        if (end_bin <= start_bin) end_bin = start_bin + 1;
        if (end_bin > num_bins) end_bin = num_bins;

        float sum = 0.0f;
        for (int b = start_bin; b < end_bin; b++) {
            float mag = sqrtf(fft_result[b].r * fft_result[b].r + fft_result[b].i * fft_result[b].i);
            sum += mag;
        }
        float avg = sum / (float)(end_bin - start_bin);
        bin_mags[i] = avg;
        frame_energy += avg;
    }
    frame_energy /= NUM_BARS;

    // 3. Convert magnitude to dB & raw height with safe log10 guard
    float raw_heights[NUM_BARS] = {0};
    float bar_max = 0.0f;

    for (int i = 0; i < NUM_BARS; i++) {
        float norm_mag = bin_mags[i] / norm_factor;
        float val = 0.0f;

        if (norm_mag > 1e-7f) {
            float scaled_mag = norm_mag * state->sens;
            if (scaled_mag > 1e-7f) {
                float db = 20.0f * log10f(scaled_mag);
                if (db > NOISE_FLOOR_DB) {
                    val = ((db - NOISE_FLOOR_DB) / (-NOISE_FLOOR_DB)) * (float)active_height;
                }
            }
        }
        val = clampf(val, 0.0f, (float)active_height);
        raw_heights[i] = val;
        if (val > bar_max) bar_max = val;
    }

    // 4. Autosens (Dynamic Sensitivity Adjustment with Hysteresis & Silence Gate)
    float target_height = (float)active_height * 0.85f;
    if (frame_energy >= 1e-5f * norm_factor) {
        if (bar_max >= (float)active_height) {
            state->sens *= 0.98f;
        } else if (bar_max < target_height && bar_max > 0.5f) {
            state->sens *= 1.002f;
        }
        state->sens = clampf(state->sens, SENS_MIN, SENS_MAX);
    }

    // 5. Separate Integral Filter (Rising) vs Gravity Fall-off (Falling)
    float gravity_scaled = state->gravity_accel * ((float)active_height / (float)MAX_HEIGHT);
    for (int i = 0; i < NUM_BARS; i++) {
        float target = raw_heights[i];

        if (target > state->bars[i]) {
            float alpha = 1.0f - powf(state->integral_weight, dt * 60.0f);
            state->bars[i] += (target - state->bars[i]) * alpha;
            state->fall_velocity[i] = 0.0f;
        } else {
            state->fall_velocity[i] += gravity_scaled * dt;
            state->bars[i] -= state->fall_velocity[i] * dt;

            if (state->bars[i] < target) {
                state->bars[i] = target;
                state->fall_velocity[i] = 0.0f;
            }
            if (state->bars[i] < 0.0f) {
                state->bars[i] = 0.0f;
            }
        }
    }

    // 6. Responsive wide bars filling content_width
    int num_bars = NUM_BARS;
    int bar_width = 1;
    int bar_gap = 1;
    int slot_width = content_width / num_bars;

    if (slot_width >= 2) {
        bar_gap = (slot_width >= 7) ? 2 : 1;
        bar_width = slot_width - bar_gap;
        if (bar_width > 6) bar_width = 6;
    } else {
        bar_width = 1;
        bar_gap = 0;
        num_bars = content_width;
        if (num_bars < 4) num_bars = 4;
    }

    int total_bars_width = num_bars * bar_width + (num_bars - 1) * bar_gap;
    int horizontal_offset = margin + (content_width - total_bars_width) / 2;
    if (horizontal_offset < 0) horizontal_offset = 0;

    static char buffer[262144];
    int offset = 0;

    uint32_t seq = media ? media->sequence : 0;
    int media_changed = (seq != state->last_media_sequence);
    int layout_changed = resized || show_art_box != state->last_show_art ||
                         art_cols != state->last_art_cols || art_rows != state->last_art_rows;

    if (resized) {
        offset = append_text(buffer, offset, (int)sizeof(buffer), "\033[2J\033[H");
    }

    if (media_changed || layout_changed || state->debug_mode) {
        if (!resized) {
            offset = append_text(buffer, offset, (int)sizeof(buffer), "\033[H");
        }
        offset = append_static_sections(buffer, offset, (int)sizeof(buffer),
                                        media, margin, content_width,
                                        top_pad, art_cols, art_rows, show_art_box,
                                        state->debug_mode, console_width, console_height, dt, fps);
        state->last_media_sequence = seq;
        state->last_art_cols = art_cols;
        state->last_art_rows = art_rows;
        state->last_show_art = show_art_box;
        state->initialized = 1;
    } else {
        // Jump directly to spectrum area without redrawing cover art or header
        int spectrum_top = static_rows + 1;
        int written = snprintf(buffer + offset, sizeof(buffer) - (size_t)offset, "\033[%d;1H", spectrum_top);
        if (written > 0) offset += written;
    }

    // 7. Render frequency spectrum bars
    for (int row = active_height - 1; row >= 0; row--) {
        offset = append_spaces(buffer, offset, (int)sizeof(buffer), horizontal_offset);

        for (int col = 0; col < num_bars; col++) {
            int bar_idx = (num_bars == NUM_BARS) ? col : (col * (NUM_BARS - 1)) / (num_bars - 1);
            float h = state->bars[bar_idx];

            const char *blk;
            if (h >= row + 1) {
                blk = BLOCKS[8];
            } else if (h < row) {
                blk = BLOCKS[0];
            } else {
                float fraction = h - row;
                int idx = (int)(fraction * 8.0f + 0.5f);
                if (idx < 0) idx = 0;
                if (idx > 8) idx = 8;
                blk = BLOCKS[idx];
            }

            int r_val, g_val, b_val;
            get_bar_color(col, &r_val, &g_val, &b_val);
            int written = snprintf(buffer + offset, sizeof(buffer) - (size_t)offset,
                                   "\033[38;2;%d;%d;%dm", r_val, g_val, b_val);
            if (written > 0) offset += written;

            for (int b = 0; b < bar_width; b++) {
                offset = append_text(buffer, offset, (int)sizeof(buffer), blk);
            }

            if (col < num_bars - 1 && bar_gap > 0) {
                offset = append_spaces(buffer, offset, (int)sizeof(buffer), bar_gap);
            }
        }
        offset = append_text(buffer, offset, (int)sizeof(buffer), "\033[0m\033[K\n");
    }

    // Clear any leftover lines below if terminal shrank or layout changed
    if (media_changed || layout_changed) {
        offset = append_text(buffer, offset, (int)sizeof(buffer), "\033[J");
    }

    fwrite(buffer, 1, (size_t)offset, stdout);
    fflush(stdout);
}
