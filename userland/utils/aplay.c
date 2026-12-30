#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <unistd.h>

struct source {
    FILE *file;
    uint32_t rate;
    uint32_t channels;
    uint32_t bits;
    uint32_t format;
    uint64_t data_left;
    int have_prev;
    double prev[2];
    double next[2];
    int have_next;
    double position;
    int ended;
};

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int parse_wav(struct source *src) {
    uint8_t header[12];
    if (fread(header, 1, sizeof(header), src->file) != sizeof(header) ||
        memcmp(header, "RIFF", 4) != 0 || memcmp(header + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "aplay: not a RIFF/WAVE file (use --raw for raw "
                        "s16le PCM)\n");
        return -1;
    }
    int have_fmt = 0;
    for (;;) {
        uint8_t chunk[8];
        if (fread(chunk, 1, sizeof(chunk), src->file) != sizeof(chunk)) {
            fprintf(stderr, "aplay: truncated WAV, no data chunk\n");
            return -1;
        }
        uint32_t size = read_le32(chunk + 4);
        if (memcmp(chunk, "fmt ", 4) == 0) {
            uint8_t fmt[40];
            uint32_t take = size < sizeof(fmt) ? size : (uint32_t)sizeof(fmt);
            if (size < 16 || fread(fmt, 1, take, src->file) != take) {
                fprintf(stderr, "aplay: truncated WAV fmt chunk\n");
                return -1;
            }
            if (size > take) fseek(src->file, (long)(size - take), SEEK_CUR);
            if (size & 1) fseek(src->file, 1, SEEK_CUR);
            src->format = read_le16(fmt);
            src->channels = read_le16(fmt + 2);
            src->rate = read_le32(fmt + 4);
            src->bits = read_le16(fmt + 14);
            if (src->format == 0xfffe && size >= 40)
                src->format = read_le16(fmt + 24);
            have_fmt = 1;
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (!have_fmt) {
                fprintf(stderr, "aplay: WAV data chunk before fmt chunk\n");
                return -1;
            }
            src->data_left = size;
            return 0;
        } else {
            fseek(src->file, (long)size + (size & 1), SEEK_CUR);
        }
    }
}

static int validate_source(struct source *src) {
    if (src->channels < 1 || src->channels > 2) {
        fprintf(stderr, "aplay: only mono or stereo supported (%u "
                        "channels)\n",
                src->channels);
        return -1;
    }
    if (src->rate < 4000 || src->rate > 192000) {
        fprintf(stderr, "aplay: unsupported sample rate %u\n", src->rate);
        return -1;
    }
    if (src->format == 1) {
        if (src->bits != 8 && src->bits != 16 && src->bits != 24 &&
            src->bits != 32) {
            fprintf(stderr, "aplay: unsupported PCM bit depth %u\n",
                    src->bits);
            return -1;
        }
    } else if (src->format == 3) {
        if (src->bits != 32) {
            fprintf(stderr, "aplay: only 32-bit float WAV supported\n");
            return -1;
        }
    } else {
        fprintf(stderr,
                "aplay: unsupported WAV format %u (need PCM or float32)\n",
                src->format);
        return -1;
    }
    return 0;
}

static int read_input_frame(struct source *src, double out[2]) {
    uint32_t bytes_per_sample = src->bits / 8;
    uint32_t frame_bytes = bytes_per_sample * src->channels;
    if (src->data_left < frame_bytes) return 0;
    uint8_t raw[8];
    if (fread(raw, 1, frame_bytes, src->file) != frame_bytes) return 0;
    src->data_left -= frame_bytes;
    for (uint32_t channel = 0; channel < 2; channel++) {
        uint32_t at = (channel < src->channels ? channel : 0) *
                      bytes_per_sample;
        double value = 0.0;
        if (src->format == 3) {
            uint32_t bits = read_le32(raw + at);
            float sample;
            memcpy(&sample, &bits, sizeof(sample));
            value = sample;
        } else if (src->bits == 8) {
            value = ((int)raw[at] - 128) / 128.0;
        } else if (src->bits == 16) {
            value = (int16_t)read_le16(raw + at) / 32768.0;
        } else if (src->bits == 24) {
            int32_t sample = (int32_t)(raw[at] | (raw[at + 1] << 8) |
                                       (raw[at + 2] << 16));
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

static int next_output_frame(struct source *src, int16_t out[2], int gain) {
    double step = (double)src->rate / (double)JAP_AUDIO_RATE;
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
    for (int channel = 0; channel < 2; channel++) {
        double value = src->prev[channel];
        if (src->have_next)
            value += (src->next[channel] - value) * src->position;
        int32_t sample = (int32_t)(value * 32767.0 * gain / 100);
        if (sample > 32767) sample = 32767;
        if (sample < -32768) sample = -32768;
        out[channel] = (int16_t)sample;
    }
    src->position += step;
    if (src->ended) src->have_prev = 0;
    return 1;
}

static void write_le16(uint8_t *p, uint16_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

static int write_wav_header(FILE *file, uint32_t data_bytes) {
    uint8_t header[44];
    memset(header, 0, sizeof(header));
    memcpy(header, "RIFF", 4);
    write_le32(header + 4, 36 + data_bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    write_le32(header + 16, 16);
    write_le16(header + 20, 1);
    write_le16(header + 22, JAP_AUDIO_CHANNELS);
    write_le32(header + 24, JAP_AUDIO_RATE);
    write_le32(header + 28, JAP_AUDIO_RATE * JAP_AUDIO_FRAME_BYTES);
    write_le16(header + 32, JAP_AUDIO_FRAME_BYTES);
    write_le16(header + 34, 16);
    memcpy(header + 36, "data", 4);
    write_le32(header + 40, data_bytes);
    return fwrite(header, 1, sizeof(header), file) == sizeof(header) ? 0 : -1;
}

static void usage(void) {
    printf("usage: aplay [--gain PERCENT] FILE.wav\n");
    printf("       aplay --raw [--rate HZ] [--channels 1|2] FILE\n");
    printf("       aplay --tone HZ [--seconds N] [--gain PERCENT]\n");
    printf("       aplay --device FILE.wav\n");
    printf("       aplay --null --out OUT.wav [--volume PERCENT] FILE.wav\n");
    printf("  default sink is audiod (mixed with other clients); --device\n");
    printf("  writes straight to %s; --null renders offline to a WAV file\n",
           JAP_AUDIO_DEVICE);
    printf("  with the given volume applied to the samples. WAV input may\n");
    printf("  be PCM 8/16/24/32-bit or float32, mono or stereo, any rate;\n");
    printf("  it is resampled to %d Hz s16le stereo.\n", JAP_AUDIO_RATE);
}

int main(int argc, char **argv) {
    const char *path = NULL;
    const char *out_path = NULL;
    int raw = 0;
    int device = 0;
    int null_sink = 0;
    int gain = 100;
    int volume = 100;
    double tone_hz = 0.0;
    double seconds = 1.0;
    uint32_t raw_rate = JAP_AUDIO_RATE;
    uint32_t raw_channels = 2;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else if (strcmp(argv[i], "--raw") == 0) {
            raw = 1;
        } else if (strcmp(argv[i], "--device") == 0) {
            device = 1;
        } else if (strcmp(argv[i], "--null") == 0) {
            null_sink = 1;
        } else if (strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            out_path = argv[++i];
        } else if (strcmp(argv[i], "--gain") == 0 && i + 1 < argc) {
            gain = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--volume") == 0 && i + 1 < argc) {
            volume = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            raw_rate = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--channels") == 0 && i + 1 < argc) {
            raw_channels = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--tone") == 0 && i + 1 < argc) {
            tone_hz = strtod(argv[++i], NULL);
        } else if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = strtod(argv[++i], NULL);
        } else if (argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "-") != 0) {
            fprintf(stderr, "aplay: unknown argument %s\n", argv[i]);
            usage();
            return 2;
        } else if (!path) {
            path = argv[i];
        } else {
            fprintf(stderr, "aplay: only one input file\n");
            return 2;
        }
    }
    if (gain < 0) gain = 0;
    if (gain > 200) gain = 200;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    if (tone_hz > 0.0 && !null_sink && !device) {
        jap_audio_t *audio = jap_audio_open("aplay", 0, gain);
        if (!audio) {
            fprintf(stderr,
                    "aplay: audiod is not running (%s); start it with "
                    "'audiod --daemonize' or use --device/--null\n",
                    strerror(errno));
            return 1;
        }
        printf("aplay: tone %.0f Hz for %.2f s%s\n", tone_hz, seconds,
               audio->hardware ? "" : " (null sink, no AC97 hardware)");
        int result = jap_audio_tone(audio, tone_hz, (int)(seconds * 1000),
                                    60);
        if (result < 0)
            fprintf(stderr, "aplay: tone failed: %s\n", strerror(errno));
        jap_audio_close(audio);
        return result < 0 ? 1 : 0;
    }
    if (!path && tone_hz <= 0.0) {
        usage();
        return 2;
    }
    struct source src;
    memset(&src, 0, sizeof(src));
    if (tone_hz > 0.0) {
        src.rate = JAP_AUDIO_RATE;
        src.channels = 2;
        src.bits = 16;
        src.format = 1;
    } else {
        src.file = strcmp(path, "-") == 0 ? stdin : fopen(path, "rb");
        if (!src.file) {
            fprintf(stderr, "aplay: cannot open %s: %s\n", path,
                    strerror(errno));
            return 1;
        }
        if (raw) {
            src.rate = raw_rate;
            src.channels = raw_channels;
            src.bits = 16;
            src.format = 1;
            src.data_left = UINT64_MAX;
        } else if (parse_wav(&src) < 0) {
            return 1;
        }
        if (validate_source(&src) < 0) return 1;
    }
    jap_audio_t *audio = NULL;
    int device_fd = -1;
    FILE *out_file = NULL;
    if (null_sink) {
        if (!out_path) {
            fprintf(stderr, "aplay: --null needs --out FILE.wav\n");
            return 2;
        }
        out_file = fopen(out_path, "wb");
        if (!out_file) {
            fprintf(stderr, "aplay: cannot open %s: %s\n", out_path,
                    strerror(errno));
            return 1;
        }
        write_wav_header(out_file, 0);
    } else if (device) {
        device_fd = open(JAP_AUDIO_DEVICE, O_WRONLY);
        if (device_fd < 0) {
            fprintf(stderr,
                    "aplay: no audio hardware: cannot open %s: %s\n",
                    JAP_AUDIO_DEVICE, strerror(errno));
            return 1;
        }
    } else {
        audio = jap_audio_open("aplay", 0, gain);
        if (!audio) {
            fprintf(stderr,
                    "aplay: audiod is not running (%s); start it with "
                    "'audiod --daemonize', or use --device for direct "
                    "playback or --null --out to render offline\n",
                    strerror(errno));
            return 1;
        }
        if (!audio->hardware)
            printf("aplay: audiod has no AC97 hardware, playing to null "
                   "sink\n");
    }
    static int16_t frames[JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_CHANNELS];
    uint64_t total_frames = 0;
    int failed = 0;
    if (tone_hz > 0.0) {
        uint32_t total = (uint32_t)(seconds * JAP_AUDIO_RATE);
        double phase = 0.0;
        double step = 2.0 * 3.141592653589793 * tone_hz / JAP_AUDIO_RATE;
        uint32_t done = 0;
        while (done < total && !failed) {
            uint32_t chunk = total - done;
            if (chunk > JAP_AUDIO_CHUNK_FRAMES) chunk = JAP_AUDIO_CHUNK_FRAMES;
            for (uint32_t i = 0; i < chunk; i++) {
                int32_t sample = (int32_t)(sin(phase) * 18000.0);
                frames[i * 2] = (int16_t)sample;
                frames[i * 2 + 1] = (int16_t)sample;
                phase += step;
                if (phase > 2.0 * 3.141592653589793)
                    phase -= 2.0 * 3.141592653589793;
            }
            if (null_sink) {
                for (uint32_t i = 0; i < chunk * 2; i++)
                    frames[i] = (int16_t)(frames[i] * gain / 100 * volume /
                                          100);
                if (fwrite(frames, JAP_AUDIO_FRAME_BYTES, chunk, out_file) !=
                    chunk)
                    failed = 1;
            } else {
                for (uint32_t i = 0; i < chunk * 2; i++)
                    frames[i] = (int16_t)(frames[i] * gain / 100);
                size_t bytes = (size_t)chunk * JAP_AUDIO_FRAME_BYTES;
                size_t sent = 0;
                while (sent < bytes) {
                    size_t take = bytes - sent;
                    if (take > 4096) take = 4096;
                    ssize_t written =
                        write(device_fd, (uint8_t *)frames + sent, take);
                    if (written <= 0) {
                        failed = 1;
                        break;
                    }
                    sent += (size_t)written;
                }
            }
            done += chunk;
            total_frames += chunk;
        }
    } else {
        int stream_gain = null_sink ? gain * volume / 100 : gain;
        for (;;) {
            uint32_t chunk = 0;
            while (chunk < JAP_AUDIO_CHUNK_FRAMES &&
                   next_output_frame(&src, frames + chunk * 2,
                                     audio ? 100 : stream_gain))
                chunk++;
            if (chunk == 0) break;
            if (audio) {
                if (jap_audio_write(audio, frames, chunk) < 0) {
                    fprintf(stderr, "aplay: playback failed: %s\n",
                            strerror(errno));
                    failed = 1;
                    break;
                }
            } else if (null_sink) {
                if (fwrite(frames, JAP_AUDIO_FRAME_BYTES, chunk, out_file) !=
                    chunk) {
                    fprintf(stderr, "aplay: write to %s failed\n", out_path);
                    failed = 1;
                    break;
                }
            } else {
                size_t bytes = (size_t)chunk * JAP_AUDIO_FRAME_BYTES;
                size_t sent = 0;
                while (sent < bytes) {
                    size_t take = bytes - sent;
                    if (take > 4096) take = 4096;
                    ssize_t written =
                        write(device_fd, (uint8_t *)frames + sent, take);
                    if (written <= 0) {
                        fprintf(stderr, "aplay: write to %s failed: %s\n",
                                JAP_AUDIO_DEVICE, strerror(errno));
                        failed = 1;
                        break;
                    }
                    sent += (size_t)written;
                }
                if (failed) break;
            }
            total_frames += chunk;
        }
    }
    if (audio) jap_audio_close(audio);
    if (device_fd >= 0) close(device_fd);
    if (src.file && src.file != stdin) fclose(src.file);
    if (out_file) {
        uint32_t data_bytes =
            (uint32_t)(total_frames * JAP_AUDIO_FRAME_BYTES);
        fseek(out_file, 0, SEEK_SET);
        write_wav_header(out_file, data_bytes);
        fclose(out_file);
        printf("aplay: rendered %llu frames to %s at volume %d%%\n",
               (unsigned long long)total_frames, out_path, volume);
    } else if (!failed) {
        printf("aplay: played %llu frames (%.2f s)\n",
               (unsigned long long)total_frames,
               (double)total_frames / JAP_AUDIO_RATE);
    }
    return failed ? 1 : 0;
}
