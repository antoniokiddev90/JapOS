#include <ctype.h>
#include <errno.h>
#include <gui.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define WIN_W 820
#define WIN_H 620
#define PATH_LEN 512
#define MAX_OBJECTS 20000
#define MAX_PAGES 2000
#define MAX_FONTS 32
#define WIDGET_PREV 1
#define WIDGET_NEXT 2
#define WIDGET_ZOOM_OUT 3
#define WIDGET_ZOOM_IN 4
#define WIDGET_FIT 5
#define WIDGET_OPEN 6
#define WIDGET_PATH 7

static const int zoom_levels[] = {50, 75, 100, 125, 150, 200, 300};
#define ZOOM_COUNT ((int)(sizeof(zoom_levels) / sizeof(zoom_levels[0])))
#define ZOOM_FIT_INDEX 2

static const gui_color_t COL_BG = GUI_RGB(96, 108, 128);
static const gui_color_t COL_TOOLBAR = GUI_RGB(238, 242, 247);
static const gui_color_t COL_INK = GUI_RGB(24, 32, 48);
static const gui_color_t COL_MUTED = GUI_RGB(96, 108, 128);
static const gui_color_t COL_BORDER = GUI_RGB(180, 192, 210);
static const gui_color_t COL_ERROR = GUI_RGB(190, 40, 40);

struct pdf_object {
    int num;
    size_t body_start;
    size_t body_end;
    size_t dict_end;
    size_t stream_start;
    size_t stream_len;
    int has_stream;
};

struct pdf_page {
    int obj;
    double box[4];
    int resources_obj;
    size_t resources_start;
    size_t resources_end;
    int rotate;
};

struct font_map_entry {
    int code;
    int unicode;
};

struct pdf_font {
    char name[64];
    int two_byte;
    struct font_map_entry *entries;
    int count;
    int cap;
};

struct draw_item {
    int kind;
    double x;
    double y;
    double x2;
    double y2;
    double size;
    uint32_t color;
    int filled;
    char *text;
};

struct page_render {
    struct draw_item *items;
    int count;
    int cap;
    int text_items;
    int image_ops;
    int unsupported_ops;
    char note[220];
};

static unsigned char *pdf_data;
static size_t pdf_len;
static struct pdf_object *objects;
static int object_count;
static int object_cap;
static struct pdf_page pages[MAX_PAGES];
static int page_count;
static char current_path[PATH_LEN];
static char load_error[300];
static int current_page;
static int zoom_index = ZOOM_FIT_INDEX;
static int scroll_x;
static int scroll_y;
static struct page_render render;
static int render_page = -1;
static struct pdf_font fonts[MAX_FONTS];
static int font_count;

static gui_t *gui;
static int win;
static int win_w = WIN_W;
static int win_h = WIN_H;
static char textbox_text[128];
static char status_text[260] = "No PDF loaded";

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

static int is_delimiter(unsigned char c) {
    return c == 0 || c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
           c == '\f' || c == '(' || c == ')' || c == '<' || c == '>' ||
           c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
           c == '%';
}

static const unsigned char *skip_ws(const unsigned char *p,
                                    const unsigned char *end) {
    while (p < end) {
        if (*p == '%') {
            while (p < end && *p != '\n' && *p != '\r') p++;
        } else if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ||
                   *p == '\f' || *p == 0) {
            p++;
        } else {
            break;
        }
    }
    return p;
}

static const unsigned char *find_bytes(const unsigned char *p,
                                       const unsigned char *end,
                                       const char *needle) {
    size_t len = strlen(needle);
    const unsigned char *at;
    if (len == 0 || (size_t)(end - p) < len) return NULL;
    for (at = p; at + len <= end; at++) {
        if (memcmp(at, needle, len) == 0) return at;
    }
    return NULL;
}

static const unsigned char *find_key(const unsigned char *p,
                                     const unsigned char *end,
                                     const char *key) {
    size_t len = strlen(key);
    const unsigned char *at = p;
    while ((at = find_bytes(at, end, key)) != NULL) {
        const unsigned char *after = at + len;
        if (after >= end || is_delimiter(*after)) return after;
        at++;
    }
    return NULL;
}

static int parse_int_at(const unsigned char *p, const unsigned char *end,
                        long *out, const unsigned char **next) {
    char buffer[32];
    size_t i = 0;
    p = skip_ws(p, end);
    if (p < end && (*p == '-' || *p == '+')) buffer[i++] = (char)*p++;
    if (p >= end || !isdigit(*p)) return -1;
    while (p < end && isdigit(*p) && i + 1 < sizeof(buffer))
        buffer[i++] = (char)*p++;
    buffer[i] = 0;
    *out = strtol(buffer, NULL, 10);
    if (next) *next = p;
    return 0;
}

static int parse_number_at(const unsigned char *p, const unsigned char *end,
                           double *out, const unsigned char **next) {
    char buffer[48];
    size_t i = 0;
    int seen_digit = 0;
    p = skip_ws(p, end);
    if (p < end && (*p == '-' || *p == '+')) buffer[i++] = (char)*p++;
    while (p < end && (isdigit(*p) || *p == '.') && i + 1 < sizeof(buffer)) {
        if (isdigit(*p)) seen_digit = 1;
        buffer[i++] = (char)*p++;
    }
    if (!seen_digit) return -1;
    buffer[i] = 0;
    *out = strtod(buffer, NULL);
    if (next) *next = p;
    return 0;
}

static int parse_ref_at(const unsigned char *p, const unsigned char *end,
                        int *out, const unsigned char **next) {
    long num;
    long gen;
    const unsigned char *at;
    if (parse_int_at(p, end, &num, &at) < 0) return -1;
    if (parse_int_at(at, end, &gen, &at) < 0) return -1;
    at = skip_ws(at, end);
    if (at >= end || *at != 'R') return -1;
    at++;
    if (num <= 0 || num > 1000000) return -1;
    *out = (int)num;
    if (next) *next = at;
    return 0;
}

static struct pdf_object *find_object(int num) {
    int i;
    for (i = 0; i < object_count; i++) {
        if (objects[i].num == num) return &objects[i];
    }
    return NULL;
}

struct inflate_state {
    const unsigned char *data;
    size_t len;
    size_t pos;
    uint32_t bitbuf;
    int bitcnt;
    unsigned char *out;
    size_t out_len;
    size_t out_cap;
    int failed;
};

static int inflate_bits(struct inflate_state *st, int need) {
    while (st->bitcnt < need) {
        if (st->pos >= st->len) {
            st->failed = 1;
            return 0;
        }
        st->bitbuf |= (uint32_t)st->data[st->pos++] << st->bitcnt;
        st->bitcnt += 8;
    }
    int value = (int)(st->bitbuf & ((1u << need) - 1u));
    st->bitbuf >>= need;
    st->bitcnt -= need;
    return value;
}

static int inflate_put(struct inflate_state *st, unsigned char byte) {
    if (st->out_len >= 64u * 1024u * 1024u) {
        st->failed = 1;
        return -1;
    }
    if (st->out_len == st->out_cap) {
        size_t cap = st->out_cap ? st->out_cap * 2 : 8192;
        unsigned char *grown = realloc(st->out, cap);
        if (!grown) {
            st->failed = 1;
            return -1;
        }
        st->out = grown;
        st->out_cap = cap;
    }
    st->out[st->out_len++] = byte;
    return 0;
}

struct huffman {
    uint16_t counts[16];
    uint16_t symbols[320];
};

static int huffman_build(struct huffman *huff, const unsigned char *lengths,
                         int count) {
    int i;
    int len;
    int offs[16];
    memset(huff, 0, sizeof(*huff));
    for (i = 0; i < count; i++) {
        if (lengths[i] > 15) return -1;
        huff->counts[lengths[i]]++;
    }
    if (huff->counts[0] == count) return -1;
    offs[1] = 0;
    for (len = 1; len < 15; len++)
        offs[len + 1] = offs[len] + huff->counts[len];
    for (i = 0; i < count; i++) {
        if (lengths[i] != 0) huff->symbols[offs[lengths[i]]++] = (uint16_t)i;
    }
    return 0;
}

static int huffman_decode(struct inflate_state *st, const struct huffman *huff) {
    int code = 0;
    int first = 0;
    int index = 0;
    int len;
    for (len = 1; len <= 15; len++) {
        int count;
        code |= inflate_bits(st, 1);
        if (st->failed) return -1;
        count = huff->counts[len];
        if (code - first < count) return huff->symbols[index + (code - first)];
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    st->failed = 1;
    return -1;
}

static int inflate_block(struct inflate_state *st, const struct huffman *lit,
                         const struct huffman *dist) {
    static const int length_base[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15,
                                      17, 19, 23, 27, 31, 35, 43, 51, 59,
                                      67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int length_extra[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1,
                                       2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4,
                                       5, 5, 5, 5, 0};
    static const int dist_base[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49,
                                    65, 97, 129, 193, 257, 385, 513, 769,
                                    1025, 1537, 2049, 3073, 4097, 6145,
                                    8193, 12289, 16385, 24577};
    static const int dist_extra[] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5,
                                     5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11,
                                     11, 12, 12, 13, 13};
    for (;;) {
        int symbol = huffman_decode(st, lit);
        int length;
        int dist_symbol;
        int distance;
        int i;
        if (symbol < 0) return -1;
        if (symbol < 256) {
            if (inflate_put(st, (unsigned char)symbol) < 0) return -1;
            continue;
        }
        if (symbol == 256) return 0;
        symbol -= 257;
        if (symbol >= 29) {
            st->failed = 1;
            return -1;
        }
        length = length_base[symbol];
        if (length_extra[symbol])
            length += inflate_bits(st, length_extra[symbol]);
        dist_symbol = huffman_decode(st, dist);
        if (dist_symbol < 0 || dist_symbol >= 30) {
            st->failed = 1;
            return -1;
        }
        distance = dist_base[dist_symbol];
        if (dist_extra[dist_symbol])
            distance += inflate_bits(st, dist_extra[dist_symbol]);
        if (st->failed || distance < 1 ||
            (size_t)distance > st->out_len) {
            st->failed = 1;
            return -1;
        }
        for (i = 0; i < length; i++) {
            if (inflate_put(st, st->out[st->out_len - (size_t)distance]) < 0)
                return -1;
        }
    }
}

static unsigned char *inflate_data(const unsigned char *data, size_t len,
                                   size_t *out_len) {
    struct inflate_state st;
    memset(&st, 0, sizeof(st));
    st.data = data;
    st.len = len;
    if (len >= 2 && (data[0] & 0x0f) == 8 &&
        (((unsigned)data[0] << 8) | data[1]) % 31 == 0)
        st.pos = 2;
    for (;;) {
        int final_block = inflate_bits(&st, 1);
        int type = inflate_bits(&st, 2);
        if (st.failed) goto fail;
        if (type == 0) {
            int length;
            int inverse;
            int i;
            st.bitbuf = 0;
            st.bitcnt = 0;
            if (st.pos + 4 > st.len) goto fail;
            length = st.data[st.pos] | (st.data[st.pos + 1] << 8);
            inverse = st.data[st.pos + 2] | (st.data[st.pos + 3] << 8);
            st.pos += 4;
            if (length != (inverse ^ 0xffff)) goto fail;
            if (st.pos + (size_t)length > st.len) goto fail;
            for (i = 0; i < length; i++) {
                if (inflate_put(&st, st.data[st.pos++]) < 0) goto fail;
            }
        } else if (type == 1 || type == 2) {
            unsigned char lit_lengths[288];
            unsigned char dist_lengths[32];
            struct huffman lit;
            struct huffman dist;
            int i;
            if (type == 1) {
                for (i = 0; i < 144; i++) lit_lengths[i] = 8;
                for (i = 144; i < 256; i++) lit_lengths[i] = 9;
                for (i = 256; i < 280; i++) lit_lengths[i] = 7;
                for (i = 280; i < 288; i++) lit_lengths[i] = 8;
                for (i = 0; i < 32; i++) dist_lengths[i] = 5;
            } else {
                static const int order[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5,
                                            11, 4, 12, 3, 13, 2, 14, 1, 15};
                unsigned char code_lengths[19];
                struct huffman code_huff;
                int hlit = inflate_bits(&st, 5) + 257;
                int hdist = inflate_bits(&st, 5) + 1;
                int hclen = inflate_bits(&st, 4) + 4;
                unsigned char all_lengths[320];
                int total = hlit + hdist;
                int at = 0;
                if (st.failed || hlit > 288 || hdist > 32) goto fail;
                memset(code_lengths, 0, sizeof(code_lengths));
                for (i = 0; i < hclen; i++)
                    code_lengths[order[i]] =
                        (unsigned char)inflate_bits(&st, 3);
                if (huffman_build(&code_huff, code_lengths, 19) < 0) goto fail;
                memset(all_lengths, 0, sizeof(all_lengths));
                while (at < total) {
                    int symbol = huffman_decode(&st, &code_huff);
                    if (symbol < 0) goto fail;
                    if (symbol < 16) {
                        all_lengths[at++] = (unsigned char)symbol;
                    } else if (symbol == 16) {
                        int repeat;
                        unsigned char prev;
                        if (at == 0) goto fail;
                        prev = all_lengths[at - 1];
                        repeat = 3 + inflate_bits(&st, 2);
                        if (at + repeat > total) goto fail;
                        while (repeat-- > 0) all_lengths[at++] = prev;
                    } else if (symbol == 17) {
                        int repeat = 3 + inflate_bits(&st, 3);
                        if (at + repeat > total) goto fail;
                        while (repeat-- > 0) all_lengths[at++] = 0;
                    } else if (symbol == 18) {
                        int repeat = 11 + inflate_bits(&st, 7);
                        if (at + repeat > total) goto fail;
                        while (repeat-- > 0) all_lengths[at++] = 0;
                    } else {
                        goto fail;
                    }
                }
                memcpy(lit_lengths, all_lengths, (size_t)hlit);
                for (i = hlit; i < 288; i++) lit_lengths[i] = 0;
                memcpy(dist_lengths, all_lengths + hlit, (size_t)hdist);
                for (i = hdist; i < 32; i++) dist_lengths[i] = 0;
            }
            if (huffman_build(&lit, lit_lengths, 288) < 0) goto fail;
            if (huffman_build(&dist, dist_lengths, 32) < 0) goto fail;
            if (inflate_block(&st, &lit, &dist) < 0) goto fail;
        } else {
            goto fail;
        }
        if (final_block) break;
    }
    if (!st.out) {
        st.out = malloc(1);
        if (!st.out) return NULL;
    }
    *out_len = st.out_len;
    return st.out;
fail:
    free(st.out);
    return NULL;
}

static void free_fonts(void) {
    int i;
    for (i = 0; i < font_count; i++) free(fonts[i].entries);
    memset(fonts, 0, sizeof(fonts));
    font_count = 0;
}

static void free_render(void) {
    int i;
    for (i = 0; i < render.count; i++) free(render.items[i].text);
    free(render.items);
    memset(&render, 0, sizeof(render));
    render_page = -1;
}

static void free_pdf(void) {
    free_render();
    free_fonts();
    free(objects);
    objects = NULL;
    object_count = 0;
    object_cap = 0;
    free(pdf_data);
    pdf_data = NULL;
    pdf_len = 0;
    page_count = 0;
    current_path[0] = 0;
}

static int add_object(const struct pdf_object *object) {
    struct pdf_object *existing = find_object(object->num);
    if (existing) {
        *existing = *object;
        return 0;
    }
    if (object_count >= MAX_OBJECTS) return -1;
    if (object_count == object_cap) {
        int cap = object_cap ? object_cap * 2 : 256;
        struct pdf_object *grown = realloc(objects, (size_t)cap * sizeof(*grown));
        if (!grown) return -1;
        objects = grown;
        object_cap = cap;
    }
    objects[object_count++] = *object;
    return 0;
}

static void scan_objects(void) {
    size_t i = 0;
    while (i < pdf_len) {
        long num;
        long gen;
        const unsigned char *at;
        const unsigned char *end = pdf_data + pdf_len;
        const unsigned char *body;
        const unsigned char *obj_end;
        const unsigned char *stream_at;
        struct pdf_object object;
        if (!isdigit(pdf_data[i]) ||
            (i > 0 && !isspace(pdf_data[i - 1]))) {
            i++;
            continue;
        }
        if (parse_int_at(pdf_data + i, end, &num, &at) < 0 ||
            parse_int_at(at, end, &gen, &at) < 0) {
            i++;
            continue;
        }
        at = skip_ws(at, end);
        if (num <= 0 || gen < 0 || (size_t)(end - at) < 3 ||
            memcmp(at, "obj", 3) != 0 ||
            (at + 3 < end && !is_delimiter(at[3]))) {
            i++;
            continue;
        }
        body = at + 3;
        obj_end = find_bytes(body, end, "endobj");
        if (!obj_end) obj_end = end;
        memset(&object, 0, sizeof(object));
        object.num = (int)num;
        object.body_start = (size_t)(body - pdf_data);
        object.body_end = (size_t)(obj_end - pdf_data);
        object.dict_end = object.body_end;
        stream_at = NULL;
        {
            const unsigned char *search = body;
            while (search < obj_end) {
                const unsigned char *hit =
                    find_bytes(search, obj_end, "stream");
                if (!hit) break;
                if (hit > body && (hit[-1] == '\n' || hit[-1] == '\r') &&
                    hit + 6 < obj_end &&
                    (hit[6] == '\n' || hit[6] == '\r')) {
                    stream_at = hit;
                    break;
                }
                search = hit + 6;
            }
        }
        if (stream_at) {
            const unsigned char *data = stream_at + 6;
            const unsigned char *length_at;
            const unsigned char *dict_end = stream_at;
            long declared = -1;
            if (data < obj_end && *data == '\r') data++;
            if (data < obj_end && *data == '\n') data++;
            object.has_stream = 1;
            object.dict_end = (size_t)(dict_end - pdf_data);
            object.stream_start = (size_t)(data - pdf_data);
            length_at = find_key(body, dict_end, "/Length");
            if (length_at) {
                int ref;
                if (parse_ref_at(length_at, dict_end, &ref, NULL) == 0) {
                    struct pdf_object *length_obj = find_object(ref);
                    if (length_obj) {
                        long value;
                        if (parse_int_at(pdf_data + length_obj->body_start,
                                         pdf_data + length_obj->body_end,
                                         &value, NULL) == 0)
                            declared = value;
                    }
                } else {
                    long value;
                    if (parse_int_at(length_at, dict_end, &value, NULL) == 0)
                        declared = value;
                }
            }
            if (declared >= 0 &&
                object.stream_start + (size_t)declared <= pdf_len) {
                object.stream_len = (size_t)declared;
            } else {
                const unsigned char *stream_end =
                    find_bytes(data, obj_end, "endstream");
                size_t length;
                if (!stream_end) stream_end = obj_end;
                length = (size_t)(stream_end - data);
                while (length > 0 &&
                       (data[length - 1] == '\n' || data[length - 1] == '\r'))
                    length--;
                object.stream_len = length;
            }
        }
        add_object(&object);
        i = object.body_end + 6;
        if (i <= (size_t)(body - pdf_data)) i = (size_t)(body - pdf_data) + 1;
    }
}

static unsigned char *decode_stream(struct pdf_object *object, size_t *out_len,
                                    char *error, size_t error_cap) {
    const unsigned char *dict = pdf_data + object->body_start;
    const unsigned char *dict_end = pdf_data + object->dict_end;
    const unsigned char *filter_at;
    unsigned char *copy;
    *out_len = 0;
    if (!object->has_stream) {
        copy_str(error, error_cap, "object has no stream");
        return NULL;
    }
    filter_at = find_key(dict, dict_end, "/Filter");
    if (!filter_at) {
        copy = malloc(object->stream_len + 1);
        if (!copy) {
            copy_str(error, error_cap, "out of memory");
            return NULL;
        }
        memcpy(copy, pdf_data + object->stream_start, object->stream_len);
        copy[object->stream_len] = 0;
        *out_len = object->stream_len;
        return copy;
    }
    {
        const unsigned char *at = skip_ws(filter_at, dict_end);
        char name[64];
        size_t i = 0;
        int array = 0;
        if (at < dict_end && *at == '[') {
            array = 1;
            at = skip_ws(at + 1, dict_end);
        }
        if (at >= dict_end || *at != '/') {
            copy_str(error, error_cap, "unsupported stream filter");
            return NULL;
        }
        at++;
        while (at < dict_end && !is_delimiter(*at) && i + 1 < sizeof(name))
            name[i++] = (char)*at++;
        name[i] = 0;
        if (array) {
            at = skip_ws(at, dict_end);
            if (at < dict_end && *at == '/') {
                copy_str(error, error_cap,
                         "multiple stream filters are not supported");
                return NULL;
            }
        }
        if (strcmp(name, "FlateDecode") != 0 && strcmp(name, "Fl") != 0) {
            snprintf(error, error_cap, "stream filter /%s is not supported",
                     name);
            return NULL;
        }
    }
    {
        const unsigned char *predictor =
            find_key(dict, dict_end, "/Predictor");
        if (predictor) {
            long value;
            if (parse_int_at(predictor, dict_end, &value, NULL) == 0 &&
                value > 1) {
                copy_str(error, error_cap,
                         "FlateDecode with a PNG predictor is not supported");
                return NULL;
            }
        }
    }
    copy = inflate_data(pdf_data + object->stream_start, object->stream_len,
                        out_len);
    if (!copy)
        copy_str(error, error_cap, "FlateDecode stream could not be inflated");
    return copy;
}

static int parse_box(const unsigned char *dict, const unsigned char *dict_end,
                     const char *key, double box[4]) {
    const unsigned char *at = find_key(dict, dict_end, key);
    int i;
    if (!at) return -1;
    at = skip_ws(at, dict_end);
    if (at < dict_end && *at != '[') {
        int ref;
        struct pdf_object *object;
        if (parse_ref_at(at, dict_end, &ref, NULL) < 0) return -1;
        object = find_object(ref);
        if (!object) return -1;
        dict = pdf_data + object->body_start;
        dict_end = pdf_data + object->body_end;
        at = skip_ws(dict, dict_end);
    }
    if (at >= dict_end || *at != '[') return -1;
    at++;
    for (i = 0; i < 4; i++) {
        if (parse_number_at(at, dict_end, &box[i], &at) < 0) return -1;
    }
    if (box[2] <= box[0] || box[3] <= box[1]) return -1;
    return 0;
}

static int visited_nodes[MAX_PAGES];
static int visited_count;

static void walk_pages(int obj_num, double inherited_box[4],
                       int inherited_resources, size_t inherited_res_start,
                       size_t inherited_res_end, int depth) {
    struct pdf_object *object;
    const unsigned char *dict;
    const unsigned char *dict_end;
    double box[4];
    int resources_obj = inherited_resources;
    size_t res_start = inherited_res_start;
    size_t res_end = inherited_res_end;
    const unsigned char *kids_at;
    int i;
    if (depth > 32 || page_count >= MAX_PAGES) return;
    for (i = 0; i < visited_count; i++) {
        if (visited_nodes[i] == obj_num) return;
    }
    if (visited_count < MAX_PAGES) visited_nodes[visited_count++] = obj_num;
    object = find_object(obj_num);
    if (!object) return;
    dict = pdf_data + object->body_start;
    dict_end = pdf_data + object->dict_end;
    memcpy(box, inherited_box, sizeof(box));
    if (parse_box(dict, dict_end, "/CropBox", box) < 0)
        parse_box(dict, dict_end, "/MediaBox", box);
    {
        const unsigned char *resources_at =
            find_key(dict, dict_end, "/Resources");
        if (resources_at) {
            const unsigned char *at = skip_ws(resources_at, dict_end);
            int ref;
            if (parse_ref_at(at, dict_end, &ref, NULL) == 0) {
                resources_obj = ref;
                res_start = 0;
                res_end = 0;
            } else if (at + 1 < dict_end && at[0] == '<' && at[1] == '<') {
                int level = 0;
                const unsigned char *scan = at;
                resources_obj = -1;
                res_start = (size_t)(at - pdf_data);
                res_end = (size_t)(dict_end - pdf_data);
                while (scan + 1 < dict_end) {
                    if (scan[0] == '<' && scan[1] == '<') {
                        level++;
                        scan += 2;
                    } else if (scan[0] == '>' && scan[1] == '>') {
                        level--;
                        scan += 2;
                        if (level == 0) {
                            res_end = (size_t)(scan - pdf_data);
                            break;
                        }
                    } else {
                        scan++;
                    }
                }
            }
        }
    }
    kids_at = find_key(dict, dict_end, "/Kids");
    if (kids_at) {
        const unsigned char *at = skip_ws(kids_at, dict_end);
        int kids = 0;
        if (at < dict_end && *at == '[') {
            at++;
            while (at < dict_end && *at != ']') {
                int ref;
                const unsigned char *next;
                if (parse_ref_at(at, dict_end, &ref, &next) == 0) {
                    kids++;
                    walk_pages(ref, box, resources_obj, res_start, res_end,
                               depth + 1);
                    at = next;
                } else {
                    at++;
                }
            }
        }
        if (kids > 0) return;
    }
    if (page_count < MAX_PAGES) {
        struct pdf_page *page = &pages[page_count++];
        const unsigned char *rotate_at = find_key(dict, dict_end, "/Rotate");
        long rotate = 0;
        page->obj = obj_num;
        memcpy(page->box, box, sizeof(page->box));
        page->resources_obj = resources_obj;
        page->resources_start = res_start;
        page->resources_end = res_end;
        if (rotate_at)
            parse_int_at(rotate_at, dict_end, &rotate, NULL);
        page->rotate = (int)rotate;
    }
}

static int load_pdf(const char *path) {
    FILE *file;
    struct stat st;
    const unsigned char *root_at = NULL;
    const unsigned char *search;
    double default_box[4] = {0, 0, 612, 792};
    free_pdf();
    load_error[0] = 0;
    file = fopen(path, "rb");
    if (!file) {
        snprintf(load_error, sizeof(load_error), "Cannot open %s: %s",
                 base_name(path), strerror(errno));
        return -1;
    }
    if (fstat(fileno(file), &st) < 0 || st.st_size <= 0) {
        fclose(file);
        snprintf(load_error, sizeof(load_error), "%s is empty", base_name(path));
        return -1;
    }
    if (st.st_size > 64 * 1024 * 1024) {
        fclose(file);
        copy_str(load_error, sizeof(load_error),
                 "PDF is larger than the 64 MiB viewer limit");
        return -1;
    }
    pdf_len = (size_t)st.st_size;
    pdf_data = malloc(pdf_len + 1);
    if (!pdf_data) {
        fclose(file);
        copy_str(load_error, sizeof(load_error), "Out of memory");
        return -1;
    }
    if (fread(pdf_data, 1, pdf_len, file) != pdf_len) {
        fclose(file);
        free_pdf();
        copy_str(load_error, sizeof(load_error), "Could not read the PDF file");
        return -1;
    }
    fclose(file);
    pdf_data[pdf_len] = 0;
    if (pdf_len < 8 || memcmp(pdf_data, "%PDF-", 5) != 0) {
        free_pdf();
        snprintf(load_error, sizeof(load_error), "%s is not a PDF file",
                 base_name(path));
        return -1;
    }
    copy_str(current_path, sizeof(current_path), path);
    if (find_bytes(pdf_data, pdf_data + pdf_len, "/Encrypt")) {
        snprintf(load_error, sizeof(load_error),
                 "Encrypted PDFs are not supported");
        return -1;
    }
    scan_objects();
    search = pdf_data;
    while (1) {
        const unsigned char *hit =
            find_key(search, pdf_data + pdf_len, "/Root");
        int ref;
        if (!hit) break;
        if (parse_ref_at(hit, pdf_data + pdf_len, &ref, NULL) == 0)
            root_at = hit;
        search = hit;
    }
    if (root_at) {
        int root_ref;
        struct pdf_object *catalog;
        if (parse_ref_at(root_at, pdf_data + pdf_len, &root_ref, NULL) == 0 &&
            (catalog = find_object(root_ref)) != NULL) {
            const unsigned char *pages_at =
                find_key(pdf_data + catalog->body_start,
                         pdf_data + catalog->dict_end, "/Pages");
            int pages_ref;
            if (pages_at &&
                parse_ref_at(pages_at, pdf_data + catalog->dict_end,
                             &pages_ref, NULL) == 0) {
                visited_count = 0;
                walk_pages(pages_ref, default_box, -1, 0, 0, 0);
            }
        }
    }
    if (page_count == 0) {
        int i;
        for (i = 0; i < object_count && page_count < MAX_PAGES; i++) {
            const unsigned char *dict = pdf_data + objects[i].body_start;
            const unsigned char *dict_end = pdf_data + objects[i].dict_end;
            const unsigned char *type_at = find_key(dict, dict_end, "/Type");
            double box[4] = {0, 0, 612, 792};
            if (!type_at) continue;
            type_at = skip_ws(type_at, dict_end);
            if (type_at + 5 > dict_end || memcmp(type_at, "/Page", 5) != 0)
                continue;
            if (type_at + 5 < dict_end && !is_delimiter(type_at[5])) continue;
            if (parse_box(dict, dict_end, "/CropBox", box) < 0)
                parse_box(dict, dict_end, "/MediaBox", box);
            pages[page_count].obj = objects[i].num;
            memcpy(pages[page_count].box, box, sizeof(box));
            pages[page_count].resources_obj = -1;
            pages[page_count].resources_start = 0;
            pages[page_count].resources_end = 0;
            pages[page_count].rotate = 0;
            page_count++;
        }
    }
    if (page_count == 0) {
        if (find_bytes(pdf_data, pdf_data + pdf_len, "/ObjStm") ||
            find_bytes(pdf_data, pdf_data + pdf_len, "/XRef"))
            copy_str(load_error, sizeof(load_error),
                     "No readable pages: object streams and xref streams "
                     "are not supported");
        else
            copy_str(load_error, sizeof(load_error),
                     "No pages found in this PDF");
        return -1;
    }
    current_page = 0;
    scroll_x = 0;
    scroll_y = 0;
    return 0;
}

static void font_add_entry(struct pdf_font *font, int code, int unicode) {
    int i;
    for (i = 0; i < font->count; i++) {
        if (font->entries[i].code == code) {
            font->entries[i].unicode = unicode;
            return;
        }
    }
    if (font->count >= 8192) return;
    if (font->count == font->cap) {
        int cap = font->cap ? font->cap * 2 : 128;
        struct font_map_entry *grown =
            realloc(font->entries, (size_t)cap * sizeof(*grown));
        if (!grown) return;
        font->entries = grown;
        font->cap = cap;
    }
    font->entries[font->count].code = code;
    font->entries[font->count].unicode = unicode;
    font->count++;
}

static int parse_hex_token(const unsigned char *p, const unsigned char *end,
                           long *out, const unsigned char **next) {
    long value = 0;
    int digits = 0;
    p = skip_ws(p, end);
    if (p >= end || *p != '<') return -1;
    if (p + 1 < end && p[1] == '<') return -1;
    p++;
    while (p < end && *p != '>') {
        int digit;
        if (isspace(*p)) {
            p++;
            continue;
        }
        if (*p >= '0' && *p <= '9') digit = *p - '0';
        else if (*p >= 'a' && *p <= 'f') digit = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') digit = *p - 'A' + 10;
        else return -1;
        if (digits < 8) value = value * 16 + digit;
        digits++;
        p++;
    }
    if (p >= end) return -1;
    if (digits > 4) {
        int shift = (digits - 4) * 4;
        value = (value >> shift) & 0xffff;
    }
    *out = value;
    if (next) *next = p + 1;
    return 0;
}

static void parse_tounicode(struct pdf_font *font, const unsigned char *data,
                            size_t len) {
    const unsigned char *end = data + len;
    const unsigned char *at = data;
    while (at < end) {
        const unsigned char *bfchar = find_bytes(at, end, "beginbfchar");
        const unsigned char *bfrange = find_bytes(at, end, "beginbfrange");
        const unsigned char *section;
        const unsigned char *section_end;
        int is_range;
        if (!bfchar && !bfrange) break;
        if (bfchar && (!bfrange || bfchar < bfrange)) {
            section = bfchar + 11;
            section_end = find_bytes(section, end, "endbfchar");
            is_range = 0;
        } else {
            section = bfrange + 12;
            section_end = find_bytes(section, end, "endbfrange");
            is_range = 1;
        }
        if (!section_end) section_end = end;
        at = section;
        while (at < section_end) {
            long first;
            long second;
            const unsigned char *next;
            if (parse_hex_token(at, section_end, &first, &next) < 0) {
                at++;
                continue;
            }
            at = next;
            if (parse_hex_token(at, section_end, &second, &next) < 0) break;
            at = next;
            if (!is_range) {
                font_add_entry(font, (int)first, (int)second);
            } else {
                const unsigned char *scan = skip_ws(at, section_end);
                if (scan < section_end && *scan == '[') {
                    long code;
                    scan++;
                    for (code = first; code <= second && code - first < 4096;
                         code++) {
                        long unicode;
                        if (parse_hex_token(scan, section_end, &unicode,
                                            &next) < 0)
                            break;
                        font_add_entry(font, (int)code, (int)unicode);
                        scan = next;
                    }
                    at = scan;
                    while (at < section_end && *at != ']') at++;
                    if (at < section_end) at++;
                } else {
                    long unicode;
                    long code;
                    if (parse_hex_token(at, section_end, &unicode, &next) < 0)
                        break;
                    at = next;
                    for (code = first; code <= second && code - first < 4096;
                         code++)
                        font_add_entry(font, (int)code,
                                       (int)(unicode + (code - first)));
                }
            }
        }
        at = section_end;
    }
}

static void load_fonts_for_page(struct pdf_page *page) {
    const unsigned char *resources = NULL;
    const unsigned char *resources_end = NULL;
    const unsigned char *font_at;
    const unsigned char *at;
    free_fonts();
    if (page->resources_obj >= 0) {
        struct pdf_object *object = find_object(page->resources_obj);
        if (object) {
            resources = pdf_data + object->body_start;
            resources_end = pdf_data + object->dict_end;
        }
    } else if (page->resources_end > page->resources_start) {
        resources = pdf_data + page->resources_start;
        resources_end = pdf_data + page->resources_end;
    }
    if (!resources) return;
    font_at = find_key(resources, resources_end, "/Font");
    if (!font_at) return;
    at = skip_ws(font_at, resources_end);
    if (at + 1 >= resources_end || at[0] != '<' || at[1] != '<') {
        int ref;
        struct pdf_object *object;
        if (parse_ref_at(at, resources_end, &ref, NULL) < 0) return;
        object = find_object(ref);
        if (!object) return;
        at = pdf_data + object->body_start;
        resources_end = pdf_data + object->dict_end;
        at = skip_ws(at, resources_end);
        if (at + 1 >= resources_end || at[0] != '<' || at[1] != '<') return;
    }
    at += 2;
    while (at < resources_end && font_count < MAX_FONTS) {
        char name[64];
        size_t i = 0;
        int ref;
        const unsigned char *next;
        struct pdf_font *font;
        at = skip_ws(at, resources_end);
        if (at + 1 < resources_end && at[0] == '>' && at[1] == '>') break;
        if (at >= resources_end || *at != '/') {
            at++;
            continue;
        }
        at++;
        while (at < resources_end && !is_delimiter(*at) &&
               i + 1 < sizeof(name))
            name[i++] = (char)*at++;
        name[i] = 0;
        if (parse_ref_at(at, resources_end, &ref, &next) < 0) {
            const unsigned char *scan = skip_ws(at, resources_end);
            if (scan + 1 < resources_end && scan[0] == '<' && scan[1] == '<') {
                int level = 0;
                while (scan + 1 < resources_end) {
                    if (scan[0] == '<' && scan[1] == '<') {
                        level++;
                        scan += 2;
                    } else if (scan[0] == '>' && scan[1] == '>') {
                        level--;
                        scan += 2;
                        if (level == 0) break;
                    } else {
                        scan++;
                    }
                }
                at = scan;
            } else {
                at++;
            }
            continue;
        }
        at = next;
        font = &fonts[font_count];
        memset(font, 0, sizeof(*font));
        copy_str(font->name, sizeof(font->name), name);
        font_count++;
        {
            struct pdf_object *font_obj = find_object(ref);
            if (font_obj) {
                const unsigned char *dict = pdf_data + font_obj->body_start;
                const unsigned char *dict_end = pdf_data + font_obj->dict_end;
                const unsigned char *subtype =
                    find_key(dict, dict_end, "/Subtype");
                const unsigned char *encoding =
                    find_key(dict, dict_end, "/Encoding");
                const unsigned char *tounicode =
                    find_key(dict, dict_end, "/ToUnicode");
                int unicode_ref;
                if (subtype) {
                    subtype = skip_ws(subtype, dict_end);
                    if (subtype + 6 <= dict_end &&
                        memcmp(subtype, "/Type0", 6) == 0)
                        font->two_byte = 1;
                }
                if (encoding) {
                    encoding = skip_ws(encoding, dict_end);
                    if (encoding + 11 <= dict_end &&
                        memcmp(encoding, "/Identity", 9) == 0)
                        font->two_byte = 1;
                }
                if (tounicode &&
                    parse_ref_at(tounicode, dict_end, &unicode_ref, NULL) ==
                        0) {
                    struct pdf_object *unicode_obj = find_object(unicode_ref);
                    if (unicode_obj) {
                        size_t len = 0;
                        char error[120];
                        unsigned char *data =
                            decode_stream(unicode_obj, &len, error,
                                          sizeof(error));
                        if (data) {
                            parse_tounicode(font, data, len);
                            free(data);
                        }
                    }
                }
            }
        }
    }
}

static struct pdf_font *find_font(const char *name) {
    int i;
    for (i = 0; i < font_count; i++) {
        if (strcmp(fonts[i].name, name) == 0) return &fonts[i];
    }
    return NULL;
}

static int font_lookup(struct pdf_font *font, int code) {
    int i;
    if (!font) return -1;
    for (i = 0; i < font->count; i++) {
        if (font->entries[i].code == code) return font->entries[i].unicode;
    }
    return -1;
}

static int append_utf8(char *out, size_t cap, size_t *len, int codepoint) {
    char encoded[4];
    int count;
    int i;
    if (codepoint < 0x80) {
        encoded[0] = (char)codepoint;
        count = 1;
    } else if (codepoint < 0x800) {
        encoded[0] = (char)(0xc0 | (codepoint >> 6));
        encoded[1] = (char)(0x80 | (codepoint & 0x3f));
        count = 2;
    } else if (codepoint < 0x10000) {
        encoded[0] = (char)(0xe0 | (codepoint >> 12));
        encoded[1] = (char)(0x80 | ((codepoint >> 6) & 0x3f));
        encoded[2] = (char)(0x80 | (codepoint & 0x3f));
        count = 3;
    } else {
        encoded[0] = (char)(0xf0 | (codepoint >> 18));
        encoded[1] = (char)(0x80 | ((codepoint >> 12) & 0x3f));
        encoded[2] = (char)(0x80 | ((codepoint >> 6) & 0x3f));
        encoded[3] = (char)(0x80 | (codepoint & 0x3f));
        count = 4;
    }
    if (*len + (size_t)count + 1 > cap) return -1;
    for (i = 0; i < count; i++) out[(*len)++] = encoded[i];
    out[*len] = 0;
    return 0;
}

static int winansi_codepoint(unsigned char byte) {
    static const int table[32] = {
        0x20ac, 0x81, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x8d, 0x017d, 0x8f,
        0x90, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x9d, 0x017e, 0x0178};
    if (byte >= 0x80 && byte < 0xa0) return table[byte - 0x80];
    return byte;
}

static char *decode_text_bytes(struct pdf_font *font,
                               const unsigned char *bytes, size_t len,
                               int *char_count) {
    size_t cap = len * 4 + 16;
    size_t out_len = 0;
    size_t i = 0;
    char *out = malloc(cap);
    *char_count = 0;
    if (!out) return NULL;
    out[0] = 0;
    while (i < len) {
        int codepoint;
        if (font && font->two_byte && i + 1 < len) {
            int code = (bytes[i] << 8) | bytes[i + 1];
            int mapped = font_lookup(font, code);
            codepoint = mapped >= 0 ? mapped : '?';
            i += 2;
        } else {
            int mapped = font_lookup(font, bytes[i]);
            if (mapped >= 0)
                codepoint = mapped;
            else if (font && font->count > 0 && font->two_byte)
                codepoint = '?';
            else
                codepoint = winansi_codepoint(bytes[i]);
            i++;
        }
        if (codepoint == 0) codepoint = ' ';
        if (codepoint < 32 && codepoint != '\t') codepoint = ' ';
        append_utf8(out, cap, &out_len, codepoint);
        (*char_count)++;
    }
    return out;
}

static void render_add(int kind, double x, double y, double x2, double y2,
                       double size, uint32_t color, int filled, char *text) {
    struct draw_item *item;
    if (render.count >= 20000) {
        free(text);
        return;
    }
    if (render.count == render.cap) {
        int cap = render.cap ? render.cap * 2 : 256;
        struct draw_item *grown =
            realloc(render.items, (size_t)cap * sizeof(*grown));
        if (!grown) {
            free(text);
            return;
        }
        render.items = grown;
        render.cap = cap;
    }
    item = &render.items[render.count++];
    item->kind = kind;
    item->x = x;
    item->y = y;
    item->x2 = x2;
    item->y2 = y2;
    item->size = size;
    item->color = color;
    item->filled = filled;
    item->text = text;
    if (kind == 0) render.text_items++;
}

struct operand {
    int type;
    double num;
    char name[64];
    unsigned char *bytes;
    size_t len;
    struct operand *items;
    int count;
};

static void free_operand(struct operand *operand) {
    int i;
    free(operand->bytes);
    for (i = 0; i < operand->count; i++) free_operand(&operand->items[i]);
    free(operand->items);
    memset(operand, 0, sizeof(*operand));
}

static const unsigned char *parse_pdf_string(const unsigned char *p,
                                             const unsigned char *end,
                                             unsigned char **out,
                                             size_t *out_len) {
    size_t cap = 64;
    size_t len = 0;
    int depth = 1;
    unsigned char *buffer = malloc(cap);
    *out = NULL;
    *out_len = 0;
    if (!buffer) return end;
    p++;
    while (p < end && depth > 0) {
        unsigned char c = *p++;
        if (c == '\\') {
            unsigned char escaped;
            if (p >= end) break;
            escaped = *p++;
            if (escaped == 'n') c = '\n';
            else if (escaped == 'r') c = '\r';
            else if (escaped == 't') c = '\t';
            else if (escaped == 'b') c = '\b';
            else if (escaped == 'f') c = '\f';
            else if (escaped == '(' || escaped == ')' || escaped == '\\')
                c = escaped;
            else if (escaped >= '0' && escaped <= '7') {
                int value = escaped - '0';
                int digits = 1;
                while (digits < 3 && p < end && *p >= '0' && *p <= '7') {
                    value = value * 8 + (*p - '0');
                    p++;
                    digits++;
                }
                c = (unsigned char)(value & 0xff);
            } else if (escaped == '\r' || escaped == '\n') {
                if (escaped == '\r' && p < end && *p == '\n') p++;
                continue;
            } else {
                c = escaped;
            }
        } else if (c == '(') {
            depth++;
        } else if (c == ')') {
            depth--;
            if (depth == 0) break;
        }
        if (len == cap) {
            unsigned char *grown;
            cap *= 2;
            grown = realloc(buffer, cap);
            if (!grown) {
                free(buffer);
                return end;
            }
            buffer = grown;
        }
        buffer[len++] = c;
    }
    *out = buffer;
    *out_len = len;
    return p;
}

static const unsigned char *parse_hex_string(const unsigned char *p,
                                             const unsigned char *end,
                                             unsigned char **out,
                                             size_t *out_len) {
    size_t cap = 64;
    size_t len = 0;
    int high = -1;
    unsigned char *buffer = malloc(cap);
    *out = NULL;
    *out_len = 0;
    if (!buffer) return end;
    p++;
    while (p < end && *p != '>') {
        int digit = -1;
        if (*p >= '0' && *p <= '9') digit = *p - '0';
        else if (*p >= 'a' && *p <= 'f') digit = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') digit = *p - 'A' + 10;
        p++;
        if (digit < 0) continue;
        if (high < 0) {
            high = digit;
        } else {
            if (len == cap) {
                unsigned char *grown;
                cap *= 2;
                grown = realloc(buffer, cap);
                if (!grown) {
                    free(buffer);
                    return end;
                }
                buffer = grown;
            }
            buffer[len++] = (unsigned char)((high << 4) | digit);
            high = -1;
        }
    }
    if (p < end && *p == '>') p++;
    if (high >= 0) {
        if (len == cap) {
            unsigned char *grown = realloc(buffer, cap + 1);
            if (!grown) {
                free(buffer);
                return end;
            }
            buffer = grown;
        }
        buffer[len++] = (unsigned char)(high << 4);
    }
    *out = buffer;
    *out_len = len;
    return p;
}

struct content_state {
    double matrix[6];
    double saved_matrix[16][6];
    uint32_t fill_color;
    uint32_t stroke_color;
    uint32_t saved_fill[16];
    uint32_t saved_stroke[16];
    int saved_count;
    double text_x;
    double text_y;
    double line_x;
    double line_y;
    double font_size;
    double leading;
    double char_spacing;
    double word_spacing;
    double horiz_scale;
    char font_name[64];
    double path_x;
    double path_y;
    double start_x;
    double start_y;
    int have_path;
};

static uint32_t rgb_color(double r, double g, double b) {
    int ri = (int)(r * 255.0 + 0.5);
    int gi = (int)(g * 255.0 + 0.5);
    int bi = (int)(b * 255.0 + 0.5);
    if (ri < 0) ri = 0;
    if (ri > 255) ri = 255;
    if (gi < 0) gi = 0;
    if (gi > 255) gi = 255;
    if (bi < 0) bi = 0;
    if (bi > 255) bi = 255;
    return GUI_RGB(ri, gi, bi);
}

static void transform_point(struct content_state *state, double x, double y,
                            double *out_x, double *out_y) {
    *out_x = state->matrix[0] * x + state->matrix[2] * y + state->matrix[4];
    *out_y = state->matrix[1] * x + state->matrix[3] * y + state->matrix[5];
}

static double matrix_scale(struct content_state *state) {
    double a = state->matrix[0];
    double b = state->matrix[1];
    double scale = a * a + b * b;
    double guess;
    int i;
    if (scale <= 0.0) return 1.0;
    guess = scale;
    for (i = 0; i < 8; i++) guess = (guess + scale / guess) / 2.0;
    return guess;
}

struct pending_path {
    int kind;
    double x;
    double y;
    double x2;
    double y2;
};

static struct pending_path pending[4096];
static int pending_count;

static void pending_add(int kind, double x, double y, double x2, double y2) {
    if (pending_count >= 4096) return;
    pending[pending_count].kind = kind;
    pending[pending_count].x = x;
    pending[pending_count].y = y;
    pending[pending_count].x2 = x2;
    pending[pending_count].y2 = y2;
    pending_count++;
}

static void paint_path(struct content_state *state, int fill, int stroke) {
    int i;
    for (i = 0; i < pending_count; i++) {
        if (fill)
            render_add(pending[i].kind, pending[i].x, pending[i].y,
                       pending[i].x2, pending[i].y2, 0, state->fill_color, 1,
                       NULL);
        if (stroke)
            render_add(pending[i].kind, pending[i].x, pending[i].y,
                       pending[i].x2, pending[i].y2, 0, state->stroke_color,
                       0, NULL);
    }
    pending_count = 0;
    state->have_path = 0;
}

static void show_text(struct content_state *state, const unsigned char *bytes,
                      size_t len, double extra_advance) {
    struct pdf_font *font = find_font(state->font_name);
    int chars = 0;
    char *text = decode_text_bytes(font, bytes, len, &chars);
    double x;
    double y;
    double size;
    if (!text) return;
    if (chars == 0) {
        free(text);
        return;
    }
    transform_point(state, state->text_x, state->text_y, &x, &y);
    size = state->font_size * matrix_scale(state);
    if (size <= 0) size = 12;
    render_add(0, x, y, 0, 0, size, state->fill_color, 1, text);
    state->text_x += (chars * state->font_size * 0.5 +
                      chars * state->char_spacing) *
                         state->horiz_scale / 100.0 +
                     extra_advance;
}

static double operand_num(struct operand *stack, int count, int index) {
    if (index < 0 || index >= count) return 0.0;
    return stack[index].num;
}

static void handle_operator(struct content_state *state, const char *op,
                            struct operand *stack, int count) {
    if (strcmp(op, "BT") == 0) {
        state->text_x = 0;
        state->text_y = 0;
        state->line_x = 0;
        state->line_y = 0;
    } else if (strcmp(op, "Tf") == 0 && count >= 2) {
        copy_str(state->font_name, sizeof(state->font_name), stack[0].name);
        state->font_size = stack[1].num;
    } else if (strcmp(op, "Td") == 0 && count >= 2) {
        state->line_x += stack[0].num;
        state->line_y += stack[1].num;
        state->text_x = state->line_x;
        state->text_y = state->line_y;
    } else if (strcmp(op, "TD") == 0 && count >= 2) {
        state->leading = -stack[1].num;
        state->line_x += stack[0].num;
        state->line_y += stack[1].num;
        state->text_x = state->line_x;
        state->text_y = state->line_y;
    } else if (strcmp(op, "Tm") == 0 && count >= 6) {
        double scale = stack[0].num;
        if (scale < 0) scale = -scale;
        if (scale > 0.01 && state->font_size > 0 && scale != 1.0 &&
            state->font_size <= 1.0)
            state->font_size = scale;
        state->line_x = stack[4].num;
        state->line_y = stack[5].num;
        state->text_x = state->line_x;
        state->text_y = state->line_y;
    } else if (strcmp(op, "T*") == 0) {
        state->line_y -= state->leading ? state->leading : state->font_size * 1.2;
        state->text_x = state->line_x;
        state->text_y = state->line_y;
    } else if (strcmp(op, "TL") == 0 && count >= 1) {
        state->leading = stack[0].num;
    } else if (strcmp(op, "Tc") == 0 && count >= 1) {
        state->char_spacing = stack[0].num;
    } else if (strcmp(op, "Tw") == 0 && count >= 1) {
        state->word_spacing = stack[0].num;
    } else if (strcmp(op, "Tz") == 0 && count >= 1) {
        state->horiz_scale = stack[0].num ? stack[0].num : 100;
    } else if (strcmp(op, "Tj") == 0 && count >= 1 &&
               stack[count - 1].type == 2) {
        show_text(state, stack[count - 1].bytes, stack[count - 1].len, 0);
    } else if ((strcmp(op, "'") == 0 || strcmp(op, "\"") == 0) && count >= 1 &&
               stack[count - 1].type == 2) {
        state->line_y -= state->leading ? state->leading : state->font_size * 1.2;
        state->text_x = state->line_x;
        state->text_y = state->line_y;
        show_text(state, stack[count - 1].bytes, stack[count - 1].len, 0);
    } else if (strcmp(op, "TJ") == 0 && count >= 1 &&
               stack[count - 1].type == 3) {
        struct operand *array = &stack[count - 1];
        int i;
        for (i = 0; i < array->count; i++) {
            if (array->items[i].type == 2) {
                show_text(state, array->items[i].bytes, array->items[i].len, 0);
            } else if (array->items[i].type == 0) {
                double adjust = -array->items[i].num / 1000.0 *
                                state->font_size;
                state->text_x += adjust;
                if (adjust > state->font_size * 0.22) {
                    double x;
                    double y;
                    transform_point(state, state->text_x, state->text_y, &x,
                                    &y);
                    render_add(0, x, y, 0, 0,
                               state->font_size * matrix_scale(state),
                               state->fill_color, 1, strdup(" "));
                }
            }
        }
    } else if (strcmp(op, "rg") == 0 && count >= 3) {
        state->fill_color =
            rgb_color(stack[0].num, stack[1].num, stack[2].num);
    } else if (strcmp(op, "RG") == 0 && count >= 3) {
        state->stroke_color =
            rgb_color(stack[0].num, stack[1].num, stack[2].num);
    } else if (strcmp(op, "g") == 0 && count >= 1) {
        state->fill_color = rgb_color(stack[0].num, stack[0].num, stack[0].num);
    } else if (strcmp(op, "G") == 0 && count >= 1) {
        state->stroke_color =
            rgb_color(stack[0].num, stack[0].num, stack[0].num);
    } else if (strcmp(op, "k") == 0 && count >= 4) {
        double c = stack[0].num;
        double m = stack[1].num;
        double y = stack[2].num;
        double k = stack[3].num;
        state->fill_color =
            rgb_color((1 - c) * (1 - k), (1 - m) * (1 - k), (1 - y) * (1 - k));
    } else if (strcmp(op, "K") == 0 && count >= 4) {
        double c = stack[0].num;
        double m = stack[1].num;
        double y = stack[2].num;
        double k = stack[3].num;
        state->stroke_color =
            rgb_color((1 - c) * (1 - k), (1 - m) * (1 - k), (1 - y) * (1 - k));
    } else if (strcmp(op, "q") == 0) {
        if (state->saved_count < 16) {
            memcpy(state->saved_matrix[state->saved_count], state->matrix,
                   sizeof(state->matrix));
            state->saved_fill[state->saved_count] = state->fill_color;
            state->saved_stroke[state->saved_count] = state->stroke_color;
            state->saved_count++;
        }
    } else if (strcmp(op, "Q") == 0) {
        if (state->saved_count > 0) {
            state->saved_count--;
            memcpy(state->matrix, state->saved_matrix[state->saved_count],
                   sizeof(state->matrix));
            state->fill_color = state->saved_fill[state->saved_count];
            state->stroke_color = state->saved_stroke[state->saved_count];
        }
    } else if (strcmp(op, "cm") == 0 && count >= 6) {
        double m[6];
        double old[6];
        int i;
        for (i = 0; i < 6; i++) m[i] = stack[i].num;
        memcpy(old, state->matrix, sizeof(old));
        state->matrix[0] = m[0] * old[0] + m[1] * old[2];
        state->matrix[1] = m[0] * old[1] + m[1] * old[3];
        state->matrix[2] = m[2] * old[0] + m[3] * old[2];
        state->matrix[3] = m[2] * old[1] + m[3] * old[3];
        state->matrix[4] = m[4] * old[0] + m[5] * old[2] + old[4];
        state->matrix[5] = m[4] * old[1] + m[5] * old[3] + old[5];
    } else if (strcmp(op, "m") == 0 && count >= 2) {
        transform_point(state, stack[0].num, stack[1].num, &state->path_x,
                        &state->path_y);
        state->start_x = state->path_x;
        state->start_y = state->path_y;
        state->have_path = 1;
    } else if (strcmp(op, "l") == 0 && count >= 2) {
        double x;
        double y;
        transform_point(state, stack[0].num, stack[1].num, &x, &y);
        if (state->have_path)
            pending_add(1, state->path_x, state->path_y, x, y);
        state->path_x = x;
        state->path_y = y;
        state->have_path = 1;
    } else if ((strcmp(op, "c") == 0 && count >= 6) ||
               (strcmp(op, "v") == 0 && count >= 4) ||
               (strcmp(op, "y") == 0 && count >= 4)) {
        double x;
        double y;
        transform_point(state, operand_num(stack, count, count - 2),
                        operand_num(stack, count, count - 1), &x, &y);
        if (state->have_path)
            pending_add(1, state->path_x, state->path_y, x, y);
        state->path_x = x;
        state->path_y = y;
        state->have_path = 1;
    } else if (strcmp(op, "h") == 0) {
        if (state->have_path)
            pending_add(1, state->path_x, state->path_y, state->start_x,
                        state->start_y);
        state->path_x = state->start_x;
        state->path_y = state->start_y;
    } else if (strcmp(op, "re") == 0 && count >= 4) {
        double x1;
        double y1;
        double x2;
        double y2;
        transform_point(state, stack[0].num, stack[1].num, &x1, &y1);
        transform_point(state, stack[0].num + stack[2].num,
                        stack[1].num + stack[3].num, &x2, &y2);
        pending_add(2, x1, y1, x2, y2);
        state->have_path = 1;
    } else if (strcmp(op, "S") == 0) {
        paint_path(state, 0, 1);
    } else if (strcmp(op, "s") == 0) {
        if (state->have_path)
            pending_add(1, state->path_x, state->path_y, state->start_x,
                        state->start_y);
        paint_path(state, 0, 1);
    } else if (strcmp(op, "f") == 0 || strcmp(op, "F") == 0 ||
               strcmp(op, "f*") == 0) {
        paint_path(state, 1, 0);
    } else if (strcmp(op, "B") == 0 || strcmp(op, "B*") == 0) {
        paint_path(state, 1, 1);
    } else if (strcmp(op, "b") == 0 || strcmp(op, "b*") == 0) {
        if (state->have_path)
            pending_add(1, state->path_x, state->path_y, state->start_x,
                        state->start_y);
        paint_path(state, 1, 1);
    } else if (strcmp(op, "n") == 0) {
        pending_count = 0;
        state->have_path = 0;
    } else if (strcmp(op, "Do") == 0) {
        render.image_ops++;
    } else if (strcmp(op, "sh") == 0 || strcmp(op, "BI") == 0) {
        render.unsupported_ops++;
    }
}

static void parse_content(const unsigned char *data, size_t len) {
    struct content_state state;
    struct operand stack[64];
    int stack_count = 0;
    const unsigned char *p = data;
    const unsigned char *end = data + len;
    memset(&state, 0, sizeof(state));
    memset(stack, 0, sizeof(stack));
    state.matrix[0] = 1;
    state.matrix[3] = 1;
    state.fill_color = GUI_BLACK;
    state.stroke_color = GUI_BLACK;
    state.font_size = 12;
    state.horiz_scale = 100;
    pending_count = 0;
    while (p < end) {
        struct operand operand;
        memset(&operand, 0, sizeof(operand));
        p = skip_ws(p, end);
        if (p >= end) break;
        if (*p == '(') {
            operand.type = 2;
            p = parse_pdf_string(p, end, &operand.bytes, &operand.len);
        } else if (*p == '<' && p + 1 < end && p[1] == '<') {
            int level = 0;
            operand.type = 4;
            while (p + 1 < end) {
                if (p[0] == '<' && p[1] == '<') {
                    level++;
                    p += 2;
                } else if (p[0] == '>' && p[1] == '>') {
                    level--;
                    p += 2;
                    if (level == 0) break;
                } else {
                    p++;
                }
            }
        } else if (*p == '<') {
            operand.type = 2;
            p = parse_hex_string(p, end, &operand.bytes, &operand.len);
        } else if (*p == '[') {
            int cap = 0;
            operand.type = 3;
            p++;
            for (;;) {
                struct operand item;
                memset(&item, 0, sizeof(item));
                p = skip_ws(p, end);
                if (p >= end || *p == ']') {
                    if (p < end) p++;
                    break;
                }
                if (*p == '(') {
                    item.type = 2;
                    p = parse_pdf_string(p, end, &item.bytes, &item.len);
                } else if (*p == '<' && !(p + 1 < end && p[1] == '<')) {
                    item.type = 2;
                    p = parse_hex_string(p, end, &item.bytes, &item.len);
                } else if (*p == '/') {
                    size_t i = 0;
                    item.type = 1;
                    p++;
                    while (p < end && !is_delimiter(*p) &&
                           i + 1 < sizeof(item.name))
                        item.name[i++] = (char)*p++;
                    item.name[i] = 0;
                } else {
                    double value;
                    const unsigned char *next;
                    if (parse_number_at(p, end, &value, &next) < 0) {
                        p++;
                        continue;
                    }
                    item.type = 0;
                    item.num = value;
                    p = next;
                }
                if (operand.count == cap) {
                    int grown_cap = cap ? cap * 2 : 16;
                    struct operand *grown =
                        realloc(operand.items,
                                (size_t)grown_cap * sizeof(*grown));
                    if (!grown) {
                        free_operand(&item);
                        break;
                    }
                    operand.items = grown;
                    cap = grown_cap;
                }
                operand.items[operand.count++] = item;
            }
        } else if (*p == '/') {
            size_t i = 0;
            operand.type = 1;
            p++;
            while (p < end && !is_delimiter(*p) &&
                   i + 1 < sizeof(operand.name))
                operand.name[i++] = (char)*p++;
            operand.name[i] = 0;
        } else if (isdigit(*p) || *p == '-' || *p == '+' || *p == '.') {
            double value;
            const unsigned char *next;
            if (parse_number_at(p, end, &value, &next) == 0 &&
                (next >= end || is_delimiter(*next))) {
                operand.type = 0;
                operand.num = value;
                p = next;
            } else {
                char op[32];
                size_t i = 0;
                while (p < end && !is_delimiter(*p) && i + 1 < sizeof(op))
                    op[i++] = (char)*p++;
                op[i] = 0;
                handle_operator(&state, op, stack, stack_count);
                while (stack_count > 0) free_operand(&stack[--stack_count]);
                continue;
            }
        } else {
            char op[32];
            size_t i = 0;
            if (*p == '\'' || *p == '"') {
                op[i++] = (char)*p++;
            } else {
                while (p < end && !is_delimiter(*p) && i + 1 < sizeof(op))
                    op[i++] = (char)*p++;
            }
            op[i] = 0;
            if (i == 0) {
                p++;
                continue;
            }
            if (strcmp(op, "BI") == 0) {
                const unsigned char *image_end = find_bytes(p, end, " EI");
                render.unsupported_ops++;
                p = image_end ? image_end + 3 : end;
                while (stack_count > 0) free_operand(&stack[--stack_count]);
                continue;
            }
            handle_operator(&state, op, stack, stack_count);
            while (stack_count > 0) free_operand(&stack[--stack_count]);
            continue;
        }
        if (stack_count < 64) {
            stack[stack_count++] = operand;
        } else {
            free_operand(&operand);
        }
    }
    while (stack_count > 0) free_operand(&stack[--stack_count]);
    pending_count = 0;
}

static int build_render(int page_index) {
    struct pdf_page *page;
    struct pdf_object *object;
    const unsigned char *dict;
    const unsigned char *dict_end;
    const unsigned char *contents_at;
    int refs[64];
    int ref_count = 0;
    int i;
    if (render_page == page_index) return 0;
    free_render();
    if (page_index < 0 || page_index >= page_count) return -1;
    page = &pages[page_index];
    load_fonts_for_page(page);
    object = find_object(page->obj);
    if (!object) {
        copy_str(render.note, sizeof(render.note), "Page object is missing");
        render_page = page_index;
        return 0;
    }
    dict = pdf_data + object->body_start;
    dict_end = pdf_data + object->dict_end;
    contents_at = find_key(dict, dict_end, "/Contents");
    if (!contents_at) {
        copy_str(render.note, sizeof(render.note),
                 "Page has no content stream");
        render_page = page_index;
        return 0;
    }
    contents_at = skip_ws(contents_at, dict_end);
    if (contents_at < dict_end && *contents_at == '[') {
        const unsigned char *at = contents_at + 1;
        while (at < dict_end && *at != ']' && ref_count < 64) {
            int ref;
            const unsigned char *next;
            if (parse_ref_at(at, dict_end, &ref, &next) == 0) {
                refs[ref_count++] = ref;
                at = next;
            } else {
                at++;
            }
        }
    } else {
        int ref;
        if (parse_ref_at(contents_at, dict_end, &ref, NULL) == 0)
            refs[ref_count++] = ref;
    }
    if (ref_count == 0) {
        copy_str(render.note, sizeof(render.note),
                 "Page content reference could not be read");
        render_page = page_index;
        return 0;
    }
    for (i = 0; i < ref_count; i++) {
        struct pdf_object *content = find_object(refs[i]);
        size_t len = 0;
        char error[180];
        unsigned char *data;
        if (!content) {
            copy_str(render.note, sizeof(render.note),
                     "A content stream object is missing");
            continue;
        }
        data = decode_stream(content, &len, error, sizeof(error));
        if (!data) {
            copy_str(render.note, sizeof(render.note), error);
            continue;
        }
        parse_content(data, len);
        free(data);
    }
    if (page->rotate % 360 != 0 && !render.note[0])
        snprintf(render.note, sizeof(render.note),
                 "Page rotation %d is not applied", page->rotate);
    if (render.image_ops > 0 && !render.note[0])
        snprintf(render.note, sizeof(render.note),
                 "%d image/form XObject(s) not rendered", render.image_ops);
    if (render.unsupported_ops > 0 && !render.note[0])
        snprintf(render.note, sizeof(render.note),
                 "%d shading/inline-image operation(s) not rendered",
                 render.unsupported_ops);
    if (render.text_items == 0 && !render.note[0])
        copy_str(render.note, sizeof(render.note),
                 "No extractable text on this page");
    render_page = page_index;
    return 0;
}

static void print_page_text(int page_index) {
    int i;
    double prev_y = 0;
    double prev_x = 0;
    int have_prev = 0;
    build_render(page_index);
    for (i = 0; i < render.count; i++) {
        struct draw_item *item = &render.items[i];
        if (item->kind != 0 || !item->text) continue;
        if (have_prev) {
            double dy = item->y - prev_y;
            if (dy < 0) dy = -dy;
            if (dy > (item->size > 4 ? item->size * 0.4 : 2.0))
                printf("\n");
            else if (item->x > prev_x + item->size * 0.35)
                printf(" ");
        }
        printf("%s", item->text);
        prev_y = item->y;
        prev_x = item->x + (double)strlen(item->text) * item->size * 0.5;
        have_prev = 1;
    }
    if (have_prev) printf("\n");
    if (render.note[0]) printf("[note: %s]\n", render.note);
}

static void usage(void) {
    printf("usage: pdfviewer [FILE.pdf]\n");
    printf("       pdfviewer --dump FILE.pdf\n");
    printf("       pdfviewer --check FILE.pdf\n");
    printf("Supported: uncompressed and FlateDecode content streams, simple\n");
    printf("text (Tj/TJ) with WinAnsi or ToUnicode maps, lines and rectangles.\n");
    printf("Not supported: encryption, object/xref streams, embedded font\n");
    printf("glyph rendering, images, shadings and page rotation.\n");
}

static int cli_dump(const char *path, int check_only) {
    int i;
    if (load_pdf(path) < 0) {
        fprintf(stderr, "pdfviewer: %s\n", load_error);
        return 1;
    }
    printf("%s: %d page(s)\n", path, page_count);
    for (i = 0; i < page_count; i++) {
        build_render(i);
        printf("--- page %d/%d %.0fx%.0f pt, %d text run(s), %d item(s) ---\n",
               i + 1, page_count, pages[i].box[2] - pages[i].box[0],
               pages[i].box[3] - pages[i].box[1], render.text_items,
               render.count);
        if (!check_only) print_page_text(i);
        else if (render.note[0]) printf("[note: %s]\n", render.note);
    }
    free_pdf();
    return 0;
}

static void update_status(void) {
    if (load_error[0]) {
        copy_str(status_text, sizeof(status_text), load_error);
        return;
    }
    if (page_count == 0) {
        copy_str(status_text, sizeof(status_text), "No PDF loaded");
        return;
    }
    build_render(current_page);
    if (render.note[0])
        snprintf(status_text, sizeof(status_text), "Page %d/%d  %d%%  %s",
                 current_page + 1, page_count, zoom_levels[zoom_index],
                 render.note);
    else
        snprintf(status_text, sizeof(status_text), "Page %d/%d  %d%%",
                 current_page + 1, page_count, zoom_levels[zoom_index]);
}

static void draw_limits(int x, int y) {
    gui_text(gui, win, x, y, 1, COL_MUTED,
             "Supported: uncompressed and FlateDecode streams, simple text,");
    gui_text(gui, win, x, y + 20, 1, COL_MUTED,
             "lines and rectangles, WinAnsi and ToUnicode text maps.");
    gui_text(gui, win, x, y + 40, 1, COL_MUTED,
             "Not supported: encryption, object/xref streams, images,");
    gui_text(gui, win, x, y + 60, 1, COL_MUTED,
             "embedded font glyphs, shadings and page rotation.");
}

static void draw_all(void) {
    int area_x = 12;
    int area_y = 56;
    int area_w = win_w - 24;
    int area_h = win_h - 56 - 42;
    char line[PATH_LEN + 80];
    gui_clear(gui, win, COL_TOOLBAR);
    gui_button(gui, win, WIDGET_PREV, 12, 10, 72, 34, "Prev");
    gui_button(gui, win, WIDGET_NEXT, 90, 10, 72, 34, "Next");
    gui_button(gui, win, WIDGET_ZOOM_OUT, 168, 10, 72, 34, "Zoom -");
    gui_button(gui, win, WIDGET_ZOOM_IN, 246, 10, 72, 34, "Zoom +");
    gui_button(gui, win, WIDGET_FIT, 324, 10, 56, 34, "Fit");
    gui_button(gui, win, WIDGET_OPEN, 386, 10, 64, 34, "Open");
    gui_fill_rect(gui, win, area_x, area_y, area_w, area_h, COL_BG);
    if (page_count > 0 && !load_error[0]) {
        struct pdf_page *page = &pages[current_page];
        double page_w = page->box[2] - page->box[0];
        double page_h = page->box[3] - page->box[1];
        double fit = area_w / page_w;
        double scale;
        int pixel_w;
        int pixel_h;
        int origin_x;
        int origin_y;
        int i;
        if (area_h / page_h < fit) fit = area_h / page_h;
        scale = fit * zoom_levels[zoom_index] / 100.0;
        pixel_w = (int)(page_w * scale);
        pixel_h = (int)(page_h * scale);
        if (scroll_x < 0) scroll_x = 0;
        if (scroll_y < 0) scroll_y = 0;
        if (pixel_w > area_w && scroll_x > pixel_w - area_w)
            scroll_x = pixel_w - area_w;
        if (pixel_h > area_h && scroll_y > pixel_h - area_h)
            scroll_y = pixel_h - area_h;
        if (pixel_w <= area_w) scroll_x = 0;
        if (pixel_h <= area_h) scroll_y = 0;
        origin_x = area_x + (pixel_w < area_w ? (area_w - pixel_w) / 2 : 0) -
                   scroll_x;
        origin_y = area_y + (pixel_h < area_h ? (area_h - pixel_h) / 2 : 0) -
                   scroll_y;
        build_render(current_page);
        gui_fill_rect(gui, win, origin_x, origin_y, pixel_w, pixel_h,
                      GUI_WHITE);
        for (i = 0; i < render.count; i++) {
            struct draw_item *item = &render.items[i];
            int x1 = origin_x + (int)((item->x - page->box[0]) * scale);
            int y1 = origin_y + (int)((page->box[3] - item->y) * scale);
            if (item->kind == 1) {
                int x2 = origin_x + (int)((item->x2 - page->box[0]) * scale);
                int y2 = origin_y + (int)((page->box[3] - item->y2) * scale);
                gui_line(gui, win, x1, y1, x2, y2, item->color);
            } else if (item->kind == 2) {
                int x2 = origin_x + (int)((item->x2 - page->box[0]) * scale);
                int y2 = origin_y + (int)((page->box[3] - item->y2) * scale);
                int left = x1 < x2 ? x1 : x2;
                int top = y1 < y2 ? y1 : y2;
                int width = x1 < x2 ? x2 - x1 : x1 - x2;
                int height = y1 < y2 ? y2 - y1 : y1 - y2;
                if (width < 1) width = 1;
                if (height < 1) height = 1;
                if (item->filled) {
                    gui_fill_rect(gui, win, left, top, width, height,
                                  item->color);
                } else {
                    gui_line(gui, win, left, top, left + width - 1, top,
                             item->color);
                    gui_line(gui, win, left, top + height - 1,
                             left + width - 1, top + height - 1, item->color);
                    gui_line(gui, win, left, top, left, top + height - 1,
                             item->color);
                    gui_line(gui, win, left + width - 1, top,
                             left + width - 1, top + height - 1, item->color);
                }
            } else if (item->kind == 0 && item->text) {
                double rendered = item->size * scale;
                int text_scale = (int)(rendered / 16.0 + 0.5);
                int max_chars;
                char clipped[160];
                size_t len;
                if (text_scale < 1) text_scale = 1;
                if (text_scale > 4) text_scale = 4;
                if (x1 < area_x - 200 || x1 > area_x + area_w ||
                    y1 < area_y - 40 || y1 > area_y + area_h)
                    continue;
                max_chars = (origin_x + pixel_w - x1) / (8 * text_scale);
                if (max_chars <= 0) continue;
                copy_str(clipped, sizeof(clipped), item->text);
                len = strlen(clipped);
                while (len > (size_t)max_chars * 2 && len > 0) {
                    len--;
                    clipped[len] = 0;
                }
                while (len > 0 && (clipped[len - 1] & 0xc0) == 0x80) {
                    len--;
                    clipped[len] = 0;
                }
                if (len > 0 && (clipped[len - 1] & 0xe0) == 0xc0)
                    clipped[--len] = 0;
                gui_text(gui, win, x1, y1 - 13 * text_scale, text_scale,
                         item->color, clipped);
            }
        }
        gui_fill_rect(gui, win, 0, 0, win_w, area_y, COL_TOOLBAR);
        gui_fill_rect(gui, win, 0, area_y + area_h, win_w,
                      win_h - area_y - area_h, COL_TOOLBAR);
        gui_fill_rect(gui, win, 0, area_y, area_x, area_h, COL_TOOLBAR);
        gui_fill_rect(gui, win, area_x + area_w, area_y,
                      win_w - area_x - area_w, area_h, COL_TOOLBAR);
        gui_line(gui, win, origin_x, origin_y, origin_x + pixel_w - 1,
                 origin_y, COL_BORDER);
        gui_line(gui, win, origin_x, origin_y + pixel_h - 1,
                 origin_x + pixel_w - 1, origin_y + pixel_h - 1, COL_BORDER);
    } else {
        gui_fill_rect(gui, win, area_x + 24, area_y + 24, area_w - 48,
                      area_h - 48, GUI_WHITE);
        if (load_error[0]) {
            snprintf(line, sizeof(line), "%.100s", load_error);
            gui_text(gui, win, area_x + 48, area_y + 56, 1, COL_ERROR, line);
        } else {
            gui_text(gui, win, area_x + 48, area_y + 56, 2, COL_INK,
                     "PDF Viewer");
            gui_text(gui, win, area_x + 48, area_y + 96, 1, COL_MUTED,
                     "Type a PDF path above and press Enter, or run:");
            gui_text(gui, win, area_x + 48, area_y + 116, 1, COL_MUTED,
                     "pdfviewer FILE.pdf");
        }
        draw_limits(area_x + 48, area_y + 160);
    }
    gui_button(gui, win, WIDGET_PREV, 12, 10, 72, 34, "Prev");
    gui_button(gui, win, WIDGET_NEXT, 90, 10, 72, 34, "Next");
    gui_button(gui, win, WIDGET_ZOOM_OUT, 168, 10, 72, 34, "Zoom -");
    gui_button(gui, win, WIDGET_ZOOM_IN, 246, 10, 72, 34, "Zoom +");
    gui_button(gui, win, WIDGET_FIT, 324, 10, 56, 34, "Fit");
    gui_button(gui, win, WIDGET_OPEN, 386, 10, 64, 34, "Open");
    update_status();
    snprintf(line, sizeof(line), "%.120s", status_text);
    gui_text(gui, win, 12, win_h - 30, 1,
             load_error[0] ? COL_ERROR : COL_INK, line);
    gui_present(gui, win);
}

static void open_path(const char *path) {
    char trimmed[PATH_LEN];
    size_t len;
    const char *start = path;
    char title[PATH_LEN + 32];
    while (*start == ' ' || *start == '\t') start++;
    copy_str(trimmed, sizeof(trimmed), start);
    len = strlen(trimmed);
    while (len > 0 && (trimmed[len - 1] == ' ' || trimmed[len - 1] == '\t' ||
                       trimmed[len - 1] == '\r' || trimmed[len - 1] == '\n'))
        trimmed[--len] = 0;
    if (len == 0) {
        copy_str(load_error, sizeof(load_error), "Empty PDF path");
        draw_all();
        return;
    }
    if (load_pdf(trimmed) == 0) {
        snprintf(title, sizeof(title), "PDF Viewer - %s", base_name(trimmed));
        gui_set_title(gui, win, title);
    }
    copy_str(textbox_text, sizeof(textbox_text), trimmed);
    gui_textbox(gui, win, WIDGET_PATH, 458, 10, win_w - 470, 34, trimmed);
    draw_all();
}

static void change_page(int delta) {
    int next = current_page + delta;
    if (page_count == 0) return;
    if (next < 0) next = 0;
    if (next >= page_count) next = page_count - 1;
    if (next == current_page) return;
    current_page = next;
    scroll_x = 0;
    scroll_y = 0;
    draw_all();
}

static void change_zoom(int delta) {
    int next = zoom_index + delta;
    if (next < 0) next = 0;
    if (next >= ZOOM_COUNT) next = ZOOM_COUNT - 1;
    if (next == zoom_index) return;
    zoom_index = next;
    draw_all();
}

int main(int argc, char **argv) {
    const char *initial = "";
    if (argc > 1 && strcmp(argv[1], "--help") == 0) {
        usage();
        return 0;
    }
    if (argc > 1 && (strcmp(argv[1], "--dump") == 0 ||
                     strcmp(argv[1], "--check") == 0)) {
        if (argc != 3) {
            usage();
            return 1;
        }
        return cli_dump(argv[2], strcmp(argv[1], "--check") == 0);
    }
    if (argc > 2) {
        usage();
        return 1;
    }
    if (argc == 2) initial = argv[1];
    gui = gui_connect("pdfviewer");
    if (!gui) {
        fprintf(stderr, "pdfviewer: start the window manager first (ui)\n");
        fprintf(stderr, "pdfviewer: or use pdfviewer --dump FILE.pdf\n");
        return 1;
    }
    win = gui_create_window(gui, "PDF Viewer", WIN_W, WIN_H, "pdfviewer");
    if (win < 0) {
        fprintf(stderr, "pdfviewer: cannot create window: %s\n",
                strerror(errno));
        gui_disconnect(gui);
        return 1;
    }
    gui_window_size(gui, win, &win_w, &win_h);
    copy_str(textbox_text, sizeof(textbox_text), initial);
    gui_textbox(gui, win, WIDGET_PATH, 458, 10, win_w - 470, 34, initial);
    if (initial[0]) open_path(initial);
    else draw_all();
    for (;;) {
        struct gui_event event;
        int done = 0;
        if (gui_wait_event(gui, &event) < 0) break;
        if (event.type == GUI_EV_CLOSE) {
            done = 1;
        } else if (event.type == GUI_EV_BUTTON) {
            if (event.widget == WIDGET_PREV) change_page(-1);
            else if (event.widget == WIDGET_NEXT) change_page(1);
            else if (event.widget == WIDGET_ZOOM_OUT) change_zoom(-1);
            else if (event.widget == WIDGET_ZOOM_IN) change_zoom(1);
            else if (event.widget == WIDGET_FIT) {
                zoom_index = ZOOM_FIT_INDEX;
                scroll_x = 0;
                scroll_y = 0;
                draw_all();
            } else if (event.widget == WIDGET_OPEN) open_path(textbox_text);
        } else if (event.type == GUI_EV_TEXT &&
                   event.widget == WIDGET_PATH) {
            copy_str(textbox_text, sizeof(textbox_text), event.text);
        } else if (event.type == GUI_EV_TEXT_ENTER &&
                   event.widget == WIDGET_PATH) {
            copy_str(textbox_text, sizeof(textbox_text), event.text);
            open_path(event.text);
        } else if (event.type == GUI_EV_MOUSE && event.wheel != 0) {
            scroll_y -= event.wheel * 48;
            if (scroll_y < 0) scroll_y = 0;
            draw_all();
        } else if (event.type == GUI_EV_KEY) {
            if (event.key == GUI_KEY_ESCAPE) done = 1;
            else if (event.key == GUI_KEY_PAGE_DOWN ||
                     event.key == GUI_KEY_RIGHT) change_page(1);
            else if (event.key == GUI_KEY_PAGE_UP ||
                     event.key == GUI_KEY_LEFT) change_page(-1);
            else if (event.key == '+' || event.key == '=') change_zoom(1);
            else if (event.key == '-' || event.key == '_') change_zoom(-1);
            else if (event.key == '0' || event.key == 'f' || event.key == 'F') {
                zoom_index = ZOOM_FIT_INDEX;
                scroll_x = 0;
                scroll_y = 0;
                draw_all();
            } else if (event.key == GUI_KEY_DOWN) {
                scroll_y += 48;
                draw_all();
            } else if (event.key == GUI_KEY_UP) {
                scroll_y -= 48;
                if (scroll_y < 0) scroll_y = 0;
                draw_all();
            }
        }
        if (done) break;
    }
    free_pdf();
    gui_destroy_window(gui, win);
    gui_disconnect(gui);
    return 0;
}
