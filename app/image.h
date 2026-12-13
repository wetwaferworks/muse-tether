/* image.h - image attachments (BUILD-OUT.md section 7, Area C).
 *
 * The model behind the Attach button, clipboard paste, and the
 * thumbnail strip: an ordered list of pending image attachments
 * for the next message, plus the send-time operations that store
 * them beside the session file and describe how the agent process
 * will (or will not) be given them.
 *
 * This module is platform-neutral C (stdio only): it never touches
 * the window, the clipboard, or the draw layer. The window layer
 * (app/main.c) does the platform work... opening the file picker,
 * reading the clipboard, painting thumbnails... and hands this
 * module plain paths and plain bytes. See docs/integration-c.md
 * for exactly what main.c must hand over, and when.
 *
 * Honesty contract (section 7): the carriage functions below are
 * the single source of the sentence the app shows about whether
 * the agent got the images. When no agent is configured to
 * receive them, mt_image_carriage_note says so plainly.
 */
#ifndef MUSE_TETHER_IMAGE_H
#define MUSE_TETHER_IMAGE_H

#include <stddef.h>

/* The image kinds this app attaches (the file picker's set). */
typedef enum {
    MT_IMG_UNKNOWN = 0,
    MT_IMG_PNG,
    MT_IMG_JPEG,
    MT_IMG_GIF,
    MT_IMG_BMP
} MtImageType;

/* Canonical file extension for a type, without the dot ("png",
 * "jpg", "gif", "bmp"; "" for MT_IMG_UNKNOWN). Session storage
 * names (section 5) always use this, never the source file's own
 * spelling, so a "photo.JPEG" is stored as ".jpg". */
const char *mt_image_type_ext(MtImageType type);

/* Sniff a type from the first bytes of an encoded image file
 * (the magic numbers for PNG, JPEG, GIF, BMP). len may be as
 * small as the caller has; fewer than a format's magic needs
 * simply cannot match it. Returns MT_IMG_UNKNOWN when nothing
 * matches. */
MtImageType mt_image_sniff_bytes(const unsigned char *data, size_t len);

/* Sniff a type from a file name's extension only (.png, .jpg,
 * .jpeg, .gif, .bmp, case-insensitive). MT_IMG_UNKNOWN for
 * anything else, including no extension. */
MtImageType mt_image_sniff_ext(const char *path);

/* Sniff a file on disk: the header wins when it matches a known
 * format (a misnamed file is stored under its true type); the
 * extension is the fallback when the header is unreadable or
 * unrecognized. Returns MT_IMG_UNKNOWN when neither knows it
 * (including a missing file with an unknown extension). */
MtImageType mt_image_sniff_file(const char *path);

/* ---------- the pending list ---------- */

#define MT_IMAGE_MAX_PENDING 16
#define MT_IMAGE_PATH_MAX 1024

typedef struct MtImages MtImages;

MtImages *mt_images_create(void);
void mt_images_destroy(MtImages *list); /* also deletes owned temp files */

int mt_images_count(const MtImages *list);
/* Path of item i (0-based, in attach order), or NULL out of range.
 * The pointer is owned by the list and stays valid until the item
 * is removed or the list is cleared or destroyed. */
const char *mt_images_path(const MtImages *list, int i);
MtImageType mt_images_type(const MtImages *list, int i);

typedef enum {
    MT_IMG_ADD_OK = 0,
    MT_IMG_ADD_UNSUPPORTED, /* neither header nor extension knows it */
    MT_IMG_ADD_NOT_FOUND,   /* no readable file at that path */
    MT_IMG_ADD_FULL,        /* MT_IMAGE_MAX_PENDING already pending */
    MT_IMG_ADD_NO_MEMORY
} MtImageAddResult;

/* Add by path. The file is sniffed (see mt_image_sniff_file); an
 * unsupported or missing file is refused and the list is
 * unchanged. The path is copied; the file itself is not read
 * beyond its header and is not copied until send time. */
MtImageAddResult mt_images_add(MtImages *list, const char *path);

/* Add image data the window layer got from the clipboard. data
 * must be a complete encoded image file (PNG, JPEG, GIF, or BMP
 * file bytes... a raw CF_DIB is NOT one; docs/integration-c.md
 * gives main.c the exact DIB-to-BMP-file-bytes conversion to do
 * before calling this). The bytes are sniffed by header, written
 * to a new file "<temp_dir>/tether-clipboard-<n>.<ext>", and that
 * file is added. The list owns the temp file: removing the item,
 * clearing the list, or destroying it deletes the file. temp_dir
 * must already exist. Returns the same result codes as
 * mt_images_add (NOT_FOUND here means the temp file could not be
 * written). */
MtImageAddResult mt_images_add_clipboard_bytes(MtImages *list,
                                               const unsigned char *data,
                                               size_t len,
                                               const char *temp_dir);

/* Remove item i (later items shift down). Returns 1 when an item
 * was removed. Owned temp files are deleted. */
int mt_images_remove(MtImages *list, int i);

/* Remove every pending item (owned temp files deleted). Called
 * by the window after a successful send, and by the Attach UI's
 * clear affordance if it grows one. */
void mt_images_clear(MtImages *list);

/* ---------- send time: store beside the session ---------- */

/* One stored image: the name the session record references
 * (section 5: "<session base>.img<N>.<ext>", a bare file name)
 * and the full path the agent carriage points at. */
typedef struct {
    char name[192];
    char full_path[MT_IMAGE_PATH_MAX];
} MtImageStored;

/* Copy every pending image into dest_dir (the sessions
 * directory, section 5) under "<session_base>.img<N>.<ext>",
 * N counting from 1 in attach order, ext canonical. Fills out[]
 * (up to max) and *stored_count. Returns 1 when every pending
 * image was stored, 0 otherwise (a partial store still fills the
 * entries that succeeded, in order, so the caller can record
 * exactly what exists). The pending list is NOT cleared: the
 * window clears it once the send is complete. A stored file is a
 * copy; the pending originals (including owned temp files) are
 * untouched. */
int mt_images_store(const MtImages *list, const char *dest_dir,
                    const char *session_base,
                    MtImageStored *out, int max, int *stored_count);

/* ---------- send time: the agent carriage contract ---------- */

typedef enum {
    /* No agent is configured, so the images go nowhere: the card
     * shows them locally and the note says the agent was not
     * given them. */
    MT_IMG_CARRIAGE_NONE = 0,
    /* agent_args contains {images}: one --image <path> per image
     * is substituted at the token. */
    MT_IMG_CARRIAGE_ARGS,
    /* Otherwise: the stored paths are listed at the end of the
     * stdin message under a plain [attached images] heading. */
    MT_IMG_CARRIAGE_STDIN
} MtImageCarriage;

/* Decide the carriage from the app config values the window
 * already reads (agent_command, agent_args, via app/config.h).
 * agent_configured is 1 when agent_command is non-empty. */
MtImageCarriage mt_image_carriage_mode(const char *agent_args,
                                       int agent_configured);

/* The plain sentence for the message card, per mode. Static
 * storage; never NULL. For MT_IMG_CARRIAGE_NONE this is the
 * section 7 honesty sentence: the agent was not given them. */
const char *mt_image_carriage_note(MtImageCarriage mode);

/* ARGS mode: write the text that replaces the {images} token in
 * agent_args: "--image <full path>" once per stored image,
 * space-separated, paths in stored order. Returns 1 on success,
 * 0 when out is too small (out is then an empty string). */
int mt_images_format_args(const MtImageStored *stored, int count,
                          char *out, size_t out_len);

/* STDIN mode: write the suffix appended to the end of the stdin
 * message: a blank line, the line "[attached images]", then one
 * stored full path per line. Returns 1 on success, 0 when out is
 * too small (out is then an empty string). With zero stored
 * images the suffix is an empty string and the return is 1. */
int mt_images_format_stdin_suffix(const MtImageStored *stored, int count,
                                  char *out, size_t out_len);

#endif /* MUSE_TETHER_IMAGE_H */
