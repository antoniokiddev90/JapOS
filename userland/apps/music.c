#include <dirent.h>
#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/audio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define WIN_W 720
#define WIN_H 520
#define MAX_TRACKS 512
#define PATH_LEN 512
#define ROW_H 22
#define LIST_X 16
#define LIST_Y 118
#define LIST_W (WIN_W - 32)
#define LIST_H 300
#define WIDGET_PREV 1
#define WIDGET_PLAY 2
#define WIDGET_STOP 3
#define WIDGET_NEXT 4
#define WIDGET_RESCAN 5
#define WIDGET_VOL_DOWN 6
#define WIDGET_VOL_UP 7

struct track {
    char path[PATH_LEN];
    char name[160];
    uint32_t rate;
    uint32_t channels;
    uint32_t bits;
    uint32_t format;
    uint64_t frames;
    uint64_t data_offset;
    uint64_t data_bytes;
};

struct source {
    FILE *file;
    struct track info;
    uint64_t data_left;
    uint64_t frames_read;
    int have_prev;
    int have_next;
    int ended;
    double prev[2];
    double next[2];
    double position;
};

static const gui_color_t COL_BG = GUI_RGB(238, 242, 247);
static const gui_color_t COL_PANEL = GUI_WHITE;
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_ACCENT = GUI_RGB(47, 111, 237);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_SEL = GUI_RGB(219, 231, 253);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static struct track tracks[MAX_TRACKS];
static int track_count;
static int selected = -1;
static int playing_index = -1;
static int scroll_row;
static char library_label[PATH_LEN];
static char status_text[220] = "Ready";
static int status_is_error;
static int volume_percent = 80;
static char saved_track[PATH_LEN];

static jap_audio_t *audio;
static struct source source;
static int have_source;
static int state_playing;
static int state_paused;
static int source_eof;
static long long last_click_ms;
static int last_click_row = -1;
static long long last_draw_ms;

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (cap == 0) return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

static const char *base_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static long long now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) return 0;
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void set_status(const char *text, int is_error) {
    copy_str(status_text, sizeof(status_text), text);
    status_is_error = is_error;
}

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int wav_error(char *error, size_t cap, const char *message) {
    if (error && cap) copy_str(error, cap, message);
    return -1;
}

static int parse_wav(const char *path, struct track *out, char *error,
                     size_t error_cap) {
    FILE *file;
    struct stat st;
    uint8_t header[12];
    int have_fmt = 0;
    memset(out, 0, sizeof(*out));
    copy_str(out->path, sizeof(out->path), path);
    copy_str(out->name, sizeof(out->name), base_name(path));
    file = fopen(path, "rb");
    if (!file) {
        if (error && error_cap)
            snprintf(error, error_cap, "cannot open: %s", strerror(errno));
        return -1;
    }
    if (fstat(fileno(file), &st) < 0) st.st_size = 0;
    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
        fclose(file);
        return wav_error(error, error_cap, "not a RIFF/WAVE file");
    }
    for (;;) {
        uint8_t chunk[8];
        uint32_t size;
        long chunk_at;
        if (fread(chunk, 1, sizeof(chunk), file) != sizeof(chunk)) {
            fclose(file);
            return wav_error(error, error_cap, "truncated WAV, no data chunk");
        }
        size = read_le32(chunk + 4);
        chunk_at = ftell(file);
        if (chunk_at < 0) chunk_at = 0;
        if (memcmp(chunk, "fmt ", 4) == 0) {
            uint8_t fmt[40];
            uint32_t take = size < sizeof(fmt) ? size : (uint32_t)sizeof(fmt);
            if (size < 16 || fread(fmt, 1, take, file) != take) {
                fclose(file);
                return wav_error(error, error_cap, "truncated WAV fmt chunk");
            }
            out->format = read_le16(fmt);
            out->channels = read_le16(fmt + 2);
            out->rate = read_le32(fmt + 4);
            out->bits = read_le16(fmt + 14);
            if (out->format == 0xfffe && size >= 40)
                out->format = read_le16(fmt + 24);
            have_fmt = 1;
            if (fseek(file, chunk_at + (long)size + (size & 1), SEEK_SET) != 0) {
                fclose(file);
                return wav_error(error, error_cap, "truncated WAV fmt chunk");
            }
        } else if (memcmp(chunk, "data", 4) == 0) {
            uint64_t available = 0;
            uint32_t frame_bytes;
            if (!have_fmt) {
                fclose(file);
                return wav_error(error, error_cap,
                                 "WAV data chunk before fmt chunk");
            }
            out->data_offset = (uint64_t)chunk_at;
            out->data_bytes = size;
            if (st.st_size > 0 &&
                (uint64_t)st.st_size > out->data_offset)
                available = (uint64_t)st.st_size - out->data_offset;
            if (available && out->data_bytes > available)
                out->data_bytes = available;
            fclose(file);
            if (out->channels < 1 || out->channels > 2)
                return wav_error(error, error_cap,
                                 "only mono or stereo WAV is supported");
            if (out->rate < 4000 || out->rate > 192000)
                return wav_error(error, error_cap,
                                 "unsupported WAV sample rate");
            if (out->format == 1) {
                if (out->bits != 8 && out->bits != 16 && out->bits != 24 &&
                    out->bits != 32)
                    return wav_error(error, error_cap,
                                     "unsupported PCM bit depth");
            } else if (out->format == 3) {
                if (out->bits != 32)
                    return wav_error(error, error_cap,
                                     "only 32-bit float WAV is supported");
            } else {
                return wav_error(error, error_cap,
                                 "unsupported WAV format, need PCM or float32");
            }
            frame_bytes = (out->bits / 8) * out->channels;
            if (frame_bytes == 0)
                return wav_error(error, error_cap, "invalid WAV frame size");
            out->frames = out->data_bytes / frame_bytes;
            if (out->frames == 0)
                return wav_error(error, error_cap, "WAV has no audio frames");
            return 0;
        } else {
            if (fseek(file, (long)size + (size & 1), SEEK_CUR) != 0) {
                fclose(file);
                return wav_error(error, error_cap,
                                 "truncated WAV, no data chunk");
            }
        }
    }
}

static double track_seconds(const struct track *track) {
    if (!track->rate) return 0.0;
    return (double)track->frames / (double)track->rate;
}

static void format_time(char *out, size_t cap, double seconds) {
    long total = (long)(seconds + 0.5);
    if (total < 0) total = 0;
    snprintf(out, cap, "%ld:%02ld", total / 60, total % 60);
}

static int has_wav_extension(const char *name) {
    size_t len = strlen(name);
    return len > 4 && strcasecmp(name + len - 4, ".wav") == 0;
}

static int compare_tracks(const void *a, const void *b) {
    const struct track *ta = a;
    const struct track *tb = b;
    int result = strcasecmp(ta->name, tb->name);
    if (result != 0) return result;
    return strcmp(ta->path, tb->path);
}

static int add_track_path(const char *path, char *error, size_t error_cap) {
    struct track track;
    int i;
    for (i = 0; i < track_count; i++) {
        if (strcmp(tracks[i].path, path) == 0) return 0;
    }
    if (track_count >= MAX_TRACKS) {
        if (error && error_cap)
            copy_str(error, error_cap, "playlist is full");
        return -1;
    }
    if (parse_wav(path, &track, error, error_cap) < 0) return -1;
    tracks[track_count++] = track;
    return 0;
}

static int scan_directory(const char *dir, int *skipped) {
    DIR *handle = opendir(dir);
    struct dirent *entry;
    int added = 0;
    if (!handle) return -1;
    while ((entry = readdir(handle)) != NULL) {
        char path[PATH_LEN];
        char error[128];
        if (entry->d_name[0] == '.') continue;
        if (!has_wav_extension(entry->d_name)) continue;
        if (strcmp(dir, "/") == 0)
            snprintf(path, sizeof(path), "/%s", entry->d_name);
        else
            snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (add_track_path(path, error, sizeof(error)) == 0) added++;
        else if (skipped) (*skipped)++;
    }
    closedir(handle);
    return added;
}

static void home_music_dir(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (home && home[0])
        snprintf(out, cap, "%s/Music", home);
    else
        copy_str(out, cap, "/Music");
}

static void state_path(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (home && home[0])
        snprintf(out, cap, "%s/.config/music.conf", home);
    else
        copy_str(out, cap, "/.config/music.conf");
}

static void load_state(void) {
    char path[PATH_LEN];
    FILE *file;
    char line[PATH_LEN + 32];
    state_path(path, sizeof(path));
    file = fopen(path, "r");
    if (!file) return;
    while (fgets(line, sizeof(line), file)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = 0;
        if (strncmp(line, "volume=", 7) == 0) {
            volume_percent = atoi(line + 7);
            if (volume_percent < 0) volume_percent = 0;
            if (volume_percent > 100) volume_percent = 100;
        } else if (strncmp(line, "last_track=", 11) == 0) {
            copy_str(saved_track, sizeof(saved_track), line + 11);
        }
    }
    fclose(file);
}

static void save_state(void) {
    char path[PATH_LEN];
    char dir[PATH_LEN];
    const char *home = getenv("HOME");
    FILE *file;
    if (!home || !home[0]) return;
    snprintf(dir, sizeof(dir), "%s/.config", home);
    mkdir(dir, 0755);
    state_path(path, sizeof(path));
    file = fopen(path, "w");
    if (!file) return;
    fprintf(file, "volume=%d\n", volume_percent);
    if (playing_index >= 0 && playing_index < track_count)
        fprintf(file, "last_track=%s\n", tracks[playing_index].path);
    else if (selected >= 0 && selected < track_count)
        fprintf(file, "last_track=%s\n", tracks[selected].path);
    else if (saved_track[0])
        fprintf(file, "last_track=%s\n", saved_track);
    fclose(file);
}

static void build_playlist(int argc, char **argv, int first) {
    int skipped = 0;
    int i;
    track_count = 0;
    selected = -1;
    if (first >= argc) {
        char dir[PATH_LEN];
        home_music_dir(dir, sizeof(dir));
        copy_str(library_label, sizeof(library_label), dir);
        if (scan_directory(dir, &skipped) < 0) {
            char message[PATH_LEN + 80];
            snprintf(message, sizeof(message),
                     "No music folder at %s. Create it and put WAV files "
                     "there, then press Rescan.",
                     dir);
            set_status(message, 1);
        }
    } else {
        copy_str(library_label, sizeof(library_label), argv[first]);
        for (i = first; i < argc; i++) {
            struct stat st;
            if (stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode)) {
                if (scan_directory(argv[i], &skipped) < 0) {
                    char message[PATH_LEN + 80];
                    snprintf(message, sizeof(message), "Cannot read folder %s: %s",
                             argv[i], strerror(errno));
                    set_status(message, 1);
                }
            } else {
                char error[160];
                if (add_track_path(argv[i], error, sizeof(error)) < 0) {
                    char message[PATH_LEN + 200];
                    snprintf(message, sizeof(message), "%s: %s",
                             base_name(argv[i]), error);
                    set_status(message, 1);
                }
            }
        }
        if (argc - first > 1)
            snprintf(library_label, sizeof(library_label), "%d paths",
                     argc - first);
    }
    qsort(tracks, (size_t)track_count, sizeof(tracks[0]), compare_tracks);
    if (track_count > 0) {
        selected = 0;
        for (i = 0; i < track_count; i++) {
            if (saved_track[0] && strcmp(tracks[i].path, saved_track) == 0) {
                selected = i;
                break;
            }
        }
        if (!status_is_error || first < argc) {
            char message[220];
            if (skipped > 0)
                snprintf(message, sizeof(message),
                         "%d WAV track(s) ready, %d unsupported file(s) skipped",
                         track_count, skipped);
            else
                snprintf(message, sizeof(message), "%d WAV track(s) ready",
                         track_count);
            if (track_count > 0) set_status(message, 0);
        }
    } else if (!status_is_error) {
        set_status("No WAV files found. Music plays PCM or float32 WAV only.",
                   1);
    }
    scroll_row = 0;
    if (selected > 0) scroll_row = selected;
}

static int read_input_frame(struct source *src, double out[2]) {
    uint32_t bytes_per_sample = src->info.bits / 8;
    uint32_t frame_bytes = bytes_per_sample * src->info.channels;
    uint8_t raw[8];
    uint32_t channel;
    if (src->data_left < frame_bytes) return 0;
    if (fread(raw, 1, frame_bytes, src->file) != frame_bytes) return 0;
    src->data_left -= frame_bytes;
    src->frames_read++;
    for (channel = 0; channel < 2; channel++) {
        uint32_t at = (channel < src->info.channels ? channel : 0) *
                      bytes_per_sample;
        double value = 0.0;
        if (src->info.format == 3) {
            uint32_t bits = read_le32(raw + at);
            float sample;
            memcpy(&sample, &bits, sizeof(sample));
            value = sample;
        } else if (src->info.bits == 8) {
            value = ((int)raw[at] - 128) / 128.0;
        } else if (src->info.bits == 16) {
            value = (int16_t)read_le16(raw + at) / 32768.0;
        } else if (src->info.bits == 24) {
            int32_t sample = (int32_t)(raw[at] | ((uint32_t)raw[at + 1] << 8) |
                                       ((uint32_t)raw[at + 2] << 16));
            if (sample & 0x800000) sample -= 0x1000000;
            value = sample / 8388608.0;
        } else {
            value = (int32_t)read_le32(raw + at) / 2147483648.0;
        }
        if (value > 1.0) value = 1.0;
        if (value < -1.0) value = -1.0;
        out[channel] = value;
    }
    return 1;
}

static int next_output_frame(struct source *src, int16_t out[2]) {
    double step = (double)src->info.rate / (double)JAP_AUDIO_RATE;
    int channel;
    if (!src->have_prev) {
        if (!read_input_frame(src, src->prev)) return 0;
        src->have_prev = 1;
        src->have_next = read_input_frame(src, src->next);
        src->position = 0.0;
    }
    while (src->position >= 1.0) {
        if (!src->have_next) {
            if (src->ended) return 0;
            src->ended = 1;
            src->position = 0.0;
            break;
        }
        src->prev[0] = src->next[0];
        src->prev[1] = src->next[1];
        src->have_next = read_input_frame(src, src->next);
        src->position -= 1.0;
    }
    for (channel = 0; channel < 2; channel++) {
        double value = src->prev[channel];
        int32_t sample;
        if (src->have_next)
            value += (src->next[channel] - value) * src->position;
        sample = (int32_t)(value * 32767.0);
        if (sample > 32767) sample = 32767;
        if (sample < -32768) sample = -32768;
        out[channel] = (int16_t)sample;
    }
    src->position += step;
    if (src->ended) src->have_prev = 0;
    return 1;
}

static void close_source(void) {
    if (source.file) fclose(source.file);
    memset(&source, 0, sizeof(source));
    have_source = 0;
    source_eof = 0;
}

static int open_source(int index) {
    char error[160];
    close_source();
    if (index < 0 || index >= track_count) return -1;
    if (parse_wav(tracks[index].path, &source.info, error, sizeof(error)) < 0) {
        char message[PATH_LEN + 200];
        snprintf(message, sizeof(message), "%s: %s", tracks[index].name,
                 error);
        set_status(message, 1);
        return -1;
    }
    source.file = fopen(source.info.path, "rb");
    if (!source.file) {
        char message[PATH_LEN + 80];
        snprintf(message, sizeof(message), "Cannot open %s: %s",
                 source.info.name, strerror(errno));
        set_status(message, 1);
        return -1;
    }
    if (fseek(source.file, (long)source.info.data_offset, SEEK_SET) != 0) {
        fclose(source.file);
        source.file = NULL;
        set_status("Cannot seek in WAV file", 1);
        return -1;
    }
    source.data_left = source.info.data_bytes;
    have_source = 1;
    playing_index = index;
    selected = index;
    return 0;
}

static int ensure_audio(void) {
    if (audio) return 0;
    audio = jap_audio_open("music", 0, volume_percent);
    if (!audio) {
        char message[220];
        snprintf(message, sizeof(message),
                 "audiod is not running (%s). Start it with: audiod --daemonize",
                 strerror(errno));
        set_status(message, 1);
        return -1;
    }
    jap_audio_set_gain(audio, volume_percent);
    if (!audio->hardware)
        set_status("Null sink: no AC97 hardware, playing silently and paced "
                   "in real time.",
                   0);
    return 0;
}

static void stop_playback(int keep_selection) {
    if (audio) jap_audio_flush(audio);
    close_source();
    state_playing = 0;
    state_paused = 0;
    if (!keep_selection) playing_index = -1;
}

static int start_track(int index) {
    char message[PATH_LEN + 80];
    if (index < 0 || index >= track_count) {
        set_status("No track selected", 1);
        return -1;
    }
    if (ensure_audio() < 0) return -1;
    if (audio) jap_audio_flush(audio);
    if (open_source(index) < 0) {
        state_playing = 0;
        state_paused = 0;
        return -1;
    }
    state_playing = 1;
    state_paused = 0;
    if (audio && !audio->hardware)
        snprintf(message, sizeof(message),
                 "Playing %s on null sink (no AC97 hardware)",
                 tracks[index].name);
    else
        snprintf(message, sizeof(message), "Playing %s", tracks[index].name);
    set_status(message, 0);
    save_state();
    return 0;
}

static void toggle_play_pause(void) {
    if (state_playing && !state_paused) {
        if (audio) jap_audio_flush(audio);
        state_paused = 1;
        set_status("Paused", 0);
        return;
    }
    if (state_playing && state_paused) {
        if (ensure_audio() < 0) return;
        state_paused = 0;
        set_status("Playing", 0);
        return;
    }
    if (selected >= 0) start_track(selected);
    else set_status("No WAV track to play", 1);
}

static void step_track(int delta) {
    int index;
    if (track_count == 0) {
        set_status("Playlist is empty", 1);
        return;
    }
    index = playing_index >= 0 ? playing_index : selected;
    if (index < 0) index = delta > 0 ? -1 : 0;
    index = (index + delta) % track_count;
    if (index < 0) index += track_count;
    selected = index;
    if (state_playing || playing_index >= 0) start_track(index);
    else {
        char message[PATH_LEN + 40];
        snprintf(message, sizeof(message), "Selected %s", tracks[index].name);
        set_status(message, 0);
    }
}

static void seek_fraction(double fraction) {
    uint64_t frame;
    uint32_t frame_bytes;
    if (!have_source || !source.file) return;
    if (fraction < 0.0) fraction = 0.0;
    if (fraction > 1.0) fraction = 1.0;
    frame = (uint64_t)(fraction * (double)source.info.frames);
    frame_bytes = (source.info.bits / 8) * source.info.channels;
    if (fseek(source.file,
              (long)(source.info.data_offset + frame * frame_bytes),
              SEEK_SET) != 0)
        return;
    source.data_left = source.info.data_bytes - frame * frame_bytes;
    source.frames_read = frame;
    source.have_prev = 0;
    source.have_next = 0;
    source.ended = 0;
    source.position = 0.0;
    source_eof = 0;
    if (audio) jap_audio_flush(audio);
}

static double elapsed_seconds(void) {
    if (!have_source || !source.info.rate) return 0.0;
    return (double)source.frames_read / (double)source.info.rate;
}

static void feed_audio(void) {
    int16_t frames[512 * 2];
    uint32_t count = 0;
    if (!state_playing || state_paused || !have_source || source_eof) return;
    if (ensure_audio() < 0) {
        state_playing = 0;
        return;
    }
    if (audio->queued_frames > 2048) return;
    while (count < 512 && next_output_frame(&source, frames + count * 2))
        count++;
    if (count == 0) {
        source_eof = 1;
        return;
    }
    if (jap_audio_write(audio, frames, count) < 0) {
        char message[220];
        snprintf(message, sizeof(message), "Audio write failed: %s",
                 strerror(errno));
        set_status(message, 1);
        jap_audio_close(audio);
        audio = NULL;
        state_playing = 0;
        state_paused = 0;
        return;
    }
    if (count < 512) source_eof = 1;
}

static void check_track_end(void) {
    struct jap_audio_status status;
    uint32_t queued = 0;
    uint32_t i;
    if (!state_playing || state_paused || !source_eof) return;
    if (!audio) return;
    if (jap_audio_status(audio, &status) == 0) {
        for (i = 0; i < status.client_count; i++) {
            if (status.clients[i].client_id == audio->client_id)
                queued = status.clients[i].queued_frames;
        }
        audio->queued_frames = queued;
        if (queued > 0) return;
    }
    if (playing_index + 1 < track_count) {
        start_track(playing_index + 1);
    } else {
        stop_playback(1);
        set_status("Finished playlist", 0);
    }
}

static void draw_all(void) {
    char line[PATH_LEN + 80];
    int list_w = win_w - 32;
    int list_h = win_h - 232;
    int visible;
    int row;
    if (list_h < 80) list_h = 80;
    visible = list_h / ROW_H;
    if (selected >= 0) {
        if (selected < scroll_row) scroll_row = selected;
        if (selected >= scroll_row + visible)
            scroll_row = selected - visible + 1;
    }
    if (scroll_row < 0) scroll_row = 0;
    gui_clear(gui, win, COL_BG);
    gui_round_rect(gui, win, 8, 8, win_w - 16, win_h - 16, 12, COL_PANEL,
                   COL_BORDER);
    gui_text(gui, win, 16, 16, 2, COL_INK, "Music");
    snprintf(line, sizeof(line), "%.70s", library_label);
    gui_text(gui, win, 150, 24, 1, COL_MUTED, line);
    if (playing_index >= 0 && playing_index < track_count) {
        char at[32];
        char total[32];
        int bar_x = 16;
        int bar_y = 86;
        int bar_w = win_w - 32;
        double fraction = 0.0;
        format_time(at, sizeof(at), elapsed_seconds());
        format_time(total, sizeof(total),
                    track_seconds(&tracks[playing_index]));
        snprintf(line, sizeof(line), "%s %s  %s / %s  %u Hz %u ch %u-bit",
                 state_paused ? "Paused:" : "Now:", tracks[playing_index].name,
                 at, total, tracks[playing_index].rate,
                 tracks[playing_index].channels, tracks[playing_index].bits);
        gui_text(gui, win, 16, 52, 1, COL_INK, line);
        if (track_seconds(&tracks[playing_index]) > 0)
            fraction = elapsed_seconds() /
                       track_seconds(&tracks[playing_index]);
        if (fraction > 1.0) fraction = 1.0;
        gui_fill_rect(gui, win, bar_x, bar_y, bar_w, 12, COL_BORDER);
        gui_fill_rect(gui, win, bar_x, bar_y, (int)(bar_w * fraction), 12,
                      COL_ACCENT);
    } else {
        gui_text(gui, win, 16, 52, 1, COL_MUTED,
                 "Select a WAV track and press Play. Space pauses.");
        gui_fill_rect(gui, win, 16, 86, win_w - 32, 12, COL_BORDER);
    }
    gui_fill_rect(gui, win, LIST_X, LIST_Y, list_w, list_h, COL_BG);
    gui_line(gui, win, LIST_X, LIST_Y, LIST_X + list_w - 1, LIST_Y, COL_BORDER);
    gui_line(gui, win, LIST_X, LIST_Y + list_h - 1, LIST_X + list_w - 1,
             LIST_Y + list_h - 1, COL_BORDER);
    if (track_count == 0) {
        gui_text(gui, win, LIST_X + 12, LIST_Y + 16, 1, COL_MUTED,
                 "No WAV files here yet.");
        gui_text(gui, win, LIST_X + 12, LIST_Y + 38, 1, COL_MUTED,
                 "Put PCM WAV files in ~/Music or run: music FILE.wav");
    }
    for (row = 0; row < visible; row++) {
        int index = scroll_row + row;
        int y = LIST_Y + row * ROW_H;
        char duration[32];
        if (index >= track_count) break;
        if (index == selected)
            gui_fill_rect(gui, win, LIST_X + 2, y + 1, list_w - 4, ROW_H - 2,
                          COL_SEL);
        format_time(duration, sizeof(duration), track_seconds(&tracks[index]));
        snprintf(line, sizeof(line), "%s %3d. %.52s",
                 index == playing_index ? ">" : " ", index + 1,
                 tracks[index].name);
        gui_text(gui, win, LIST_X + 8, y + 3, 1,
                 index == playing_index ? COL_ACCENT : COL_INK, line);
        gui_text(gui, win, LIST_X + list_w - 64, y + 3, 1, COL_MUTED,
                 duration);
    }
    gui_button(gui, win, WIDGET_PREV, 16, win_h - 92, 76, 34, "Prev");
    gui_button(gui, win, WIDGET_PLAY, 100, win_h - 92, 110, 34,
               state_playing && !state_paused ? "Pause" : "Play");
    gui_button(gui, win, WIDGET_STOP, 218, win_h - 92, 76, 34, "Stop");
    gui_button(gui, win, WIDGET_NEXT, 302, win_h - 92, 76, 34, "Next");
    gui_button(gui, win, WIDGET_RESCAN, 386, win_h - 92, 92, 34, "Rescan");
    gui_button(gui, win, WIDGET_VOL_DOWN, 510, win_h - 92, 64, 34, "Vol -");
    gui_button(gui, win, WIDGET_VOL_UP, 582, win_h - 92, 64, 34, "Vol +");
    snprintf(line, sizeof(line), "Volume %d%%", volume_percent);
    gui_text(gui, win, 510, win_h - 112, 1, COL_MUTED, line);
    snprintf(line, sizeof(line), "%.110s", status_text);
    gui_text(gui, win, 16, win_h - 44, 1,
             status_is_error ? COL_ERROR : COL_MUTED, line);
    gui_text(gui, win, 16, win_h - 26, 1, COL_MUTED,
             "Enter play  Space pause  N/P next/prev  Click progress to seek");
    gui_present(gui, win);
    last_draw_ms = now_ms();
}

static void change_volume(int delta) {
    volume_percent += delta;
    if (volume_percent < 0) volume_percent = 0;
    if (volume_percent > 100) volume_percent = 100;
    if (audio) jap_audio_set_gain(audio, volume_percent);
    save_state();
}

static void usage(void) {
    printf("usage: music [FILE.wav|DIR ...]\n");
    printf("       music --list [FILE.wav|DIR ...]\n");
    printf("       music --check FILE.wav ...\n");
    printf("       music --play FILE.wav\n");
    printf("Without arguments the playlist is ~/Music/*.wav. WAV input may\n");
    printf("be PCM 8/16/24/32-bit or float32, mono or stereo, any rate from\n");
    printf("4000 to 192000 Hz; it is resampled to %d Hz for audiod.\n",
           JAP_AUDIO_RATE);
}

static int cli_list(int argc, char **argv, int first) {
    int i;
    load_state();
    status_is_error = 0;
    build_playlist(argc, argv, first);
    for (i = 0; i < track_count; i++) {
        char duration[32];
        format_time(duration, sizeof(duration), track_seconds(&tracks[i]));
        printf("%d\t%s\t%s\t%u Hz\t%u ch\t%u-bit\t%s\n", i + 1,
               tracks[i].path, duration, tracks[i].rate, tracks[i].channels,
               tracks[i].bits, tracks[i].format == 3 ? "float32" : "PCM");
    }
    printf("%d track(s)\n", track_count);
    if (status_is_error || strstr(status_text, "skipped"))
        fprintf(stderr, "music: %s\n", status_text);
    return track_count > 0 ? 0 : 1;
}

static int cli_check(int argc, char **argv, int first) {
    int failed = 0;
    int i;
    if (first >= argc) {
        usage();
        return 1;
    }
    for (i = first; i < argc; i++) {
        struct track track;
        char error[180];
        char duration[32];
        if (parse_wav(argv[i], &track, error, sizeof(error)) < 0) {
            printf("%s: ERROR %s\n", argv[i], error);
            failed = 1;
            continue;
        }
        format_time(duration, sizeof(duration), track_seconds(&track));
        printf("%s: OK %s %llu frames %u Hz %u channel(s) %u-bit %s\n",
               argv[i], duration, (unsigned long long)track.frames,
               track.rate, track.channels, track.bits,
               track.format == 3 ? "float32" : "PCM");
    }
    return failed;
}

static int cli_play(const char *path) {
    struct track track;
    char error[180];
    int16_t frames[1024 * 2];
    load_state();
    if (parse_wav(path, &track, error, sizeof(error)) < 0) {
        fprintf(stderr, "music: %s: %s\n", path, error);
        return 1;
    }
    track_count = 1;
    tracks[0] = track;
    selected = 0;
    if (ensure_audio() < 0) {
        fprintf(stderr, "music: %s\n", status_text);
        return 1;
    }
    if (!audio->hardware)
        printf("music: null sink, no AC97 hardware; playing silently\n");
    if (open_source(0) < 0) {
        fprintf(stderr, "music: %s\n", status_text);
        jap_audio_close(audio);
        return 1;
    }
    for (;;) {
        uint32_t count = 0;
        while (count < 1024 && next_output_frame(&source, frames + count * 2))
            count++;
        if (count == 0) break;
        if (jap_audio_write(audio, frames, count) < 0) {
            fprintf(stderr, "music: audio write failed: %s\n",
                    strerror(errno));
            close_source();
            jap_audio_close(audio);
            return 1;
        }
    }
    jap_audio_drain(audio, 10000);
    close_source();
    jap_audio_close(audio);
    printf("music: played %s\n", path);
    return 0;
}

int main(int argc, char **argv) {
    int first = 1;
    if (argc > 1 && strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--list") == 0)
        return cli_list(argc, argv, 2);
    if (argc > 1 && strcmp(argv[1], "--check") == 0)
        return cli_check(argc, argv, 2);
    if (argc > 1 && strcmp(argv[1], "--play") == 0) {
        if (argc != 3) {
            usage();
            return 1;
        }
        return cli_play(argv[2]);
    }
    load_state();
    status_is_error = 0;
    build_playlist(argc, argv, first);
    gui = gui_connect("music");
    if (!gui) {
        fprintf(stderr, "music: start the window manager first (ui)\n");
        fprintf(stderr, "music: or use music --list / --check without GUI\n");
        return 1;
    }
    win = gui_create_window(gui, "Music", WIN_W, WIN_H, "music");
    if (win < 0) {
        fprintf(stderr, "music: cannot create window: %s\n", strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    draw_all();
    for (;;) {
        struct gui_event event;
        int result = gui_poll_event(gui, &event, 20);
        int done = 0;
        if (result < 0) break;
        feed_audio();
        check_track_end();
        if (result == 0) {
            if (state_playing && now_ms() - last_draw_ms >= 500) draw_all();
            continue;
        }
        if (event.type == GUI_EV_CLOSE) {
            done = 1;
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_PREV) step_track(-1);
            else if (event.widget == WIDGET_NEXT) step_track(1);
            else if (event.widget == WIDGET_PLAY) toggle_play_pause();
            else if (event.widget == WIDGET_STOP) {
                stop_playback(1);
                set_status("Stopped", 0);
            } else if (event.widget == WIDGET_RESCAN) {
                int keep = playing_index;
                build_playlist(argc, argv, first);
                playing_index = keep;
            } else if (event.widget == WIDGET_VOL_DOWN) change_volume(-5);
            else if (event.widget == WIDGET_VOL_UP) change_volume(5);
        } else if (event.type == GUI_EV_MOUSE) {
            int list_h = win_h - 232;
            if (event.wheel != 0) {
                scroll_row -= event.wheel;
                if (scroll_row < 0) scroll_row = 0;
                if (scroll_row > track_count - 1 && track_count > 0)
                    scroll_row = track_count - 1;
            } else if (event.kind == GUI_MOUSE_DOWN &&
                       (event.buttons & GUI_MOUSE_LEFT)) {
                if (event.y >= 86 && event.y < 98 && event.x >= 16 &&
                    event.x < win_w - 16 && have_source) {
                    seek_fraction((double)(event.x - 16) /
                                  (double)(win_w - 32));
                } else if (event.x >= LIST_X && event.x < LIST_X + win_w - 32 &&
                           event.y >= LIST_Y && event.y < LIST_Y + list_h) {
                    int row = scroll_row + (event.y - LIST_Y) / ROW_H;
                    if (row >= 0 && row < track_count) {
                        long long at = now_ms();
                        selected = row;
                        if (row == last_click_row && at - last_click_ms < 450)
                            start_track(row);
                        last_click_row = row;
                        last_click_ms = at;
                    }
                }
            }
        } else if (event.type == GUI_EV_KEY) {
            if (event.key == GUI_KEY_ESCAPE) done = 1;
            else if (event.key == ' ') toggle_play_pause();
            else if (event.key == GUI_KEY_ENTER) {
                if (selected >= 0) start_track(selected);
            } else if (event.key == 'n' || event.key == 'N') step_track(1);
            else if (event.key == 'p' || event.key == 'P') step_track(-1);
            else if (event.key == '+' || event.key == '=') change_volume(5);
            else if (event.key == '-' || event.key == '_') change_volume(-5);
            else if (event.key == GUI_KEY_DOWN && selected + 1 < track_count)
                selected++;
            else if (event.key == GUI_KEY_UP && selected > 0) selected--;
            else if (event.key == GUI_KEY_PAGE_DOWN) {
                selected += 10;
                if (selected >= track_count) selected = track_count - 1;
            } else if (event.key == GUI_KEY_PAGE_UP) {
                selected -= 10;
                if (selected < 0) selected = 0;
            }
        }
        if (done) break;
        draw_all();
    }
    save_state();
    stop_playback(0);
    if (audio) jap_audio_close(audio);
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
