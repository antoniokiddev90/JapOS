#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/ipc.h>
#include <time.h>
#include <unistd.h>

#define STATE_PATH "/etc/audiod.conf"
#define REOPEN_INTERVAL_MS 2000

struct client {
    int fd;
    int used;
    uint32_t id;
    uint32_t gain_percent;
    uint32_t muted;
    uint32_t control;
    uint32_t dropped_frames;
    char name[JAP_AUDIO_NAME_MAX];
    int16_t ring[JAP_AUDIO_RING_FRAMES * JAP_AUDIO_CHANNELS];
    uint32_t head;
    uint32_t count;
};

static struct client clients[JAP_AUDIO_MAX_CLIENTS];
static int listen_fd = -1;
static int device_fd = -1;
static int force_null;
static int hardware;
static uint32_t master_percent = 80;
static uint32_t master_muted;
static uint32_t next_client_id = 1;
static uint64_t frames_played;
static uint64_t frames_dropped;
static uint64_t periods_written;
static uint32_t device_errors;
static int capture_fd = -1;
static volatile sig_atomic_t stop_requested;
static int64_t next_reopen_ms;
static int tail_periods;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_signal(int signum) {
    (void)signum;
    stop_requested = 1;
}

static void load_state(void) {
    FILE *file = fopen(STATE_PATH, "r");
    if (!file) return;
    char line[128];
    while (fgets(line, sizeof(line), file)) {
        int value;
        if (sscanf(line, "master_percent=%d", &value) == 1) {
            if (value < 0) value = 0;
            if (value > 100) value = 100;
            master_percent = (uint32_t)value;
        } else if (sscanf(line, "muted=%d", &value) == 1) {
            master_muted = value ? 1 : 0;
        }
    }
    fclose(file);
}

static void save_state(void) {
    FILE *file = fopen(STATE_PATH, "w");
    if (!file) return;
    fprintf(file, "master_percent=%u\nmuted=%u\n", master_percent,
            master_muted);
    fclose(file);
    sync();
}

static void open_device(void) {
    if (force_null || device_fd >= 0) return;
    int fd = open(JAP_AUDIO_DEVICE, O_RDWR | O_NONBLOCK);
    if (fd < 0) {
        hardware = 0;
        next_reopen_ms = now_ms() + REOPEN_INTERVAL_MS;
        return;
    }
    device_fd = fd;
    hardware = 1;
    jap_audio_hw_set_volume(100);
    jap_audio_hw_set_mute(0);
    printf("audiod: %s present, codec volume pinned to 100%%, master "
           "volume is applied in the mixer\n",
           JAP_AUDIO_DEVICE);
    fflush(stdout);
}

static void close_device(const char *reason) {
    if (device_fd >= 0) close(device_fd);
    device_fd = -1;
    if (hardware)
        printf("audiod: %s lost (%s), running as null sink\n",
               JAP_AUDIO_DEVICE, reason);
    fflush(stdout);
    hardware = 0;
    next_reopen_ms = now_ms() + REOPEN_INTERVAL_MS;
}

static int send_reply(struct client *client, uint16_t op, uint32_t arg0,
                      uint32_t arg1, const void *payload, uint32_t length) {
    static uint8_t buffer[sizeof(struct jap_audio_msg) +
                          sizeof(struct jap_audio_status)];
    struct jap_audio_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = JAP_AUDIO_MAGIC;
    msg.op = op;
    msg.arg0 = arg0;
    msg.arg1 = arg1;
    msg.length = length;
    memcpy(buffer, &msg, sizeof(msg));
    if (payload && length) memcpy(buffer + sizeof(msg), payload, length);
    ssize_t sent = ipc_send(client->fd, buffer, sizeof(msg) + length, 0);
    return sent == (ssize_t)(sizeof(msg) + length) ? 0 : -1;
}

static int send_ok(struct client *client) {
    return send_reply(client, JAP_AUDIO_OP_OK, master_percent, master_muted,
                      NULL, 0);
}

static int send_error(struct client *client, int error) {
    return send_reply(client, JAP_AUDIO_OP_ERROR, (uint32_t)error, 0, NULL, 0);
}

static struct client *find_client(uint32_t id) {
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
        if (clients[i].used && clients[i].fd >= 0 && clients[i].id == id)
            return &clients[i];
    }
    return NULL;
}

static void drop_client(struct client *client) {
    if (client->fd >= 0) close(client->fd);
    client->fd = -1;
    if (client->control || client->count == 0) {
        memset(client, 0, sizeof(*client));
        client->fd = -1;
    }
}

static void accept_client(void) {
    int fd = ipc_accept(listen_fd, 0);
    if (fd < 0) return;
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
        if (!clients[i].used) {
            memset(&clients[i], 0, sizeof(clients[i]));
            clients[i].used = 1;
            clients[i].fd = fd;
            clients[i].id = next_client_id++;
            clients[i].gain_percent = 100;
            strncpy(clients[i].name, "pending",
                    sizeof(clients[i].name) - 1);
            return;
        }
    }
    close(fd);
}

static void handle_hello(struct client *client, const uint8_t *payload,
                         uint32_t length) {
    struct jap_audio_hello hello;
    memset(&hello, 0, sizeof(hello));
    if (length > sizeof(hello)) length = sizeof(hello);
    if (length) memcpy(&hello, payload, length);
    hello.name[sizeof(hello.name) - 1] = 0;
    if (hello.name[0])
        strncpy(client->name, hello.name, sizeof(client->name) - 1);
    client->gain_percent = hello.gain_percent > 200 ? 200 : hello.gain_percent;
    client->control = hello.flags & JAP_AUDIO_CONTROL ? 1 : 0;
    struct jap_audio_welcome welcome;
    memset(&welcome, 0, sizeof(welcome));
    welcome.client_id = client->id;
    welcome.rate = JAP_AUDIO_RATE;
    welcome.hardware = hardware ? 1 : 0;
    welcome.master_percent = master_percent;
    welcome.muted = master_muted;
    welcome.period_frames = JAP_AUDIO_PERIOD_FRAMES;
    welcome.ring_frames = JAP_AUDIO_RING_FRAMES;
    send_reply(client, JAP_AUDIO_OP_WELCOME, 0, 0, &welcome, sizeof(welcome));
}

static void handle_pcm(struct client *client, const uint8_t *payload,
                       uint32_t length) {
    if (client->control) {
        send_error(client, EPERM);
        return;
    }
    uint32_t frames = length / JAP_AUDIO_FRAME_BYTES;
    const int16_t *samples = (const int16_t *)payload;
    uint32_t accepted = 0;
    for (uint32_t i = 0; i < frames; i++) {
        if (client->count >= JAP_AUDIO_RING_FRAMES) break;
        uint32_t at = (client->head + client->count) % JAP_AUDIO_RING_FRAMES;
        client->ring[at * 2] = samples[i * 2];
        client->ring[at * 2 + 1] = samples[i * 2 + 1];
        client->count++;
        accepted++;
    }
    uint32_t dropped = frames - accepted;
    client->dropped_frames += dropped;
    frames_dropped += dropped;
    tail_periods = 2;
    send_reply(client, JAP_AUDIO_OP_ACK, client->count,
               client->dropped_frames, NULL, 0);
}

static void handle_status(struct client *client) {
    struct jap_audio_status status;
    memset(&status, 0, sizeof(status));
    status.hardware = hardware ? 1 : 0;
    status.rate = JAP_AUDIO_RATE;
    status.master_percent = master_percent;
    status.muted = master_muted;
    status.frames_played = frames_played;
    status.frames_dropped = frames_dropped;
    status.periods_written = periods_written;
    status.device_errors = device_errors;
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
        if (!clients[i].used) continue;
        struct jap_audio_client_info *info =
            &status.clients[status.client_count];
        info->client_id = clients[i].id;
        info->gain_percent = clients[i].gain_percent;
        info->muted = clients[i].muted;
        info->queued_frames = clients[i].count;
        info->dropped_frames = clients[i].dropped_frames;
        info->control = clients[i].control;
        strncpy(info->name, clients[i].name, sizeof(info->name) - 1);
        if (clients[i].fd < 0) {
            size_t at = strlen(info->name);
            strncpy(info->name + at, " (draining)",
                    sizeof(info->name) - 1 - at);
        }
        status.client_count++;
        if (!clients[i].control && clients[i].count > 0)
            status.active_clients++;
    }
    send_reply(client, JAP_AUDIO_OP_STATUS, 0, 0, &status, sizeof(status));
}

static void handle_message(struct client *client) {
    static uint8_t buffer[sizeof(struct jap_audio_msg) +
                          JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_FRAME_BYTES];
    ssize_t got = ipc_recv(client->fd, buffer, sizeof(buffer), IPC_MSG_DONTWAIT);
    if (got == 0) {
        drop_client(client);
        return;
    }
    if (got < 0) {
        if (errno != EAGAIN && errno != EINTR) drop_client(client);
        return;
    }
    if ((size_t)got < sizeof(struct jap_audio_msg)) {
        send_error(client, EPROTO);
        return;
    }
    struct jap_audio_msg msg;
    memcpy(&msg, buffer, sizeof(msg));
    if (msg.magic != JAP_AUDIO_MAGIC ||
        msg.length > (uint32_t)got - sizeof(msg)) {
        send_error(client, EPROTO);
        return;
    }
    const uint8_t *payload = buffer + sizeof(msg);
    switch (msg.op) {
    case JAP_AUDIO_OP_HELLO:
        handle_hello(client, payload, msg.length);
        break;
    case JAP_AUDIO_OP_PCM:
        handle_pcm(client, payload, msg.length);
        break;
    case JAP_AUDIO_OP_SET_GAIN:
        client->gain_percent = msg.arg0 > 200 ? 200 : msg.arg0;
        send_ok(client);
        break;
    case JAP_AUDIO_OP_SET_MASTER:
        master_percent = msg.arg0 > 100 ? 100 : msg.arg0;
        save_state();
        send_ok(client);
        break;
    case JAP_AUDIO_OP_SET_MUTE:
        master_muted = msg.arg0 ? 1 : 0;
        save_state();
        send_ok(client);
        break;
    case JAP_AUDIO_OP_SET_CLIENT_GAIN: {
        struct client *target = find_client(msg.arg0);
        if (!target) {
            send_error(client, ESRCH);
            break;
        }
        target->gain_percent = msg.arg1 > 200 ? 200 : msg.arg1;
        send_ok(client);
        break;
    }
    case JAP_AUDIO_OP_SET_CLIENT_MUTE: {
        struct client *target = find_client(msg.arg0);
        if (!target) {
            send_error(client, ESRCH);
            break;
        }
        target->muted = msg.arg1 ? 1 : 0;
        send_ok(client);
        break;
    }
    case JAP_AUDIO_OP_GET_STATUS:
        handle_status(client);
        break;
    case JAP_AUDIO_OP_FLUSH:
        client->head = 0;
        client->count = 0;
        send_ok(client);
        break;
    default:
        send_error(client, ENOSYS);
        break;
    }
}

static int any_queued(void) {
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
        if (clients[i].used && clients[i].count > 0) return 1;
    }
    return 0;
}

static void mix_period(int16_t *out) {
    static int32_t mix[JAP_AUDIO_PERIOD_FRAMES * JAP_AUDIO_CHANNELS];
    memset(mix, 0, sizeof(mix));
    for (int c = 0; c < JAP_AUDIO_MAX_CLIENTS; c++) {
        struct client *client = &clients[c];
        if (!client->used || client->count == 0) continue;
        uint32_t take = client->count;
        if (take > JAP_AUDIO_PERIOD_FRAMES) take = JAP_AUDIO_PERIOD_FRAMES;
        if (!client->muted && client->gain_percent > 0) {
            for (uint32_t i = 0; i < take; i++) {
                uint32_t at = (client->head + i) % JAP_AUDIO_RING_FRAMES;
                mix[i * 2] += (int32_t)client->ring[at * 2] *
                              (int32_t)client->gain_percent / 100;
                mix[i * 2 + 1] += (int32_t)client->ring[at * 2 + 1] *
                                  (int32_t)client->gain_percent / 100;
            }
        }
        client->head = (client->head + take) % JAP_AUDIO_RING_FRAMES;
        client->count -= take;
        if (client->count == 0 && client->fd < 0) {
            memset(client, 0, sizeof(*client));
            client->fd = -1;
        }
    }
    int32_t master = master_muted ? 0 : (int32_t)master_percent;
    for (int i = 0; i < JAP_AUDIO_PERIOD_FRAMES * JAP_AUDIO_CHANNELS; i++) {
        int32_t value = mix[i] * master / 100;
        if (value > 32767) value = 32767;
        if (value < -32768) value = -32768;
        out[i] = (int16_t)value;
    }
}

static void play_period(void) {
    static int16_t period[JAP_AUDIO_PERIOD_FRAMES * JAP_AUDIO_CHANNELS];
    mix_period(period);
    size_t bytes = sizeof(period);
    if (capture_fd >= 0) {
        ssize_t written = write(capture_fd, period, bytes);
        (void)written;
    }
    if (device_fd >= 0) {
        ssize_t written = write(device_fd, period, bytes);
        if (written != (ssize_t)bytes) {
            device_errors++;
            close_device(strerror(errno));
        }
    }
    frames_played += JAP_AUDIO_PERIOD_FRAMES;
    periods_written++;
    if (!any_queued() && tail_periods > 0) tail_periods--;
}

static void drain_device_status(void) {
    if (device_fd < 0) return;
    char buffer[256];
    while (read(device_fd, buffer, sizeof(buffer)) > 0) {
    }
}

static void usage(void) {
    printf("usage: audiod [--foreground] [--daemonize] [--null] "
           "[--capture FILE] [--volume PERCENT] [--muted|--unmuted]\n");
    printf("  mixes client PCM from IPC service \"%s\" to %s "
           "(s16le stereo %d Hz)\n",
           JAP_AUDIO_SERVICE, JAP_AUDIO_DEVICE, JAP_AUDIO_RATE);
    printf("  --null forces the null sink even when hardware exists\n");
    printf("  --capture writes the exact mixed s16le stream to FILE\n");
}

int main(int argc, char **argv) {
    int daemonize = 0;
    const char *capture_path = NULL;
    int volume_override = -1;
    int muted_override = -1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--foreground") == 0) {
            daemonize = 0;
        } else if (strcmp(argv[i], "--daemonize") == 0) {
            daemonize = 1;
        } else if (strcmp(argv[i], "--null") == 0) {
            force_null = 1;
        } else if (strcmp(argv[i], "--capture") == 0 && i + 1 < argc) {
            capture_path = argv[++i];
        } else if (strcmp(argv[i], "--volume") == 0 && i + 1 < argc) {
            volume_override = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--muted") == 0) {
            muted_override = 1;
        } else if (strcmp(argv[i], "--unmuted") == 0) {
            muted_override = 0;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else {
            fprintf(stderr, "audiod: unknown argument %s\n", argv[i]);
            usage();
            return 2;
        }
    }
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) clients[i].fd = -1;
    load_state();
    if (volume_override >= 0) {
        if (volume_override > 100) volume_override = 100;
        master_percent = (uint32_t)volume_override;
    }
    if (muted_override >= 0) master_muted = (uint32_t)muted_override;
    if (capture_path) {
        capture_fd = open(capture_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (capture_fd < 0) {
            fprintf(stderr, "audiod: cannot open capture %s: %s\n",
                    capture_path, strerror(errno));
            return 1;
        }
    }
    listen_fd = ipc_create(JAP_AUDIO_SERVICE, IPC_PUBLIC);
    if (listen_fd < 0) {
        if (errno == EADDRINUSE)
            fprintf(stderr, "audiod: already running (IPC service \"%s\" "
                            "exists)\n",
                    JAP_AUDIO_SERVICE);
        else
            fprintf(stderr, "audiod: cannot create IPC service \"%s\": %s\n",
                    JAP_AUDIO_SERVICE, strerror(errno));
        return 1;
    }
    open_device();
    if (daemonize) {
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "audiod: fork failed: %s\n", strerror(errno));
            return 1;
        }
        if (pid > 0) {
            printf("audiod: started as pid %d\n", (int)pid);
            return 0;
        }
        setsid();
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    printf("audiod: service \"%s\" ready, hardware=%s master=%u%% muted=%u\n",
           JAP_AUDIO_SERVICE, hardware ? JAP_AUDIO_DEVICE : "none (null sink)",
           master_percent, master_muted);
    fflush(stdout);
    int64_t period_us =
        (int64_t)JAP_AUDIO_PERIOD_FRAMES * 1000000 / JAP_AUDIO_RATE;
    int64_t next_period_us = now_ms() * 1000;
    while (!stop_requested) {
        int playing = any_queued() || tail_periods > 0;
        int64_t now = now_ms();
        int timeout;
        if (playing) {
            int64_t wait_us = next_period_us - now * 1000;
            timeout = wait_us <= 0 ? 0 : (int)((wait_us + 999) / 1000);
        } else {
            timeout = 50;
            next_period_us = now * 1000;
        }
        struct pollfd fds[JAP_AUDIO_MAX_CLIENTS + 1];
        int slot_of[JAP_AUDIO_MAX_CLIENTS + 1];
        int count = 0;
        fds[count].fd = listen_fd;
        fds[count].events = POLLIN;
        fds[count].revents = 0;
        slot_of[count] = -1;
        count++;
        for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
            if (!clients[i].used || clients[i].fd < 0) continue;
            fds[count].fd = clients[i].fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            slot_of[count] = i;
            count++;
        }
        int ready = poll(fds, (nfds_t)count, timeout);
        if (ready > 0) {
            for (int i = 0; i < count; i++) {
                if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                    continue;
                if (slot_of[i] < 0) {
                    accept_client();
                } else if (clients[slot_of[i]].fd == fds[i].fd) {
                    handle_message(&clients[slot_of[i]]);
                }
            }
        }
        now = now_ms();
        if (device_fd < 0 && !force_null && now >= next_reopen_ms)
            open_device();
        if ((any_queued() || tail_periods > 0) &&
            now * 1000 >= next_period_us) {
            play_period();
            drain_device_status();
            next_period_us += period_us;
            if (next_period_us < now * 1000 - period_us * 4)
                next_period_us = now * 1000;
        }
    }
    printf("audiod: stopping, frames_played=%llu frames_dropped=%llu "
           "periods=%llu device_errors=%u\n",
           (unsigned long long)frames_played,
           (unsigned long long)frames_dropped,
           (unsigned long long)periods_written, device_errors);
    fflush(stdout);
    for (int i = 0; i < JAP_AUDIO_MAX_CLIENTS; i++) {
        if (clients[i].fd >= 0) close(clients[i].fd);
    }
    if (device_fd >= 0) close(device_fd);
    if (capture_fd >= 0) close(capture_fd);
    close(listen_fd);
    return 0;
}
