/* image.c - image attachments (BUILD-OUT.md section 7, Area C).
 * Platform-neutral C, stdio only; see image.h for the contract.
 */
#include "image.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char path[MT_IMAGE_PATH_MAX];
    MtImageType type;
    int owns_temp; /* a clipboard temp file this list must delete */
} MtImageItem;

struct MtImages {
    MtImageItem items[MT_IMAGE_MAX_PENDING];
    int count;
    unsigned clip_seq; /* clipboard temp file numbering, per list */
};

/* ---------- sniffing ---------- */

const char *mt_image_type_ext(MtImageType type) {
    switch (type) {
        case MT_IMG_PNG:  return "png";
        case MT_IMG_JPEG: return "jpg";
        case MT_IMG_GIF:  return "gif";
        case MT_IMG_BMP:  return "bmp";
        default:          return "";
    }
}

MtImageType mt_image_sniff_bytes(const unsigned char *data, size_t len) {
    if (!data) return MT_IMG_UNKNOWN;
    static const unsigned char PNG_MAGIC[8] =
        { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A };
    if (len >= 8 && memcmp(data, PNG_MAGIC, 8) == 0) return MT_IMG_PNG;
    if (len >= 3 && data[0] == 0xFF && data[1] == 0xD8 && data[2] == 0xFF)
        return MT_IMG_JPEG;
    if (len >= 6 && (memcmp(data, "GIF87a", 6) == 0 ||
                     memcmp(data, "GIF89a", 6) == 0))
        return MT_IMG_GIF;
    /* BMP: "BM" plus a plausible file size is weak alone, but with
     * the reserved dword zeroed it is the standard file test. A
     * short buffer that only proves "BM" still counts: clipboard
     * and picker files are whole, and the header test runs first
     * precisely so real files are never at the extension's mercy. */
    if (len >= 2 && data[0] == 'B' && data[1] == 'M') {
        if (len < 14) return MT_IMG_BMP;
        if (data[6] == 0 && data[7] == 0 && data[8] == 0 && data[9] == 0)
            return MT_IMG_BMP;
        return MT_IMG_UNKNOWN;
    }
    return MT_IMG_UNKNOWN;
}

static int ext_equals(const char *ext, const char *want) {
    while (*ext && *want) {
        if (tolower((unsigned char)*ext) != *want) return 0;
        ext++;
        want++;
    }
    return *ext == '\0' && *want == '\0';
}

MtImageType mt_image_sniff_ext(const char *path) {
    if (!path) return MT_IMG_UNKNOWN;
    const char *dot = strrchr(path, '.');
    if (!dot || dot == path) return MT_IMG_UNKNOWN;
    /* A dot in a directory name is not an extension: the last
     * path separator must come before the dot. */
    const char *slash = strrchr(path, '/');
    const char *bslash = strrchr(path, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash && dot < slash) return MT_IMG_UNKNOWN;
    const char *ext = dot + 1;
    if (ext_equals(ext, "png")) return MT_IMG_PNG;
    if (ext_equals(ext, "jpg") || ext_equals(ext, "jpeg")) return MT_IMG_JPEG;
    if (ext_equals(ext, "gif")) return MT_IMG_GIF;
    if (ext_equals(ext, "bmp")) return MT_IMG_BMP;
    return MT_IMG_UNKNOWN;
}

MtImageType mt_image_sniff_file(const char *path) {
    if (!path || !path[0]) return MT_IMG_UNKNOWN;
    unsigned char head[16];
    size_t got = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        got = fread(head, 1, sizeof head, f);
        fclose(f);
        MtImageType by_head = mt_image_sniff_bytes(head, got);
        if (by_head != MT_IMG_UNKNOWN) return by_head;
    }
    return mt_image_sniff_ext(path);
}

/* ---------- the pending list ---------- */

MtImages *mt_images_create(void) {
    return (MtImages *)calloc(1, sizeof(MtImages));
}

static void item_dispose(MtImageItem *item) {
    if (item->owns_temp && item->path[0]) remove(item->path);
    item->path[0] = '\0';
    item->owns_temp = 0;
}

void mt_images_destroy(MtImages *list) {
    if (!list) return;
    mt_images_clear(list);
    free(list);
}

int mt_images_count(const MtImages *list) {
    return list ? list->count : 0;
}

const char *mt_images_path(const MtImages *list, int i) {
    if (!list || i < 0 || i >= list->count) return NULL;
    return list->items[i].path;
}

MtImageType mt_images_type(const MtImages *list, int i) {
    if (!list || i < 0 || i >= list->count) return MT_IMG_UNKNOWN;
    return list->items[i].type;
}

static MtImageAddResult add_internal(MtImages *list, const char *path,
                                     MtImageType type, int owns_temp) {
    if (list->count >= MT_IMAGE_MAX_PENDING) return MT_IMG_ADD_FULL;
    MtImageItem *item = &list->items[list->count];
    if (strlen(path) >= sizeof item->path) return MT_IMG_ADD_NO_MEMORY;
    snprintf(item->path, sizeof item->path, "%s", path);
    item->type = type;
    item->owns_temp = owns_temp;
    list->count++;
    return MT_IMG_ADD_OK;
}

MtImageAddResult mt_images_add(MtImages *list, const char *path) {
    if (!list || !path || !path[0]) return MT_IMG_ADD_NOT_FOUND;
    FILE *f = fopen(path, "rb");
    if (!f) return MT_IMG_ADD_NOT_FOUND;
    fclose(f);
    MtImageType type = mt_image_sniff_file(path);
    if (type == MT_IMG_UNKNOWN) return MT_IMG_ADD_UNSUPPORTED;
    return add_internal(list, path, type, 0);
}

MtImageAddResult mt_images_add_clipboard_bytes(MtImages *list,
                                               const unsigned char *data,
                                               size_t len,
                                               const char *temp_dir) {
    if (!list || !data || len == 0 || !temp_dir || !temp_dir[0])
        return MT_IMG_ADD_UNSUPPORTED;
    MtImageType type = mt_image_sniff_bytes(data, len);
    if (type == MT_IMG_UNKNOWN) return MT_IMG_ADD_UNSUPPORTED;
    if (list->count >= MT_IMAGE_MAX_PENDING) return MT_IMG_ADD_FULL;

    char path[MT_IMAGE_PATH_MAX];
    FILE *f = NULL;
    /* Find a free clipboard name; the sequence is per list, and a
     * stale file from an earlier run is never overwritten blindly:
     * existence is checked and the number advances past it. */
    for (int tries = 0; tries < 1000 && !f; tries++) {
        list->clip_seq++;
        int n = snprintf(path, sizeof path, "%s/tether-clipboard-%u.%s",
                         temp_dir, list->clip_seq, mt_image_type_ext(type));
        if (n < 0 || (size_t)n >= sizeof path) return MT_IMG_ADD_NO_MEMORY;
        FILE *probe = fopen(path, "rb");
        if (probe) {
            fclose(probe);
            continue;
        }
        f = fopen(path, "wb");
    }
    if (!f) return MT_IMG_ADD_NOT_FOUND;
    size_t wrote = fwrite(data, 1, len, f);
    int closed = fclose(f) == 0;
    if (wrote != len || !closed) {
        remove(path);
        return MT_IMG_ADD_NOT_FOUND;
    }
    return add_internal(list, path, type, 1);
}

int mt_images_remove(MtImages *list, int i) {
    if (!list || i < 0 || i >= list->count) return 0;
    item_dispose(&list->items[i]);
    memmove(&list->items[i], &list->items[i + 1],
            sizeof(MtImageItem) * (size_t)(list->count - i - 1));
    list->count--;
    return 1;
}

void mt_images_clear(MtImages *list) {
    if (!list) return;
    for (int i = 0; i < list->count; i++) item_dispose(&list->items[i]);
    list->count = 0;
}

/* ---------- send time: store beside the session ---------- */

static int copy_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return 0;
    FILE *out = fopen(dst, "wb");
    if (!out) {
        fclose(in);
        return 0;
    }
    unsigned char buf[8192];
    size_t n;
    int ok = 1;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = 0;
            break;
        }
    }
    if (ferror(in)) ok = 0;
    if (fclose(out) != 0) ok = 0;
    fclose(in);
    if (!ok) remove(dst);
    return ok;
}

int mt_images_store(const MtImages *list, const char *dest_dir,
                    const char *session_base,
                    MtImageStored *out, int max, int *stored_count) {
    if (stored_count) *stored_count = 0;
    if (!list || !dest_dir || !dest_dir[0] || !session_base ||
        !session_base[0] || !out || max <= 0)
        return 0;
    int done = 0;
    int all = 1;
    for (int i = 0; i < list->count; i++) {
        if (done >= max) {
            all = 0;
            break;
        }
        const MtImageItem *item = &list->items[i];
        char name[192];
        int n = snprintf(name, sizeof name, "%s.img%d.%s", session_base,
                         i + 1, mt_image_type_ext(item->type));
        if (n < 0 || (size_t)n >= sizeof name) {
            all = 0;
            continue;
        }
        char full[MT_IMAGE_PATH_MAX];
        n = snprintf(full, sizeof full, "%s/%s", dest_dir, name);
        if (n < 0 || (size_t)n >= sizeof full) {
            all = 0;
            continue;
        }
        if (!copy_file(item->path, full)) {
            all = 0;
            continue;
        }
        snprintf(out[done].name, sizeof out[done].name, "%s", name);
        snprintf(out[done].full_path, sizeof out[done].full_path, "%s", full);
        done++;
    }
    if (stored_count) *stored_count = done;
    return all && done == list->count;
}

/* ---------- send time: the agent carriage contract ---------- */

MtImageCarriage mt_image_carriage_mode(const char *agent_args,
                                       int agent_configured) {
    if (!agent_configured) return MT_IMG_CARRIAGE_NONE;
    if (agent_args && strstr(agent_args, "{images}"))
        return MT_IMG_CARRIAGE_ARGS;
    return MT_IMG_CARRIAGE_STDIN;
}

const char *mt_image_carriage_note(MtImageCarriage mode) {
    switch (mode) {
        case MT_IMG_CARRIAGE_ARGS:
            return "The agent was given these images: one --image "
                   "argument per image.";
        case MT_IMG_CARRIAGE_STDIN:
            return "The agent was given these images: their paths "
                   "are listed at the end of the message under "
                   "[attached images].";
        case MT_IMG_CARRIAGE_NONE:
        default:
            return "The agent was not given these images: no agent "
                   "is configured to receive them. They are stored "
                   "with this session and shown here only.";
    }
}

int mt_images_format_args(const MtImageStored *stored, int count,
                          char *out, size_t out_len) {
    if (!out || out_len == 0) return 0;
    out[0] = '\0';
    if (!stored || count <= 0) return 1;
    size_t used = 0;
    for (int i = 0; i < count; i++) {
        int n = snprintf(out + used, out_len - used, "%s--image %s",
                         i ? " " : "", stored[i].full_path);
        if (n < 0 || (size_t)n >= out_len - used) {
            out[0] = '\0';
            return 0;
        }
        used += (size_t)n;
    }
    return 1;
}

int mt_images_format_stdin_suffix(const MtImageStored *stored, int count,
                                  char *out, size_t out_len) {
    if (!out || out_len == 0) return 0;
    out[0] = '\0';
    if (!stored || count <= 0) return 1;
    size_t used = 0;
    int n = snprintf(out, out_len, "\n\n[attached images]\n");
    if (n < 0 || (size_t)n >= out_len) {
        out[0] = '\0';
        return 0;
    }
    used += (size_t)n;
    for (int i = 0; i < count; i++) {
        n = snprintf(out + used, out_len - used, "%s%s",
                     stored[i].full_path, i + 1 < count ? "\n" : "");
        if (n < 0 || (size_t)n >= out_len - used) {
            out[0] = '\0';
            return 0;
        }
        used += (size_t)n;
    }
    return 1;
}
