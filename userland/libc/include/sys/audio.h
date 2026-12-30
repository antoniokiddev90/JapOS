#ifndef SYS_AUDIO_H
#define SYS_AUDIO_H

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/types.h>
#include <unistd.h>

#define JAP_AUDIO_SERVICE "audiod"
#define JAP_AUDIO_DEVICE "/dev/ac97"
#define JAP_AUDIO_RATE 48000
#define JAP_AUDIO_CHANNELS 2
#define JAP_AUDIO_FRAME_BYTES 4
#define JAP_AUDIO_PERIOD_FRAMES 1024
#define JAP_AUDIO_RING_FRAMES 16384
#define JAP_AUDIO_CHUNK_FRAMES 2048
#define JAP_AUDIO_MAX_CLIENTS 16
#define JAP_AUDIO_NAME_MAX 32
#define JAP_AUDIO_MAGIC 0x4a415031U
#define JAP_AUDIO_CONTROL 1
#define JAP_AUDIO_HW_MAGIC "JAPAC97\001"
#define JAP_AUDIO_HW_SET_VOLUME 1
#define JAP_AUDIO_HW_SET_MUTE 2
#define JAP_AUDIO_HW_QUERY 3

enum jap_audio_op {
    JAP_AUDIO_OP_HELLO = 1,
    JAP_AUDIO_OP_WELCOME = 2,
    JAP_AUDIO_OP_PCM = 3,
    JAP_AUDIO_OP_ACK = 4,
    JAP_AUDIO_OP_SET_GAIN = 5,
    JAP_AUDIO_OP_SET_MASTER = 6,
    JAP_AUDIO_OP_SET_MUTE = 7,
    JAP_AUDIO_OP_GET_STATUS = 8,
    JAP_AUDIO_OP_STATUS = 9,
    JAP_AUDIO_OP_FLUSH = 10,
    JAP_AUDIO_OP_OK = 11,
    JAP_AUDIO_OP_ERROR = 12,
    JAP_AUDIO_OP_SET_CLIENT_GAIN = 13,
    JAP_AUDIO_OP_SET_CLIENT_MUTE = 14
};

struct jap_audio_msg {
    uint32_t magic;
    uint16_t op;
    uint16_t flags;
    uint32_t seq;
    uint32_t arg0;
    uint32_t arg1;
    uint32_t length;
};

struct jap_audio_hello {
    char name[JAP_AUDIO_NAME_MAX];
    uint32_t gain_percent;
    uint32_t flags;
};

struct jap_audio_welcome {
    uint32_t client_id;
    uint32_t rate;
    uint32_t hardware;
    uint32_t master_percent;
    uint32_t muted;
    uint32_t period_frames;
    uint32_t ring_frames;
};

struct jap_audio_client_info {
    uint32_t client_id;
    uint32_t gain_percent;
    uint32_t muted;
    uint32_t queued_frames;
    uint32_t dropped_frames;
    uint32_t control;
    char name[JAP_AUDIO_NAME_MAX];
};

struct jap_audio_status {
    uint32_t hardware;
    uint32_t rate;
    uint32_t master_percent;
    uint32_t muted;
    uint32_t client_count;
    uint32_t active_clients;
    uint64_t frames_played;
    uint64_t frames_dropped;
    uint64_t periods_written;
    uint32_t device_errors;
    uint32_t reserved;
    struct jap_audio_client_info clients[JAP_AUDIO_MAX_CLIENTS];
};

struct jap_audio_hw_frame {
    char magic[8];
    uint32_t op;
    uint32_t value;
};

typedef struct jap_audio {
    int fd;
    uint32_t seq;
    uint32_t client_id;
    uint32_t hardware;
    uint32_t master_percent;
    uint32_t muted;
    uint32_t queued_frames;
    uint32_t dropped_frames;
} jap_audio_t;

static inline int jap_audio_recv_msg(int fd, struct jap_audio_msg *msg,
                                     void *payload, uint32_t capacity,
                                     int timeout_ms) {
    static uint8_t buffer[sizeof(struct jap_audio_msg) +
                          JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_FRAME_BYTES];
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int ready = poll(&pfd, 1, timeout_ms);
    if (ready == 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    if (ready < 0) return -1;
    ssize_t got = ipc_recv(fd, buffer, sizeof(buffer), 0);
    if (got == 0) {
        errno = ECONNRESET;
        return -1;
    }
    if (got < 0) return -1;
    if ((size_t)got < sizeof(*msg)) {
        errno = EPROTO;
        return -1;
    }
    memcpy(msg, buffer, sizeof(*msg));
    if (msg->magic != JAP_AUDIO_MAGIC ||
        msg->length > (uint32_t)got - sizeof(*msg) ||
        msg->length > capacity) {
        errno = EPROTO;
        return -1;
    }
    if (payload && msg->length)
        memcpy(payload, buffer + sizeof(*msg), msg->length);
    return 0;
}

static inline int jap_audio_send_msg(jap_audio_t *audio, uint16_t op,
                                     uint32_t arg0, uint32_t arg1,
                                     const void *payload, uint32_t length) {
    static uint8_t buffer[sizeof(struct jap_audio_msg) +
                          JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_FRAME_BYTES];
    if (length > JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_FRAME_BYTES) {
        errno = EMSGSIZE;
        return -1;
    }
    struct jap_audio_msg msg;
    memset(&msg, 0, sizeof(msg));
    msg.magic = JAP_AUDIO_MAGIC;
    msg.op = op;
    msg.seq = ++audio->seq;
    msg.arg0 = arg0;
    msg.arg1 = arg1;
    msg.length = length;
    memcpy(buffer, &msg, sizeof(msg));
    if (payload && length) memcpy(buffer + sizeof(msg), payload, length);
    ssize_t sent = ipc_send(audio->fd, buffer, sizeof(msg) + length, 0);
    if (sent < 0) return -1;
    if ((size_t)sent != sizeof(msg) + length) {
        errno = EIO;
        return -1;
    }
    return 0;
}

static inline int jap_audio_wait_reply(jap_audio_t *audio, void *payload,
                                       uint32_t capacity,
                                       struct jap_audio_msg *reply) {
    for (;;) {
        if (jap_audio_recv_msg(audio->fd, reply, payload, capacity, 5000) < 0)
            return -1;
        if (reply->op == JAP_AUDIO_OP_ERROR) {
            errno = reply->arg0 ? (int)reply->arg0 : EIO;
            return -1;
        }
        return 0;
    }
}

static inline jap_audio_t *jap_audio_open(const char *name, int flags,
                                          int gain_percent) {
    int fd = ipc_connect(JAP_AUDIO_SERVICE, 0);
    if (fd < 0) return NULL;
    jap_audio_t *audio = calloc(1, sizeof(*audio));
    if (!audio) {
        close(fd);
        errno = ENOMEM;
        return NULL;
    }
    audio->fd = fd;
    struct jap_audio_hello hello;
    memset(&hello, 0, sizeof(hello));
    if (name) {
        strncpy(hello.name, name, sizeof(hello.name) - 1);
    } else {
        strncpy(hello.name, "client", sizeof(hello.name) - 1);
    }
    hello.gain_percent = gain_percent < 0 ? 100U : (uint32_t)gain_percent;
    if (hello.gain_percent > 200U) hello.gain_percent = 200U;
    hello.flags = flags & JAP_AUDIO_CONTROL ? JAP_AUDIO_CONTROL : 0;
    if (jap_audio_send_msg(audio, JAP_AUDIO_OP_HELLO, 0, 0, &hello,
                           sizeof(hello)) < 0) {
        int saved = errno;
        close(fd);
        free(audio);
        errno = saved;
        return NULL;
    }
    struct jap_audio_welcome welcome;
    struct jap_audio_msg reply;
    memset(&welcome, 0, sizeof(welcome));
    if (jap_audio_wait_reply(audio, &welcome, sizeof(welcome), &reply) < 0 ||
        reply.op != JAP_AUDIO_OP_WELCOME) {
        int saved = errno ? errno : EPROTO;
        close(fd);
        free(audio);
        errno = saved;
        return NULL;
    }
    audio->client_id = welcome.client_id;
    audio->hardware = welcome.hardware;
    audio->master_percent = welcome.master_percent;
    audio->muted = welcome.muted;
    return audio;
}

static inline void jap_audio_close(jap_audio_t *audio) {
    if (!audio) return;
    if (audio->fd >= 0) close(audio->fd);
    free(audio);
}

static inline int jap_audio_write(jap_audio_t *audio, const int16_t *frames,
                                  uint32_t frame_count) {
    uint32_t done = 0;
    while (done < frame_count) {
        uint32_t chunk = frame_count - done;
        if (chunk > JAP_AUDIO_CHUNK_FRAMES) chunk = JAP_AUDIO_CHUNK_FRAMES;
        if (jap_audio_send_msg(audio, JAP_AUDIO_OP_PCM, chunk, 0,
                               frames + (size_t)done * JAP_AUDIO_CHANNELS,
                               chunk * JAP_AUDIO_FRAME_BYTES) < 0)
            return -1;
        struct jap_audio_msg reply;
        if (jap_audio_wait_reply(audio, NULL, 0, &reply) < 0) return -1;
        if (reply.op != JAP_AUDIO_OP_ACK) {
            errno = EPROTO;
            return -1;
        }
        audio->queued_frames = reply.arg0;
        audio->dropped_frames = reply.arg1;
        done += chunk;
        if (audio->queued_frames > JAP_AUDIO_RING_FRAMES / 2) {
            uint32_t excess =
                audio->queued_frames - JAP_AUDIO_RING_FRAMES / 2;
            unsigned int wait_us =
                (unsigned int)((uint64_t)excess * 1000000U / JAP_AUDIO_RATE);
            if (wait_us > 200000U) wait_us = 200000U;
            if (wait_us) usleep(wait_us);
        }
    }
    return 0;
}

static inline int jap_audio_simple_op(jap_audio_t *audio, uint16_t op,
                                      uint32_t arg0, uint32_t arg1) {
    if (jap_audio_send_msg(audio, op, arg0, arg1, NULL, 0) < 0) return -1;
    struct jap_audio_msg reply;
    if (jap_audio_wait_reply(audio, NULL, 0, &reply) < 0) return -1;
    if (reply.op != JAP_AUDIO_OP_OK) {
        errno = EPROTO;
        return -1;
    }
    audio->master_percent = reply.arg0;
    audio->muted = reply.arg1;
    return 0;
}

static inline int jap_audio_set_gain(jap_audio_t *audio, int gain_percent) {
    if (gain_percent < 0) gain_percent = 0;
    if (gain_percent > 200) gain_percent = 200;
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_SET_GAIN,
                               (uint32_t)gain_percent, 0);
}

static inline int jap_audio_set_master(jap_audio_t *audio, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_SET_MASTER,
                               (uint32_t)percent, 0);
}

static inline int jap_audio_set_mute(jap_audio_t *audio, int muted) {
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_SET_MUTE, muted ? 1U : 0U,
                               0);
}

static inline int jap_audio_set_client_gain(jap_audio_t *audio,
                                            uint32_t client_id,
                                            int gain_percent) {
    if (gain_percent < 0) gain_percent = 0;
    if (gain_percent > 200) gain_percent = 200;
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_SET_CLIENT_GAIN, client_id,
                               (uint32_t)gain_percent);
}

static inline int jap_audio_set_client_mute(jap_audio_t *audio,
                                            uint32_t client_id, int muted) {
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_SET_CLIENT_MUTE, client_id,
                               muted ? 1U : 0U);
}

static inline int jap_audio_flush(jap_audio_t *audio) {
    return jap_audio_simple_op(audio, JAP_AUDIO_OP_FLUSH, 0, 0);
}

static inline int jap_audio_status(jap_audio_t *audio,
                                   struct jap_audio_status *status) {
    if (jap_audio_send_msg(audio, JAP_AUDIO_OP_GET_STATUS, 0, 0, NULL, 0) < 0)
        return -1;
    struct jap_audio_msg reply;
    memset(status, 0, sizeof(*status));
    if (jap_audio_wait_reply(audio, status, sizeof(*status), &reply) < 0)
        return -1;
    if (reply.op != JAP_AUDIO_OP_STATUS) {
        errno = EPROTO;
        return -1;
    }
    audio->hardware = status->hardware;
    audio->master_percent = status->master_percent;
    audio->muted = status->muted;
    return 0;
}

static inline int jap_audio_drain(jap_audio_t *audio, int timeout_ms) {
    int waited = 0;
    for (;;) {
        struct jap_audio_status status;
        if (jap_audio_status(audio, &status) < 0) return -1;
        uint32_t queued = 0;
        for (uint32_t i = 0; i < status.client_count; i++) {
            if (status.clients[i].client_id == audio->client_id)
                queued = status.clients[i].queued_frames;
        }
        audio->queued_frames = queued;
        if (queued == 0) return 0;
        if (timeout_ms >= 0 && waited >= timeout_ms) {
            errno = ETIMEDOUT;
            return -1;
        }
        usleep(20000);
        waited += 20;
    }
}

static inline int jap_audio_tone(jap_audio_t *audio, double frequency,
                                 int milliseconds, int gain_percent) {
    if (frequency <= 0.0 || milliseconds <= 0) {
        errno = EINVAL;
        return -1;
    }
    if (gain_percent < 0) gain_percent = 0;
    if (gain_percent > 100) gain_percent = 100;
    uint32_t total =
        (uint32_t)((uint64_t)milliseconds * JAP_AUDIO_RATE / 1000U);
    static int16_t frames[JAP_AUDIO_CHUNK_FRAMES * JAP_AUDIO_CHANNELS];
    double phase = 0.0;
    double step = 2.0 * 3.141592653589793 * frequency / JAP_AUDIO_RATE;
    uint32_t done = 0;
    while (done < total) {
        uint32_t chunk = total - done;
        if (chunk > JAP_AUDIO_CHUNK_FRAMES) chunk = JAP_AUDIO_CHUNK_FRAMES;
        for (uint32_t i = 0; i < chunk; i++) {
            uint32_t at = done + i;
            uint32_t edge = JAP_AUDIO_RATE / 100;
            double envelope = 1.0;
            if (at < edge) envelope = (double)at / (double)edge;
            if (total - at < edge)
                envelope = (double)(total - at) / (double)edge;
            double value = sin(phase) * envelope * gain_percent / 100.0;
            int32_t sample = (int32_t)(value * 30000.0);
            if (sample > 32767) sample = 32767;
            if (sample < -32768) sample = -32768;
            frames[i * 2] = (int16_t)sample;
            frames[i * 2 + 1] = (int16_t)sample;
            phase += step;
            if (phase > 2.0 * 3.141592653589793)
                phase -= 2.0 * 3.141592653589793;
        }
        if (jap_audio_write(audio, frames, chunk) < 0) return -1;
        done += chunk;
    }
    return 0;
}

static inline int jap_audio_hw_control(uint32_t op, uint32_t value) {
    int fd = open(JAP_AUDIO_DEVICE, O_WRONLY);
    if (fd < 0) return -1;
    struct jap_audio_hw_frame frame;
    memset(&frame, 0, sizeof(frame));
    memcpy(frame.magic, JAP_AUDIO_HW_MAGIC, sizeof(frame.magic));
    frame.op = op;
    frame.value = value;
    ssize_t sent = write(fd, &frame, sizeof(frame));
    int saved = errno;
    close(fd);
    if (sent != (ssize_t)sizeof(frame)) {
        errno = sent < 0 ? saved : EIO;
        return -1;
    }
    return 0;
}

static inline int jap_audio_hw_set_volume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    return jap_audio_hw_control(JAP_AUDIO_HW_SET_VOLUME, (uint32_t)percent);
}

static inline int jap_audio_hw_set_mute(int muted) {
    return jap_audio_hw_control(JAP_AUDIO_HW_SET_MUTE, muted ? 1U : 0U);
}

static inline int jap_audio_hw_query(char *out, size_t capacity) {
    int fd = open(JAP_AUDIO_DEVICE, O_RDWR | O_NONBLOCK);
    if (fd < 0) return -1;
    char drain[512];
    while (read(fd, drain, sizeof(drain)) > 0) {
    }
    struct jap_audio_hw_frame frame;
    memset(&frame, 0, sizeof(frame));
    memcpy(frame.magic, JAP_AUDIO_HW_MAGIC, sizeof(frame.magic));
    frame.op = JAP_AUDIO_HW_QUERY;
    if (write(fd, &frame, sizeof(frame)) != (ssize_t)sizeof(frame)) {
        int saved = errno;
        close(fd);
        errno = saved;
        return -1;
    }
    size_t used = 0;
    for (int attempt = 0; attempt < 50 && used + 1 < capacity; attempt++) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 20) <= 0) continue;
        ssize_t got = read(fd, out + used, capacity - used - 1);
        if (got > 0) {
            used += (size_t)got;
            if (memchr(out, '\n', used)) break;
        }
    }
    close(fd);
    if (capacity) out[used < capacity ? used : capacity - 1] = 0;
    if (used == 0) {
        errno = ETIMEDOUT;
        return -1;
    }
    return 0;
}

#endif
