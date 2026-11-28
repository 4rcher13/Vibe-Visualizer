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
// Target maximum bar height for Autosens adjustment (85% of MAX_HEIGHT)
#define TARGET_HEIGHT 12.75f

// UTF-8 representations of vertical sub-character block fills
static const char* BLOCKS[] = {
    " ",           // empty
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
    state->last_art_width = 0;
    state->last_art_height = 0;
    state->last_show_art = 0;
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

static char cover_character(float luminance) {
    // Sparse-to-dense ramp. The colored glyphs retain the cover palette while
    // density preserves its shape, like terminal ASCII art rather than pixels.
    static const char ramp[] = " .,:;irsXA253hMHGS#9B&@";
    int levels = (int)sizeof(ramp) - 2;
    int index = (int)(clampf(luminance, 0.0f, 1.0f) * levels + 0.5f);
    return ramp[index];
}

static int append_cover(char *buffer, int offset, int capacity, const MediaInfo *media,
                        int art_width, int art_height, int console_width) {
    float low = 255.0f, high = 0.0f;
    for (int y = 0; y < ART_SOURCE_HEIGHT; y++) {
        for (int x = 0; x < ART_SOURCE_WIDTH; x++) {
            const uint8_t *px = media->art_pixels[y][x];
            float lum = 0.299f * px[0] + 0.587f * px[1] + 0.114f * px[2];
            if (lum < low) low = lum;
            if (lum > high) high = lum;
        }
    }
    // Avoid blowing up noise on nearly flat covers.
    if (high - low < 24.0f) {
        low = 0.0f;
        high = 255.0f;
    }

    int left_pad = (console_width - art_width) / 2;
    for (int y = 0; y < art_height; y++) {
        offset = append_spaces(buffer, offset, capacity, left_pad);
        int sy0 = (y * ART_SOURCE_HEIGHT) / art_height;
        int sy1 = ((y + 1) * ART_SOURCE_HEIGHT) / art_height;
        if (sy1 <= sy0) sy1 = sy0 + 1;

        for (int x = 0; x < art_width; x++) {
            int sx0 = (x * ART_SOURCE_WIDTH) / art_width;
            int sx1 = ((x + 1) * ART_SOURCE_WIDTH) / art_width;
            if (sx1 <= sx0) sx1 = sx0 + 1;
            int count = 0, red = 0, green = 0, blue = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                for (int sx = sx0; sx < sx1; sx++) {
                    const uint8_t *px = media->art_pixels[sy][sx];
                    red += px[0]; green += px[1]; blue += px[2]; count++;
                }
            }
            red /= count; green /= count; blue /= count;
            float lum = (0.299f * red + 0.587f * green + 0.114f * blue - low) / (high - low);
            lum = powf(clampf(lum, 0.0f, 1.0f), 0.85f);
            int written = snprintf(buffer + offset, (size_t)(capacity - offset),
                                   "\033[38;2;%d;%d;%dm%c", red, green, blue, cover_character(lum));
            if (written < 0 || written >= capacity - offset) return capacity - 1;
            offset += written;
        }
        offset = append_text(buffer, offset, capacity, "\033[0m\033[K\n");
    }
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
    // Fallback: try opening CONOUT$ directly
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
        strncpy(dest, src, max_dest_bytes - 1);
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

// Helper to interpolate colors (Neon Blue -> Purple -> Neon Pink)
static void get_row_color(int row, int max_rows, int *r_out, int *g_out, int *b_out) {
    if (max_rows <= 1) {
        *r_out = 138; *g_out = 43; *b_out = 226;
        return;
    }
    float t = (float)row / (float)(max_rows - 1);
    if (t < 0.5f) {
        // Neon Blue (0, 191, 255) to Purple (138, 43, 226)
        float t2 = t * 2.0f;
        *r_out = (int)(0 * (1.0f - t2) + 138 * t2);
        *g_out = (int)(191 * (1.0f - t2) + 43 * t2);
        *b_out = (int)(255 * (1.0f - t2) + 226 * t2);
    } else {
        // Purple (138, 43, 226) to Neon Pink (255, 20, 147)
        float t2 = (t - 0.5f) * 2.0f;
        *r_out = (int)(138 * (1.0f - t2) + 255 * t2);
        *g_out = (int)(43 * (1.0f - t2) + 20 * t2);
        *b_out = (int)(226 * (1.0f - t2) + 147 * t2);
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

    int resized = console_width != state->last_width || console_height != state->last_height;
    if (resized) {
        state->last_width = console_width;
        state->last_height = console_height;
    }

    // The cover sits above the spectrum.  Fit a square image in terminal cells
    // (characters are approximately 2:1 high:wide) without ever wrapping.
    int header_rows = state->debug_mode ? 1 : 0;
    int available_art_rows = console_height - header_rows - 3 - 6;
    int art_width = console_width - 4;
    if (art_width > ART_SOURCE_WIDTH) art_width = ART_SOURCE_WIDTH;
    if (art_width > available_art_rows * 2) art_width = available_art_rows * 2;
    if (art_width < 0) art_width = 0;
    if (art_width & 1) art_width--;
    int art_height = art_width / 2;
    int show_art = media && media->has_art && art_width >= 20 && art_height >= 10;
    if (!show_art) {
        art_width = 0;
        art_height = 0;
    }

    int active_height = console_height - header_rows - art_height - (show_art ? 3 : 2);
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
    
    // 6. Responsive bars. They use the full terminal width below the centered cover.
    int usable_width = console_width - 2;
    if (usable_width < 6) usable_width = 6;

    int num_bars = NUM_BARS;
    int bar_block_width = 1;
    int bar_lead_spaces = 0;
    int bar_trail_spaces = 1;

    // Adapt bar layout so it never wraps regardless of window width
    if (usable_width >= 120) {
        bar_block_width = 2;
        bar_lead_spaces = 0;
        bar_trail_spaces = 4; // 6 cols per bar -> 120 cols
    } else if (usable_width >= 100) {
        bar_block_width = 2;
        bar_lead_spaces = 0;
        bar_trail_spaces = 3; // 5 cols per bar -> 100 cols
    } else if (usable_width >= 80) {
        bar_block_width = 1;
        bar_lead_spaces = 1;
        bar_trail_spaces = 2; // 4 cols per bar -> 80 cols
    } else if (usable_width >= 60) {
        bar_block_width = 1;
        bar_lead_spaces = 1;
        bar_trail_spaces = 1; // 3 cols per bar -> 60 cols
    } else if (usable_width >= 40) {
        bar_block_width = 1;
        bar_lead_spaces = 0;
        bar_trail_spaces = 1; // 2 cols per bar -> 40 cols
    } else if (usable_width >= 20) {
        bar_block_width = 1;
        bar_lead_spaces = 0;
        bar_trail_spaces = 0; // 1 col per bar -> 20 cols
    } else {
        bar_block_width = 1;
        bar_lead_spaces = 0;
        bar_trail_spaces = 0;
        num_bars = usable_width;
        if (num_bars < 4) num_bars = 4;
    }

    int col_width = bar_lead_spaces + bar_block_width + bar_trail_spaces;
    int total_bars_width = num_bars * col_width;
    int horizontal_offset = (console_width - total_bars_width) / 2;
    if (horizontal_offset < 1) horizontal_offset = 1;
    if (horizontal_offset + total_bars_width >= console_width) {
        horizontal_offset = console_width - total_bars_width - 1;
        if (horizontal_offset < 0) horizontal_offset = 0;
    }

    static char buffer[262144];
    int offset = 0;

    int cover_changed = (media ? media->sequence : 0) != state->last_media_sequence;
    int layout_changed = resized || show_art != state->last_show_art ||
                         art_width != state->last_art_width || art_height != state->last_art_height;
    if (cover_changed || layout_changed) {
        offset = append_text(buffer, offset, (int)sizeof(buffer), "\033[2J\033[3J\033[H");
        if (state->debug_mode) {
            int written = snprintf(buffer + offset, sizeof(buffer) - (size_t)offset,
                                   "\033[93m[DEBUG] WxH: %dx%d | art: %dx%d | dt: %.4fs (%.1f FPS)\033[0m\033[K\n",
                                   console_width, console_height, art_width, art_height, dt, fps);
            if (written > 0) offset += written;
        }
        if (show_art) offset = append_cover(buffer, offset, (int)sizeof(buffer), media, art_width, art_height, console_width);
        state->last_media_sequence = media ? media->sequence : 0;
        state->last_art_width = art_width;
        state->last_art_height = art_height;
        state->last_show_art = show_art;
    }

    int bar_top = header_rows + art_height + (show_art ? 2 : 1);
    offset += snprintf(buffer + offset, sizeof(buffer) - (size_t)offset, "\033[%d;1H", bar_top);

    for (int row = active_height - 1; row >= 0; row--) {
        offset = append_spaces(buffer, offset, (int)sizeof(buffer), horizontal_offset);
        int r_val, g_val, b_val;
        get_row_color(row, active_height, &r_val, &g_val, &b_val);
        offset += sprintf(buffer + offset, "\033[38;2;%d;%d;%dm", r_val, g_val, b_val);
        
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

            for (int s = 0; s < bar_lead_spaces; s++) {
                buffer[offset++] = ' ';
            }
            for (int b = 0; b < bar_block_width; b++) {
                offset += sprintf(buffer + offset, "%s", blk);
            }
            for (int s = 0; s < bar_trail_spaces; s++) {
                buffer[offset++] = ' ';
            }
        }
        offset += sprintf(buffer + offset, "\033[0m\033[K\n");
    }
    
    // 7. Render artist and title below the spectrum.
    char raw_info[256] = {0};
    const char *title = media ? media->title : "";
    const char *artist = media ? media->artist : "";
    int has_title = (title && strlen(title) > 0);
    int has_artist = (artist && strlen(artist) > 0);
    
    if (has_title && has_artist) {
        snprintf(raw_info, sizeof(raw_info), "🎵 %s - %s", artist, title);
    } else if (has_title) {
        snprintf(raw_info, sizeof(raw_info), "🎵 %s", title);
    } else if (has_artist) {
        snprintf(raw_info, sizeof(raw_info), "🎵 %s", artist);
    } else {
        snprintf(raw_info, sizeof(raw_info), "🎵 Esperando reproducción...");
    }
    
    char formatted_info[256] = {0};
    int max_meta_width = console_width - 2;
    if (max_meta_width < 10) max_meta_width = 10;
    truncate_to_display_width(raw_info, formatted_info, sizeof(formatted_info), max_meta_width);

    int info_display_width = utf8_display_width(formatted_info);
    int info_padding = (console_width - info_display_width) / 2;
    if (info_padding < 0) info_padding = 0;
    if (info_padding + info_display_width >= console_width) {
        info_padding = console_width - info_display_width - 1;
        if (info_padding < 0) info_padding = 0;
    }
    
    offset = append_spaces(buffer, offset, (int)sizeof(buffer), info_padding);
    offset += sprintf(buffer + offset, "\033[1;38;2;255;105;180m%s\033[0m\033[K\n", formatted_info);
    offset += sprintf(buffer + offset, "\033[K");
    
    printf("%s", buffer);
    fflush(stdout);
}
