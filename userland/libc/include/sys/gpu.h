#ifndef SYS_GPU_H
#define SYS_GPU_H
#include <stdint.h>

#define GPU_IOC_GET_INFO 0x4700
#define GPU_IOC_GET_SCANOUT 0x4701
#define GPU_IOC_SET_MASTER 0x4702
#define GPU_IOC_DROP_MASTER 0x4703
#define GPU_IOC_CREATE_BUFFER 0x4704
#define GPU_IOC_DESTROY_BUFFER 0x4705
#define GPU_IOC_WRITE_BUFFER 0x4706
#define GPU_IOC_READ_BUFFER 0x4707
#define GPU_IOC_SET_SCANOUT 0x4708
#define GPU_IOC_PAGE_FLIP 0x4709
#define GPU_IOC_WAIT_FENCE 0x470a
#define GPU_IOC_SET_CURSOR 0x470b
#define GPU_IOC_MOVE_CURSOR 0x470c

#define GPU_FEATURE_SCANOUT 0x00000001U
#define GPU_FEATURE_PAGE_FLIP 0x00000002U
#define GPU_FEATURE_HARDWARE_CURSOR 0x00000004U
#define GPU_FEATURE_DUMB_BUFFER 0x00000008U
#define GPU_FEATURE_BUFFER_WRITE 0x00000010U
#define GPU_FEATURE_BUFFER_READ 0x00000020U
#define GPU_FEATURE_FENCE 0x00000040U

#define GPU_FORMAT_XRGB8888 1U
#define GPU_FORMAT_ARGB8888 2U

#define GPU_BUFFER_SCANOUT 0x00000001U
#define GPU_BUFFER_CURSOR 0x00000002U

#define GPU_PAGE_FLIP_WAIT 0x00000001U

struct gpu_info {
    uint32_t version_major;
    uint32_t version_minor;
    uint32_t present;
    uint32_t scanout_count;
    uint32_t preferred_width;
    uint32_t preferred_height;
    uint32_t max_width;
    uint32_t max_height;
    uint32_t features;
    uint32_t cursor_width;
    uint32_t cursor_height;
    uint32_t reserved;
    char name[32];
};

struct gpu_scanout {
    uint32_t scanout_id;
    uint32_t enabled;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t current_handle;
    uint32_t reserved;
};

struct gpu_create_buffer {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t flags;
    uint32_t handle;
    uint32_t pitch;
    uint64_t size;
};

struct gpu_destroy_buffer {
    uint32_t handle;
    uint32_t reserved;
};

struct gpu_buffer_io {
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t reserved;
    void *pixels;
};

struct gpu_set_scanout {
    uint32_t scanout_id;
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
};

struct gpu_page_flip {
    uint32_t scanout_id;
    uint32_t handle;
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
    uint32_t flags;
    uint32_t reserved;
    uint64_t fence;
};

struct gpu_wait_fence {
    uint64_t fence;
    uint32_t timeout_ms;
    uint32_t reserved;
};

struct gpu_set_cursor {
    uint32_t scanout_id;
    uint32_t handle;
    int32_t x;
    int32_t y;
    uint32_t hot_x;
    uint32_t hot_y;
    uint32_t enabled;
    uint32_t reserved;
};

struct gpu_move_cursor {
    uint32_t scanout_id;
    int32_t x;
    int32_t y;
    uint32_t reserved;
};

#endif
