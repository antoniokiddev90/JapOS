#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>

static void usage(void) {
    printf("usage: mixer [list]\n");
    printf("       mixer master <0-100> | mixer mute | mixer unmute\n");
    printf("       mixer client <id> gain <0-200>\n");
    printf("       mixer client <id> mute | mixer client <id> unmute\n");
    printf("  shows audiod master volume and every connected client\n");
}

static int list(jap_audio_t *audio) {
    struct jap_audio_status status;
    if (jap_audio_status(audio, &status) < 0) {
        fprintf(stderr, "mixer: status failed: %s\n", strerror(errno));
        return 1;
    }
    printf("master: %u%%%s  output: %s  format: s16le stereo %u Hz\n",
           status.master_percent, status.muted ? " (muted)" : "",
           status.hardware ? JAP_AUDIO_DEVICE : "null sink (no AC97)",
           status.rate);
    printf("frames played: %llu  dropped: %llu  device errors: %u\n",
           (unsigned long long)status.frames_played,
           (unsigned long long)status.frames_dropped, status.device_errors);
    if (status.client_count == 0) {
        printf("clients: none\n");
        return 0;
    }
    printf("%-6s %-24s %-8s %-6s %-8s %-8s %s\n", "id", "name", "gain",
           "muted", "queued", "dropped", "kind");
    for (uint32_t i = 0; i < status.client_count; i++) {
        struct jap_audio_client_info *info = &status.clients[i];
        printf("%-6u %-24s %-8u %-6s %-8u %-8u %s\n", info->client_id,
               info->name, info->gain_percent, info->muted ? "yes" : "no",
               info->queued_frames, info->dropped_frames,
               info->control ? "control" : "playback");
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    jap_audio_t *audio = jap_audio_open("mixer", JAP_AUDIO_CONTROL, 100);
    if (!audio) {
        fprintf(stderr,
                "mixer: audiod is not running (%s); start it with "
                "'audiod --daemonize'\n",
                strerror(errno));
        return 1;
    }
    int result = 0;
    if (argc < 2 || strcmp(argv[1], "list") == 0) {
        result = list(audio);
    } else if (strcmp(argv[1], "master") == 0 && argc > 2) {
        long value = strtol(argv[2], NULL, 10);
        if (value < 0 || value > 100) {
            fprintf(stderr, "mixer: master percent must be 0 to 100\n");
            result = 2;
        } else if (jap_audio_set_master(audio, (int)value) < 0) {
            fprintf(stderr, "mixer: set master failed: %s\n", strerror(errno));
            result = 1;
        } else {
            printf("master: %ld%%%s\n", value,
                   audio->muted ? " (muted)" : "");
        }
    } else if (strcmp(argv[1], "mute") == 0 ||
               strcmp(argv[1], "unmute") == 0) {
        int muted = strcmp(argv[1], "mute") == 0;
        if (jap_audio_set_mute(audio, muted) < 0) {
            fprintf(stderr, "mixer: mute failed: %s\n", strerror(errno));
            result = 1;
        } else {
            printf("master: %u%%%s\n", audio->master_percent,
                   muted ? " (muted)" : "");
        }
    } else if (strcmp(argv[1], "client") == 0 && argc > 3) {
        uint32_t id = (uint32_t)strtoul(argv[2], NULL, 10);
        if (strcmp(argv[3], "gain") == 0 && argc > 4) {
            long value = strtol(argv[4], NULL, 10);
            if (value < 0 || value > 200) {
                fprintf(stderr, "mixer: client gain must be 0 to 200\n");
                result = 2;
            } else if (jap_audio_set_client_gain(audio, id, (int)value) < 0) {
                fprintf(stderr, "mixer: set client gain failed: %s\n",
                        strerror(errno));
                result = 1;
            } else {
                printf("client %u gain: %ld%%\n", id, value);
            }
        } else if (strcmp(argv[3], "mute") == 0 ||
                   strcmp(argv[3], "unmute") == 0) {
            int muted = strcmp(argv[3], "mute") == 0;
            if (jap_audio_set_client_mute(audio, id, muted) < 0) {
                fprintf(stderr, "mixer: set client mute failed: %s\n",
                        strerror(errno));
                result = 1;
            } else {
                printf("client %u: %s\n", id, muted ? "muted" : "unmuted");
            }
        } else {
            usage();
            result = 2;
        }
    } else {
        usage();
        result = 2;
    }
    jap_audio_close(audio);
    return result;
}
