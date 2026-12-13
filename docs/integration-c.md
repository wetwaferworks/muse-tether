# Integration requests: Area C (Images) for the coordinator

Branch: `buildout/c`. Area C landed `app/image.c`, `app/image.h`,
the bitmap primitive in `app/draw.h` / `app/draw_d2d.c`, and
`tests/test_image.c`. Everything below is an exact request for
files that are the coordinator's pen (app/main.c, build.bat,
CMakeLists.txt, tests/build-check.sh). Nothing here was touched
by Area C.

## 1. Build files (required, or the app does not link)

The bitmap primitive uses WIC, so `windowscodecs` joins the link
line, and `app/image.c` joins the sources.

- `tests/build-check.sh`, app cross-compile command: add
  `app/image.c` to the source list and `-lwindowscodecs` to the
  library list (after `-lole32` is fine). Also add the native
  test to the check, beside the server build:

  ```sh
  if gcc -std=c17 -Wall -Wextra -O2 -o build/test_image \
          tests/test_image.c app/image.c && ./build/test_image; then
      pass "image attachment model native test"
  else
      fail "image attachment model native test"
  fi
  ```

- `build.bat` line 14: add `app\image.c` to the source list;
  line 16: add `windowscodecs.lib` to the `/link` libraries.
- `CMakeLists.txt`: add `app/image.c` beside `app/config.c`
  (line 21) and add `windowscodecs` to the
  `target_link_libraries(muse-tether-app ...)` list (line 25).

Verified from the bench with exactly those additions: the full
app cross-compiles and links warning-clean under MinGW with
`-lwindowscodecs` on the line (491,973-byte exe). Without the
library, the link fails on the WIC factory symbols; that failure
is expected until this request lands.

## 2. main.c: state to add

```c
#include "image.h"

/* Pending attachments for the next message (Area C model). */
static MtImages *g_images = NULL;          /* mt_images_create() in WM_CREATE */
static RECT g_attach_rect = {0};           /* Attach button, input row */
static RECT g_thumb_rects[MT_IMAGE_MAX_PENDING]; /* thumbnail strip hits */
static int g_hover_attach = 0;
```

Create in `WM_CREATE` (`g_images = mt_images_create();`) and
destroy in `WM_DESTROY` (`mt_images_destroy(g_images);` — this
also deletes any clipboard temp files still pending).

The clipboard temp directory: pass the app's data directory (the
same directory that holds tether-app.conf) as `temp_dir` to
`mt_images_add_clipboard_bytes`. If the coordinator prefers the
OS temp directory, `GetTempPathW` converted to UTF-8 is equally
fine; the module only needs an existing writable directory.

## 3. main.c: the Attach button

- Paint: in the input row, reserve a button at the left of the
  input shell: `Attach`, 64px wide, 40px tall, same fill/stroke
  style as the rail buttons (COL_CARD fill, COL_BORDER stroke,
  `draw_button_label`). Shrink the EDIT shell by the button width
  plus 8px: in `layout_edit()` and in the input-row paint, the
  input `x` becomes `RAIL_W + PAD + 72.0f` when the button is
  shown. Record the button rect in `g_attach_rect` during paint,
  like `g_connect_rect`.
- Hover: extend the `WM_MOUSEMOVE` hover set with
  `PtInRect(&g_attach_rect, pt)` into `g_hover_attach`, and clear
  it in `WM_MOUSELEAVE`, exactly as for connect/update.
- Click: in `WM_LBUTTONDOWN`, beside the connect/update checks:

  ```c
  if (PtInRect(&g_attach_rect, pt)) { on_attach_click(); return 0; }
  ```

- `on_attach_click()` opens the standard picker and adds the
  chosen file:

  ```c
  static void on_attach_click(void) {
      wchar_t file[1024] = L"";
      OPENFILENAMEW ofn;
      memset(&ofn, 0, sizeof ofn);
      ofn.lStructSize = sizeof ofn;
      ofn.hwndOwner = g_hwnd;
      ofn.lpstrFile = file;
      ofn.nMaxFile = 1024;
      ofn.lpstrFilter = L"Images\0*.png;*.jpg;*.jpeg;*.gif;*.bmp\0"
                        L"All files\0*.*\0";
      ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
      if (!GetOpenFileNameW(&ofn)) return; /* cancelled: no card */
      char path[MT_IMAGE_PATH_MAX];
      WideCharToMultiByte(CP_UTF8, 0, file, -1, path, sizeof path, NULL, NULL);
      MtImageAddResult r = mt_images_add(g_images, path);
      if (r == MT_IMG_ADD_OK) {
          refresh();
      } else if (r == MT_IMG_ADD_UNSUPPORTED) {
          add_message(KIND_TETHER, "Tether",
                      "That file is not an image this app can attach "
                      "(PNG, JPEG, GIF, or BMP). Nothing was attached.");
          refresh();
      } else if (r == MT_IMG_ADD_FULL) {
          add_message(KIND_TETHER, "Tether",
                      "That is enough images for one message "
                      "(16 at most). Nothing more was attached.");
          refresh();
      } else {
          add_message(KIND_TETHER, "Tether",
                      "That file could not be read, so nothing was attached.");
          refresh();
      }
  }
  ```

  Needs `#include <commdlg.h>` and `comdlg32` on the link line
  (build files: add `-lcomdlg32` / `comdlg32.lib` /
  `comdlg32` in the same three places as section 1).

## 4. main.c: Ctrl+V paste in the input area

The EDIT control already pastes text itself. Image paste is
handled in `edit_proc` BEFORE the default proc sees Ctrl+V, and
only when the clipboard actually holds an image; otherwise the
key falls through and text paste works as today:

```c
/* in edit_proc, beside the WM_KEYDOWN VK_RETURN case */
if (msg == WM_KEYDOWN && wp == 'V' &&
    (GetKeyState(VK_CONTROL) & 0x8000)) {
    if (try_paste_image()) return 0; /* an image was attached */
    /* no image on the clipboard: fall through to text paste */
}
```

What main.c must hand the module — exactly two forms, no third:

1. **A saved path** (preferred when a format is already a file):
   if `IsClipboardFormatAvailable(CF_HDROP)`, take the first
   dropped file and call `mt_images_add(g_images, path_utf8)`.
2. **Encoded file bytes**: call
   `mt_images_add_clipboard_bytes(g_images, bytes, len, temp_dir)`
   with ONE complete encoded image file:
   - The registered clipboard format `"PNG"` when present: its
     bytes are a PNG file verbatim.
   - `CF_DIB` otherwise, converted to BMP file bytes by main.c
     first (a raw DIB is not a file; the module will refuse it).
     The conversion is mechanical — prepend a 14-byte
     BITMAPFILEHEADER to the DIB bytes verbatim:

     ```c
     /* dib = the locked CF_DIB bytes, dib_len their length.
      * hdr = the BITMAPINFOHEADER at the start of the DIB. */
     DWORD header_size = *(const DWORD *)dib; /* biSize */
     DWORD colors = 0;
     if (header_size >= 40) {
         const BITMAPINFOHEADER *bih = (const BITMAPINFOHEADER *)dib;
         colors = bih->biClrUsed;
         if (colors == 0 && bih->biBitCount <= 8)
             colors = 1u << bih->biBitCount;
     }
     DWORD offbits = 14 + header_size + colors * 4 +
                     (header_size >= 40 &&
                      ((const BITMAPINFOHEADER *)dib)->biCompression ==
                          BI_BITFIELDS ? 12 : 0);
     /* build: BITMAPFILEHEADER { bfType = 0x4D42 ("BM"),
      * bfSize = 14 + dib_len, bfOffBits = offbits }, then the
      * dib bytes; hand the concatenation to
      * mt_images_add_clipboard_bytes. */
     ```

   Clipboard mechanics around either form: `OpenClipboard(g_hwnd)`,
   `GetClipboardData`, `GlobalLock` / `GlobalUnlock`,
   `CloseClipboard`, all in `try_paste_image()` in main.c. The
   module never opens the clipboard. On a successful attach,
   `try_paste_image` returns 1, posts no card (the thumbnail
   strip shows it), and calls `refresh()`. On
   `MT_IMG_ADD_UNSUPPORTED` it returns 0 and lets the key fall
   through (the clipboard may hold both an image the module
   cannot read and text).

## 5. main.c: the thumbnail strip above the input

- When `mt_images_count(g_images) > 0`, paint a strip directly
  above the input row: height 52px, so the message area's
  `area_bottom` becomes `H - INPUT_H - 4.0f - 52.0f` in that
  case, and `layout_edit` does not change (the EDIT stays in the
  input row). Each pending image is a 64x44 thumbnail starting at
  `RAIL_W + PAD`, stepping 72px: load once per path and cache
  (section 6's cache serves both), draw with
  `mt_draw_bitmap(g_draw, bmp, x, y, w, h)` scaled to fill,
  and stroke a COL_BORDER round rect over it. Record each rect
  in `g_thumb_rects[i]`.
- Click on a thumbnail removes that attachment:
  in `WM_LBUTTONDOWN`, before the rail checks:

  ```c
  for (int i = 0; i < mt_images_count(g_images); i++) {
      if (PtInRect(&g_thumb_rects[i], pt)) {
          mt_images_remove(g_images, i);
          refresh();
          return 0;
      }
  }
  ```

  (A hover hint "click a thumbnail to remove it" in dim text at
  the strip's right end is the honest affordance; the strip
  itself is the only remove UI in v1.)

## 6. main.c: image rendering inside message cards

Message records gain one field, and a small bitmap cache serves
both cards and thumbnails:

```c
typedef struct {
    int kind;
    char label[48];
    char text[MAX_MESSAGE_TEXT];
    char image[192]; /* stored image NAME (section 5 of the spec),
                        empty when the message has none */
} Message;
```

- `add_message` keeps its signature; add
  `add_message_image(kind, label, text, image_name)` or set
  `m->image` in a variant — coordinator's choice of shape, the
  field is the request. One image name per message in v1 (the
  session format's `image` field is singular); a message sent
  with several attachments stores all of them (section 7) and
  the card shows the FIRST, with the carriage note naming the
  rest. (Extending the record to many names is Area A/session
  work, not requested here.)
- Cache: `static struct { char path[MT_IMAGE_PATH_MAX]; MtBitmap *bmp; } g_bmp_cache[32];`
  keyed by full path, LRU by simple ring replacement
  (`mt_draw_bitmap_destroy` the evicted bitmap). Cards resolve a
  name to a full path as `<sessions dir>/<name>`; thumbnails use
  the pending path directly. A NULL from `mt_draw_bitmap_load`
  is drawn as a dim placeholder round rect with the file name as
  text — never a crash, never a blank hole pretending to be an
  image.
- Card paint: when `m->image[0]`, after the label, draw the
  bitmap at `area_x + CARD_PAD, y + CARD_PAD + 22.0f`, width
  `text_w`, height scaled by aspect from
  `mt_draw_bitmap_size`, capped at 320px tall; the text starts
  below it. `card_height` gains the same image height (plus
  CARD_PAD) so the bottom-anchored layout stays exact.
- DPI note: no per-DPI work is needed or wanted. The draw layer
  pins the render target to 96 DPI; bitmap natural size is in
  the same layout pixels, so cards and thumbnails land correctly
  at 100/125/150 percent by construction.

## 7. main.c: send time (with Area A's conversation layer)

When the user sends a message with pending attachments, in this
order, at the point Area A's send path takes the message text:

```c
MtImageStored stored[MT_IMAGE_MAX_PENDING];
int stored_count = 0;
int have_images = mt_images_count(g_images) > 0;
if (have_images) {
    mt_images_store(g_images, sessions_dir, active_session_base,
                    stored, MT_IMAGE_MAX_PENDING, &stored_count);
    /* sessions_dir and active_session_base are Area A's session
     * store values (spec section 5): the directory that holds the
     * session .jsonl, and its file base name without .jsonl. */
}
```

- Session record: append the user turn with
  `image = stored_count ? stored[0].name : ""` (spec section 5's
  singular field; see section 6 above).
- Carriage: read `agent_command` / `agent_args` through
  app/config.h as Area A already does, then

  ```c
  MtImageCarriage mode = mt_image_carriage_mode(
      agent_args, agent_command[0] != '\0');
  ```

  - `MT_IMG_CARRIAGE_ARGS`: build the replacement text with
    `mt_images_format_args(stored, stored_count, buf, sizeof buf)`
    and substitute it for the `{images}` token in agent_args
    (Area A's argument assembly owns the substitution; the
    module supplies the text).
  - `MT_IMG_CARRIAGE_STDIN`: append
    `mt_images_format_stdin_suffix(...)`'s output to the end of
    the stdin message, after the user's text.
  - `MT_IMG_CARRIAGE_NONE`: send nothing extra.
  - In ALL modes, when `have_images`, the user card (or a Tether
    card right after it) carries
    `mt_image_carriage_note(mode)` verbatim, plus, when
    `stored_count < mt_images_count(g_images)`, a plain line
    that only N of M images could be stored. The NONE note is
    the section 7 honesty sentence; do not soften it.
- Only after the send is accepted: `mt_images_clear(g_images)`
  and `refresh()`. If storing failed entirely
  (`stored_count == 0` with pending images), keep the pending
  list and say so in a card; the user can retry.

## 8. What Area C did NOT do (stated plainly)

- No WIC runtime behavior is claimed: decode of real PNG/JPEG/
  GIF/BMP files, the 96-DPI realization, and target-loss
  re-realization are compile-proven only and await JD's
  workstation (spec section 13).
- Animated GIFs render as their first frame (the decoder takes
  frame 0); nothing in v1 animates them.
- A bitmap realized against a render target that is later lost
  is re-realized from its retained WIC source on next draw, so
  cards survive device loss; this too is compile-proven only.
