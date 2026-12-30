#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>

static void usage(void) {
    printf("usage: volume [status]\n");
    printf("       volume <0-100> | volume +<n> | volume -<n>\n");
    printf("       volume mute | volume unmute | volume toggle\n");
    printf("       volume test [frequency] [milliseconds]\n");
    printf("       volume --hw status | volume --hw <0-100> | volume --hw "
           "mute | volume --hw unmute\n");
    printf("  master volume lives in audiod and scales the mixed samples;\n");
    printf("  --hw talks to the AC97 codec mixer in %s directly and "
           "bypasses audiod\n",
           JAP_AUDIO_DEVICE);
}

static int print_status(jap_audio_t *audio) {
    struct jap_audio_status status;
    if (jap_audio_status(audio, &status) < 0) {
        fprintf(stderr, "volume: status failed: %s\n", strerror(errno));
        return 1;
    }
    printf("volume: %u%%%s\n", status.master_percent,
           status.muted ? " (muted)" : "");
    printf("output: %s\n",
           status.hardware ? JAP_AUDIO_DEVICE : "null sink (no AC97 hardware)");
    printf("format: s16le stereo %u Hz, clients: %u (%u playing)\n",
           status.rate, status.client_count, status.active_clients);
    printf("frames played: %llu, dropped: %llu, device errors: %u\n",
           (unsigned long long)status.frames_played,
           (unsigned long long)status.frames_dropped, status.device_errors);
    return 0;
}

static int hw_main(int argc, char **argv, int index) {
    if (index >= argc || strcmp(argv[index], "status") == 0) {
        char line[256];
        if (jap_audio_hw_query(line, sizeof(line)) < 0) {
            fprintf(stderr, "volume: cannot query %s: %s\n",
                    JAP_AUDIO_DEVICE, strerror(errno));
            return 1;
        }
        printf("volume: codec %s", line);
        if (!strchr(line, '\n')) printf("\n");
        return 0;
    }
    if (strcmp(argv[index], "mute") == 0 ||
        strcmp(argv[index], "unmute") == 0) {
        int muted = strcmp(argv[index], "mute") == 0;
        if (jap_audio_hw_set_mute(muted) < 0) {
            fprintf(stderr, "volume: codec mute failed: %s\n",
                    strerror(errno));
            return 1;
        }
        printf("volume: codec %s\n", muted ? "muted" : "unmuted");
        return 0;
    }
    char *end = NULL;
    long value = strtol(argv[index], &end, 10);
    if (!end || *end || value < 0 || value > 100) {
        fprintf(stderr, "volume: expected a percent from 0 to 100\n");
        return 2;
    }
    if (jap_audio_hw_set_volume((int)value) < 0) {
        fprintf(stderr, "volume: codec volume failed: %s\n", strerror(errno));
        return 1;
    }
    printf("volume: codec volume %ld%% (audiod pins this to 100%% on "
           "startup; master volume is separate)\n",
           value);
    return 0;
}

int main(int argc, char **argv) {
    int index = 1;
    if (index < argc && strcmp(argv[index], "--hw") == 0)
        return hw_main(argc, argv, index + 1);
    if (index < argc && strcmp(argv[index], "--help") == 0) {
        usage();
        return 0;
    }
    jap_audio_t *audio = jap_audio_open("volume", JAP_AUDIO_CONTROL, 100);
    if (!audio) {
        fprintf(stderr,
                "volume: audiod is not running (%s); start it with "
                "'audiod --daemonize' or use 'volume --hw status'\n",
                strerror(errno));
        return 1;
    }
    int result = 0;
    if (index >= argc || strcmp(argv[index], "status") == 0) {
        result = print_status(audio);
    } else if (strcmp(argv[index], "mute") == 0 ||
               strcmp(argv[index], "unmute") == 0 ||
               strcmp(argv[index], "toggle") == 0) {
        int muted;
        if (strcmp(argv[index], "toggle") == 0) {
            struct jap_audio_status status;
            if (jap_audio_status(audio, &status) < 0) {
                fprintf(stderr, "volume: status failed: %s\n",
                        strerror(errno));
                jap_audio_close(audio);
                return 1;
            }
            muted = !status.muted;
        } else {
            muted = strcmp(argv[index], "mute") == 0;
        }
        if (jap_audio_set_mute(audio, muted) < 0) {
            fprintf(stderr, "volume: mute failed: %s\n", strerror(errno));
            result = 1;
        } else {
            printf("volume: %u%%%s\n", audio->master_percent,
                   muted ? " (muted)" : "");
        }
    } else if (strcmp(argv[index], "test") == 0) {
        double frequency = index + 1 < argc ? strtod(argv[index + 1], NULL)
                                            : 440.0;
        int milliseconds = index + 2 < argc ? atoi(argv[index + 2]) : 700;
        jap_audio_t *tone = jap_audio_open("volume-test", 0, 100);
        if (!tone) {
            fprintf(stderr, "volume: cannot open audio stream: %s\n",
                    strerror(errno));
            result = 1;
        } else {
            printf("volume: playing %.0f Hz test tone for %d ms at master "
                   "%u%%%s%s\n",
                   frequency, milliseconds, tone->master_percent,
                   tone->muted ? " (muted)" : "",
                   tone->hardware ? "" : " (null sink, no AC97 hardware)");
            if (jap_audio_tone(tone, frequency, milliseconds, 60) < 0) {
                fprintf(stderr, "volume: test tone failed: %s\n",
                        strerror(errno));
                result = 1;
            }
            jap_audio_close(tone);
        }
    } else {
        char *end = NULL;
        long value = strtol(argv[index], &end, 10);
        if (!end || *end) {
            fprintf(stderr, "volume: unknown argument %s\n", argv[index]);
            usage();
            result = 2;
        } else {
            long target = value;
            if (argv[index][0] == '+' || argv[index][0] == '-') {
                struct jap_audio_status status;
                if (jap_audio_status(audio, &status) < 0) {
                    fprintf(stderr, "volume: status failed: %s\n",
                            strerror(errno));
                    jap_audio_close(audio);
                    return 1;
                }
                target = (long)status.master_percent + value;
            }
            if (target < 0) target = 0;
            if (target > 100) target = 100;
            if (jap_audio_set_master(audio, (int)target) < 0) {
                fprintf(stderr, "volume: set failed: %s\n", strerror(errno));
                result = 1;
            } else {
                printf("volume: %ld%%%s\n", target,
                       audio->muted ? " (muted)" : "");
            }
        }
    }
    jap_audio_close(audio);
    return result;
}
