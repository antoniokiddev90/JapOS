#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/audio.h>
#include <sys/jmod.h>
#include <unistd.h>

#define AC97_ENTRIES 32
#define AC97_ENTRY_BYTES 4096
#define AC97_DMA_SIZE (4096 + AC97_ENTRIES * AC97_ENTRY_BYTES)

struct ac97_bdl_entry {
    uint32_t addr;
    uint16_t samples;
    uint16_t flags;
};

static uint32_t nam_base;
static uint32_t nabm_base;
static uint8_t *dma;
static uint64_t dma_phys;
static struct ac97_bdl_entry *bdl;
static uint32_t fill_index;
static uint32_t fill_offset;
static uint32_t queued_entries;
static uint32_t last_civ;
static int playing;
static int idle_ticks;
static int silence_pending;
static uint64_t bytes_played;
static uint32_t codec_volume = 80;
static int codec_muted;
static uint32_t codec_rate;

static uint8_t nabm_read8(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(nabm_base + offset, 1, &value);
    return (uint8_t)value;
}
static uint16_t nabm_read16(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(nabm_base + offset, 2, &value);
    return (uint16_t)value;
}
static uint32_t nabm_read32(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(nabm_base + offset, 4, &value);
    return value;
}
static void nabm_write8(uint32_t offset, uint8_t value) {
    jmod_port_out(nabm_base + offset, 1, value);
}
static void nabm_write16(uint32_t offset, uint16_t value) {
    jmod_port_out(nabm_base + offset, 2, value);
}
static void nabm_write32(uint32_t offset, uint32_t value) {
    jmod_port_out(nabm_base + offset, 4, value);
}
static uint16_t mixer_read(uint32_t offset) {
    uint32_t value = 0;
    jmod_port_in(nam_base + offset, 2, &value);
    return (uint16_t)value;
}
static void mixer_write(uint32_t offset, uint16_t value) {
    jmod_port_out(nam_base + offset, 2, value);
}
static int find_bars(void) {
    uint32_t bar0 = 0;
    uint32_t bar1 = 0;
    if (jmod_pci_config(0, 0x10, 4, &bar0) != 0) return -1;
    if (jmod_pci_config(0, 0x14, 4, &bar1) != 0) return -1;
    if (!(bar0 & 1U) || !(bar1 & 1U)) return -1;
    nam_base = bar0 & ~3U;
    nabm_base = bar1 & ~3U;
    return nam_base && nabm_base ? 0 : -1;
}
static uint32_t codec_init(void) {
    nabm_write32(0x2c, 0x00000000U);
    usleep(10000);
    nabm_write32(0x2c, 0x00000002U);
    for (int i = 0; i < 1000; i++) {
        if (nabm_read32(0x30) & 0x00000100U) break;
        usleep(1000);
    }
    mixer_write(0x00, 0x0000);
    usleep(10000);
    uint16_t ext_id = mixer_read(0x28);
    uint32_t rate = 48000;
    if (ext_id & 0x0001U) {
        uint16_t ext_ctrl = mixer_read(0x2a);
        mixer_write(0x2a, (uint16_t)(ext_ctrl | 0x0001U));
        mixer_write(0x2c, 48000);
        rate = mixer_read(0x2c);
        if (rate == 0) rate = 48000;
    }
    return rate;
}

static void codec_apply_volume(void) {
    uint32_t attenuation = (100U - codec_volume) * 31U / 100U;
    uint16_t value = (uint16_t)((attenuation << 8) | attenuation);
    if (codec_muted) value = (uint16_t)(value | 0x8000U);
    mixer_write(0x02, value);
    mixer_write(0x18, value);
}
static void codec_push_status(void) {
    char status[160];
    int length = snprintf(status, sizeof(status),
                          "ac97 volume=%u mute=%d rate=%u bytes=%llu "
                          "queued=%u playing=%d master=0x%04x pcm=0x%04x\n",
                          codec_volume, codec_muted, codec_rate,
                          (unsigned long long)bytes_played, queued_entries,
                          playing, mixer_read(0x02), mixer_read(0x18));
    if (length > 0) jmod_custom_push(status, (size_t)length);
}
static int codec_control(const uint8_t *data, uint32_t length) {
    if (length != sizeof(struct jap_audio_hw_frame)) return 0;
    struct jap_audio_hw_frame frame;
    memcpy(&frame, data, sizeof(frame));
    if (memcmp(frame.magic, JAP_AUDIO_HW_MAGIC, sizeof(frame.magic)) != 0)
        return 0;
    if (frame.op == JAP_AUDIO_HW_SET_VOLUME) {
        codec_volume = frame.value > 100U ? 100U : frame.value;
        codec_apply_volume();
    } else if (frame.op == JAP_AUDIO_HW_SET_MUTE) {
        codec_muted = frame.value ? 1 : 0;
        codec_apply_volume();
    } else if (frame.op != JAP_AUDIO_HW_QUERY) {
        return 1;
    }
    codec_push_status();
    return 1;
}
static void playback_reset(void) {
    nabm_write8(0x1b, 0x02);
    for (int i = 0; i < 1000 && (nabm_read8(0x1b) & 0x02U); i++)
        usleep(100);
    nabm_write16(0x16, 0x001c);
    nabm_write32(0x10, (uint32_t)dma_phys);
    fill_index = 0;
    fill_offset = 0;
    queued_entries = 0;
    last_civ = nabm_read8(0x14) & 0x1fU;
    playing = 0;
}
static void update_playback(void) {
    uint32_t civ = nabm_read8(0x14) & 0x1fU;
    if (playing) {
        uint32_t delta = (civ + AC97_ENTRIES - last_civ) % AC97_ENTRIES;
        if (delta > queued_entries) delta = queued_entries;
        queued_entries -= delta;
        bytes_played += (uint64_t)delta * AC97_ENTRY_BYTES;
    }
    last_civ = civ;
    uint16_t status = nabm_read16(0x16);
    if (status & 0x001cU) nabm_write16(0x16, (uint16_t)(status & 0x001cU));
    if ((status & 0x0001U) && playing) {
        queued_entries = 0;
        playing = 0;
    }
}
static int commit_entry(uint32_t index, uint32_t bytes) {
    bytes &= ~3U;
    if (bytes == 0) return 0;
    bdl[index].addr = (uint32_t)(dma_phys + 4096 +
                                 (uint64_t)index * AC97_ENTRY_BYTES);
    bdl[index].samples = (uint16_t)(bytes / 2U);
    bdl[index].flags = 0x4000U;
    __asm__ volatile("mfence" ::: "memory");
    nabm_write8(0x15, (uint8_t)index);
    queued_entries++;
    silence_pending = 1;
    if (!playing) {
        last_civ = nabm_read8(0x14) & 0x1fU;
        nabm_write8(0x1b, 0x01);
        playing = 1;
    }
    return 0;
}
static int write_pcm(const uint8_t *data, uint32_t length) {
    uint32_t done = 0;
    while (done < length) {
        update_playback();
        while (playing && queued_entries >= AC97_ENTRIES - 1) {
            if (jmod_should_stop()) return -1;
            usleep(2000);
            update_playback();
        }
        uint32_t room = AC97_ENTRY_BYTES - fill_offset;
        uint32_t chunk = length - done;
        if (chunk > room) chunk = room;
        uint8_t *target = dma + 4096 + fill_index * AC97_ENTRY_BYTES +
                          fill_offset;
        memcpy(target, data + done, chunk);
        fill_offset += chunk;
        done += chunk;
        if (fill_offset == AC97_ENTRY_BYTES) {
            commit_entry(fill_index, AC97_ENTRY_BYTES);
            fill_index = (fill_index + 1) % AC97_ENTRIES;
            fill_offset = 0;
        }
    }
    idle_ticks = 0;
    return 0;
}
static void flush_partial(void) {
    if (fill_offset == 0) return;
    uint32_t bytes = fill_offset & ~3U;
    if (bytes) {
        commit_entry(fill_index, bytes);
        fill_index = (fill_index + 1) % AC97_ENTRIES;
    }
    fill_offset = 0;
}
int jmod_driver_main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    uint32_t command = 0;
    if (jmod_pci_config(0, 0x04, 2, &command) != 0) return 1;
    command |= 0x0007U;
    if (jmod_pci_config(1, 0x04, 2, &command) != 0) return 1;
    if (find_bars() != 0) {
        jmod_log("ac97: mixer or bus-master I/O BAR not found");
        return 1;
    }
    dma = jmod_dma_alloc(AC97_DMA_SIZE, &dma_phys);
    if (!dma) return 1;
    memset(dma, 0, AC97_DMA_SIZE);
    bdl = (struct ac97_bdl_entry *)dma;
    uint32_t rate = codec_init();
    codec_rate = rate;
    codec_apply_volume();
    playback_reset();
    struct jmod_register reg;
    memset(&reg, 0, sizeof(reg));
    reg.type = JMOD_TYPE_CUSTOM;
    strncpy(reg.name, "ac97", sizeof(reg.name) - 1);
    if (jmod_register_interface(&reg) != 0) {
        jmod_log("ac97: failed to register /dev/ac97");
        return 1;
    }
    jmod_ready();
    char message[192];
    snprintf(message, sizeof(message),
             "ac97 ready /dev/ac97 rate=%u s16le stereo nam=0x%x nabm=0x%x",
             rate, nam_base, nabm_base);
    jmod_log(message);
    char status[96];
    int status_length = snprintf(status, sizeof(status),
                                 "ac97 %u Hz s16le stereo\n", rate);
    if (status_length > 0) jmod_custom_push(status, (size_t)status_length);
    static struct jmod_request request;
    while (!jmod_should_stop()) {
        update_playback();
        int result = jmod_request_get(&request, 10);
        if (result == 0) {
            if (request.op == JMOD_REQ_CUSTOM_WRITE &&
                codec_control(request.data, request.length))
                request.result = 0;
            else if (request.op == JMOD_REQ_CUSTOM_WRITE)
                request.result = write_pcm(request.data, request.length);
            else
                request.result = -EINVAL;
            jmod_request_complete(&request);
            continue;
        }
        if (fill_offset && ++idle_ticks >= 5) {
            flush_partial();
            idle_ticks = 0;
        }
        if (!playing && queued_entries == 0 && fill_offset == 0 &&
            silence_pending) {
            uint8_t *target = dma + 4096 + fill_index * AC97_ENTRY_BYTES;
            memset(target, 0, AC97_ENTRY_BYTES);
            commit_entry(fill_index, AC97_ENTRY_BYTES);
            fill_index = (fill_index + 1) % AC97_ENTRIES;
            silence_pending = 0;
        }
    }
    flush_partial();
    nabm_write8(0x1b, 0x00);
    mixer_write(0x02, 0x8000);
    snprintf(message, sizeof(message),
             "ac97 stopping bytes=%llu civ=%u lvi=%u sr=0x%x queued=%u playing=%d fill=%u/%u",
             (unsigned long long)bytes_played, nabm_read8(0x14) & 0x1fU,
             nabm_read8(0x15) & 0x1fU, nabm_read16(0x16), queued_entries,
             playing, fill_index, fill_offset);
    jmod_log(message);
    return 0;
}
