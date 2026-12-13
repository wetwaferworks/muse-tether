/* test_image.c - native unit test for app/image.c (Area C).
 *
 * Bench-only: exercises the platform-neutral attachment model
 * (sniffing, the pending list, clipboard-bytes temp files, the
 * send-time session store, and the carriage contract) with plain
 * files in a scratch directory. No window, no WIC, no draw layer.
 *
 * Build and run:
 *   gcc -std=c17 -Wall -Wextra -O2 -o build/test_image \
 *       tests/test_image.c app/image.c && ./build/test_image
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../app/image.h"

static int g_failures = 0;
static int g_checks = 0;

static void check(int cond, const char *what) {
    g_checks++;
    if (cond) {
        printf("PASS: %s\n", what);
    } else {
        printf("FAIL: %s\n", what);
        g_failures++;
    }
}

static const unsigned char PNG_BYTES[] =
    { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A,
      0x00, 0x00, 0x00, 0x0D, 'I', 'H', 'D', 'R' };
static const unsigned char JPG_BYTES[] =
    { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0x00 };
static const unsigned char GIF_BYTES[] =
    { 'G', 'I', 'F', '8', '9', 'a', 0x01, 0x00, 0x01, 0x00 };
static const unsigned char BMP_BYTES[] =
    { 'B', 'M', 0x3A, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x36, 0x00, 0x00, 0x00 };

static int write_file(const char *path, const unsigned char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t w = fwrite(data, 1, len, f);
    int ok = fclose(f) == 0;
    return ok && w == len;
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

int main(void) {
    char dir[] = "/tmp/mt-test-image-XXXXXX";
    if (!mkdtemp(dir)) {
        printf("FAIL: mkdtemp\n");
        return 1;
    }
    char p_png[512], p_jpg[512], p_gif[512], p_bmp[512], p_bad[512],
         p_misnamed[512], p_missing[512], sessions[512];
    snprintf(p_png, sizeof p_png, "%s/a.png", dir);
    snprintf(p_jpg, sizeof p_jpg, "%s/b.jpeg", dir);
    snprintf(p_gif, sizeof p_gif, "%s/c.gif", dir);
    snprintf(p_bmp, sizeof p_bmp, "%s/d.bmp", dir);
    snprintf(p_bad, sizeof p_bad, "%s/e.txt", dir);
    snprintf(p_misnamed, sizeof p_misnamed, "%s/f.png", dir);
    snprintf(p_missing, sizeof p_missing, "%s/nope.png", dir);
    snprintf(sessions, sizeof sessions, "%s/sessions", dir);
    mkdir(sessions, 0700);

    write_file(p_png, PNG_BYTES, sizeof PNG_BYTES);
    write_file(p_jpg, JPG_BYTES, sizeof JPG_BYTES);
    write_file(p_gif, GIF_BYTES, sizeof GIF_BYTES);
    write_file(p_bmp, BMP_BYTES, sizeof BMP_BYTES);
    write_file(p_bad, (const unsigned char *)"hello", 5);
    /* A JPEG wearing a .png name: the header must win. */
    write_file(p_misnamed, JPG_BYTES, sizeof JPG_BYTES);

    /* --- sniffing --- */
    check(mt_image_sniff_bytes(PNG_BYTES, sizeof PNG_BYTES) == MT_IMG_PNG,
          "sniff bytes: png");
    check(mt_image_sniff_bytes(JPG_BYTES, sizeof JPG_BYTES) == MT_IMG_JPEG,
          "sniff bytes: jpeg");
    check(mt_image_sniff_bytes(GIF_BYTES, sizeof GIF_BYTES) == MT_IMG_GIF,
          "sniff bytes: gif");
    check(mt_image_sniff_bytes(BMP_BYTES, sizeof BMP_BYTES) == MT_IMG_BMP,
          "sniff bytes: bmp");
    check(mt_image_sniff_bytes((const unsigned char *)"hello", 5) ==
              MT_IMG_UNKNOWN,
          "sniff bytes: text is unknown");
    check(mt_image_sniff_ext("x/y/Photo.JPEG") == MT_IMG_JPEG,
          "sniff ext: case-insensitive jpeg");
    check(mt_image_sniff_ext("dir.with.dot/file") == MT_IMG_UNKNOWN,
          "sniff ext: dot in directory is not an extension");
    check(mt_image_sniff_file(p_misnamed) == MT_IMG_JPEG,
          "sniff file: header wins over extension");
    check(mt_image_sniff_file(p_png) == MT_IMG_PNG, "sniff file: png");
    check(strcmp(mt_image_type_ext(MT_IMG_JPEG), "jpg") == 0,
          "canonical ext for jpeg is jpg");

    /* --- the pending list --- */
    MtImages *list = mt_images_create();
    check(list != NULL, "create list");
    check(mt_images_add(list, p_png) == MT_IMG_ADD_OK, "add png");
    check(mt_images_add(list, p_jpg) == MT_IMG_ADD_OK, "add jpeg");
    check(mt_images_add(list, p_bad) == MT_IMG_ADD_UNSUPPORTED,
          "add text file refused as unsupported");
    check(mt_images_add(list, p_missing) == MT_IMG_ADD_NOT_FOUND,
          "add missing file refused as not found");
    check(mt_images_count(list) == 2, "count is 2 after refusals");
    check(mt_images_type(list, 1) == MT_IMG_JPEG, "item 1 type jpeg");
    check(mt_images_remove(list, 0) == 1, "remove item 0");
    check(mt_images_count(list) == 1 &&
              strcmp(mt_images_path(list, 0), p_jpg) == 0,
          "order shifts down after remove");
    check(mt_images_remove(list, 5) == 0, "remove out of range refused");

    /* --- clipboard bytes --- */
    check(mt_images_add_clipboard_bytes(list, GIF_BYTES, sizeof GIF_BYTES,
                                        dir) == MT_IMG_ADD_OK,
          "add clipboard gif bytes");
    check(mt_images_count(list) == 2, "count is 2 with clipboard item");
    const char *clip_path = mt_images_path(list, 1);
    check(clip_path && strstr(clip_path, "tether-clipboard-") != NULL &&
              mt_images_type(list, 1) == MT_IMG_GIF,
          "clipboard item is a named temp gif");
    char clip_copy[MT_IMAGE_PATH_MAX];
    snprintf(clip_copy, sizeof clip_copy, "%s", clip_path ? clip_path : "");
    check(file_exists(clip_copy), "clipboard temp file exists");
    check(mt_images_add_clipboard_bytes(list,
                                        (const unsigned char *)"nope", 4,
                                        dir) == MT_IMG_ADD_UNSUPPORTED,
          "clipboard junk refused");

    /* --- store beside the session --- */
    MtImageStored stored[MT_IMAGE_MAX_PENDING];
    int stored_count = 0;
    int ok = mt_images_store(list, sessions, "20261213-120000-chat",
                             stored, MT_IMAGE_MAX_PENDING, &stored_count);
    check(ok == 1 && stored_count == 2, "store reports both images");
    check(strcmp(stored[0].name, "20261213-120000-chat.img1.jpg") == 0,
          "stored name 1 follows section 5 naming with canonical ext");
    check(strcmp(stored[1].name, "20261213-120000-chat.img2.gif") == 0,
          "stored name 2 follows section 5 naming");
    char stored_full[1600];
    snprintf(stored_full, sizeof stored_full, "%s/%s", sessions,
             stored[0].name);
    check(file_exists(stored_full) &&
              strcmp(stored[0].full_path, stored_full) == 0,
          "stored file exists at the reported full path");
    check(mt_images_count(list) == 2, "store does not clear the list");

    /* --- carriage --- */
    check(mt_image_carriage_mode("run {prompt} {images}", 1) ==
              MT_IMG_CARRIAGE_ARGS,
          "carriage: {images} token means ARGS");
    check(mt_image_carriage_mode("run {prompt}", 1) == MT_IMG_CARRIAGE_STDIN,
          "carriage: no token means STDIN");
    check(mt_image_carriage_mode("run {images}", 0) == MT_IMG_CARRIAGE_NONE,
          "carriage: no agent configured means NONE");
    check(strstr(mt_image_carriage_note(MT_IMG_CARRIAGE_NONE),
                 "not given") != NULL,
          "carriage note for NONE says plainly the agent was not given them");

    char buf[2048];
    check(mt_images_format_args(stored, stored_count, buf, sizeof buf) == 1 &&
              strstr(buf, "--image ") != NULL &&
              strstr(buf, stored[1].full_path) != NULL,
          "args format carries one --image per image");
    check(mt_images_format_stdin_suffix(stored, stored_count, buf,
                                        sizeof buf) == 1 &&
              strstr(buf, "[attached images]") != NULL &&
              strstr(buf, stored[0].full_path) != NULL,
          "stdin suffix lists paths under [attached images]");
    check(mt_images_format_args(stored, stored_count, buf, 8) == 0 &&
              buf[0] == '\0',
          "args format fails cleanly into a too-small buffer");

    /* --- clear deletes owned temp files, keeps user files --- */
    mt_images_clear(list);
    check(mt_images_count(list) == 0, "clear empties the list");
    check(!file_exists(clip_copy), "clear deletes the clipboard temp file");
    check(file_exists(p_jpg), "clear leaves the user's own file alone");
    check(file_exists(stored_full),
          "clear leaves the stored session copies alone");
    mt_images_destroy(list);

    printf("---\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
