/* screen.c - see screen.h and docs/PHASE2.md section 3.3.
 *
 * The gate is checked before any capture code runs: in ask-first
 * mode an ungranted capture is refused by the permission model,
 * exactly like every other gated tool.
 *
 * Windows: GDI desktop capture, pixels read as 32-bit BGRA, PNG
 * encoded in-house (zlib stream of stored DEFLATE blocks, filter
 * byte 0 per row, CRC32 and Adler32 computed here), base64
 * encoded in-house. No external libraries.
 *
 * Non-Windows (the bench): there is no desktop. The tool answers
 * plainly that it is unavailable. Never fabricated pixels, never
 * a placeholder image. */
#include "screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

int tether_tool_capture_screen(TetherConfig *cfg, const char *origin,
                               StrBuf *text_out, StrBuf *content_out,
                               char *summary, size_t summary_len) {
    if (summary)
        snprintf(summary, summary_len, "via %s", origin ? origin : "stdio");
    if (!tether_permission_check_from(cfg, origin, "capture_screen")) {
        sb_puts(text_out,
                "Permission not granted. Muse Tether is in ask-first mode and no "
                "grant pattern in grants.txt matches this call's subject. The "
                "request has been recorded in permission-requests.log in the "
                "Muse Tether data directory. The machine's owner can allow it "
                "once from the app, or allow it forever by adding a matching "
                "pattern to grants.txt.\n"
                "Subject: capture_screen");
        return 1;
    }

#ifndef _WIN32
    (void)content_out;
    sb_puts(text_out,
            "capture_screen: unavailable on this machine (no desktop "
            "session). capture_screen captures the workstation desktop "
            "and needs a Windows desktop session; this machine has "
            "none, and no image was taken.");
    return 1;
#else
    /* ---- desktop capture (GDI) ---- */
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (w <= 0 || h <= 0) {
        sb_puts(text_out,
                "capture_screen: unavailable on this machine (no desktop "
                "session). The virtual screen has no size, and no image "
                "was taken.");
        return 1;
    }
    HDC screen_dc = GetDC(NULL);
    if (!screen_dc) {
        sb_puts(text_out, "capture_screen: could not open the desktop.");
        return 1;
    }
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateCompatibleBitmap(screen_dc, w, h);
    if (!mem_dc || !bmp) {
        if (bmp) DeleteObject(bmp);
        if (mem_dc) DeleteDC(mem_dc);
        ReleaseDC(NULL, screen_dc);
        sb_puts(text_out, "capture_screen: could not allocate a capture bitmap.");
        return 1;
    }
    HGDIOBJ old = SelectObject(mem_dc, bmp);
    BitBlt(mem_dc, 0, 0, w, h, screen_dc, x, y, SRCCOPY);
    SelectObject(mem_dc, old);

    BITMAPINFO bi;
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; /* top-down rows */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    unsigned char *bgra = (unsigned char *)malloc((size_t)w * (size_t)h * 4);
    if (!bgra) {
        DeleteObject(bmp);
        DeleteDC(mem_dc);
        ReleaseDC(NULL, screen_dc);
        sb_puts(text_out, "capture_screen: out of memory.");
        return 1;
    }
    int lines = GetDIBits(mem_dc, bmp, 0, (UINT)h, bgra, &bi, DIB_RGB_COLORS);
    DeleteObject(bmp);
    DeleteDC(mem_dc);
    ReleaseDC(NULL, screen_dc);
    if (lines != h) {
        free(bgra);
        sb_puts(text_out, "capture_screen: the desktop capture failed.");
        return 1;
    }

    /* ---- PNG encode (in-house) ----
     * Raw image data: per row, filter byte 0 then RGBA pixels
     * (converted from BGRA). The zlib stream wraps stored
     * (uncompressed) DEFLATE blocks of at most 65535 bytes. */
    size_t raw_row = 1 + (size_t)w * 4;
    size_t raw_len = raw_row * (size_t)h;
    unsigned char *raw = (unsigned char *)malloc(raw_len);
    if (!raw) {
        free(bgra);
        sb_puts(text_out, "capture_screen: out of memory.");
        return 1;
    }
    for (int row = 0; row < h; row++) {
        unsigned char *dst = raw + (size_t)row * raw_row;
        const unsigned char *src = bgra + (size_t)row * (size_t)w * 4;
        dst[0] = 0;
        for (int px = 0; px < w; px++) {
            dst[1 + (size_t)px * 4 + 0] = src[(size_t)px * 4 + 2]; /* R */
            dst[1 + (size_t)px * 4 + 1] = src[(size_t)px * 4 + 1]; /* G */
            dst[1 + (size_t)px * 4 + 2] = src[(size_t)px * 4 + 0]; /* B */
            dst[1 + (size_t)px * 4 + 3] = src[(size_t)px * 4 + 3]; /* A */
        }
    }
    free(bgra);

    /* Adler32 of the raw data. */
    unsigned long adler_a = 1, adler_b = 0;
    for (size_t i = 0; i < raw_len; i++) {
        adler_a = (adler_a + raw[i]) % 65521;
        adler_b = (adler_b + adler_a) % 65521;
    }
    unsigned long adler = (adler_b << 16) | adler_a;

    size_t blocks = (raw_len + 65534) / 65535;
    size_t zcap = 2 + raw_len + blocks * 5 + 4;
    unsigned char *z = (unsigned char *)malloc(zcap);
    if (!z) {
        free(raw);
        sb_puts(text_out, "capture_screen: out of memory.");
        return 1;
    }
    size_t zp = 0;
    z[zp++] = 0x78; /* zlib header: 32K window, no/low compression */
    z[zp++] = 0x01;
    size_t off = 0;
    while (off < raw_len) {
        size_t chunk = raw_len - off;
        if (chunk > 65535) chunk = 65535;
        int last = (off + chunk == raw_len);
        z[zp++] = (unsigned char)(last ? 1 : 0); /* BFINAL, BTYPE=00 */
        z[zp++] = (unsigned char)(chunk & 0xFF);
        z[zp++] = (unsigned char)((chunk >> 8) & 0xFF);
        unsigned int nlen = (unsigned int)(~chunk) & 0xFFFF;
        z[zp++] = (unsigned char)(nlen & 0xFF);
        z[zp++] = (unsigned char)((nlen >> 8) & 0xFF);
        memcpy(z + zp, raw + off, chunk);
        zp += chunk;
        off += chunk;
    }
    z[zp++] = (unsigned char)((adler >> 24) & 0xFF);
    z[zp++] = (unsigned char)((adler >> 16) & 0xFF);
    z[zp++] = (unsigned char)((adler >> 8) & 0xFF);
    z[zp++] = (unsigned char)(adler & 0xFF);
    free(raw);
    size_t zlen = zp;

    /* PNG assembly into a StrBuf (binary; sb_putn throughout). */
    static const unsigned char png_sig[8] =
        { 137, 80, 78, 71, 13, 10, 26, 10 };
    StrBuf png;
    sb_init(&png);
    sb_putn(&png, (const char *)png_sig, 8);

    /* CRC32 (PNG polynomial) over chunk type + data. */
    unsigned long crc_table[256];
    for (unsigned long n = 0; n < 256; n++) {
        unsigned long c = n;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320UL ^ (c >> 1)) : (c >> 1);
        crc_table[n] = c;
    }

    unsigned char ihdr[13];
    ihdr[0] = (unsigned char)((w >> 24) & 0xFF);
    ihdr[1] = (unsigned char)((w >> 16) & 0xFF);
    ihdr[2] = (unsigned char)((w >> 8) & 0xFF);
    ihdr[3] = (unsigned char)(w & 0xFF);
    ihdr[4] = (unsigned char)((h >> 24) & 0xFF);
    ihdr[5] = (unsigned char)((h >> 16) & 0xFF);
    ihdr[6] = (unsigned char)((h >> 8) & 0xFF);
    ihdr[7] = (unsigned char)(h & 0xFF);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 6;  /* color type RGBA */
    ihdr[10] = 0; /* compression */
    ihdr[11] = 0; /* filter */
    ihdr[12] = 0; /* interlace */

    const struct { const char *type; const unsigned char *data; size_t len; }
        chunks[3] = {
            { "IHDR", ihdr, 13 },
            { "IDAT", z, zlen },
            { "IEND", NULL, 0 },
        };
    for (int ci = 0; ci < 3; ci++) {
        unsigned char hdr[8];
        hdr[0] = (unsigned char)((chunks[ci].len >> 24) & 0xFF);
        hdr[1] = (unsigned char)((chunks[ci].len >> 16) & 0xFF);
        hdr[2] = (unsigned char)((chunks[ci].len >> 8) & 0xFF);
        hdr[3] = (unsigned char)(chunks[ci].len & 0xFF);
        memcpy(hdr + 4, chunks[ci].type, 4);
        sb_putn(&png, (const char *)hdr, 8);
        if (chunks[ci].len)
            sb_putn(&png, (const char *)chunks[ci].data, chunks[ci].len);
        unsigned long crc = 0xFFFFFFFFUL;
        for (int k = 0; k < 4; k++)
            crc = crc_table[(crc ^ (unsigned char)chunks[ci].type[k]) & 0xFF]
                  ^ (crc >> 8);
        for (size_t k = 0; k < chunks[ci].len; k++)
            crc = crc_table[(crc ^ chunks[ci].data[k]) & 0xFF] ^ (crc >> 8);
        crc ^= 0xFFFFFFFFUL;
        unsigned char crcb[4];
        crcb[0] = (unsigned char)((crc >> 24) & 0xFF);
        crcb[1] = (unsigned char)((crc >> 16) & 0xFF);
        crcb[2] = (unsigned char)((crc >> 8) & 0xFF);
        crcb[3] = (unsigned char)(crc & 0xFF);
        sb_putn(&png, (const char *)crcb, 4);
    }
    free(z);

    /* ---- base64 (in-house) ---- */
    static const char b64[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    StrBuf b64buf;
    sb_init(&b64buf);
    for (size_t i = 0; i < png.len; i += 3) {
        size_t rem = png.len - i;
        unsigned int v = (unsigned int)(unsigned char)png.buf[i] << 16;
        if (rem > 1) v |= (unsigned int)(unsigned char)png.buf[i + 1] << 8;
        if (rem > 2) v |= (unsigned int)(unsigned char)png.buf[i + 2];
        sb_putc(&b64buf, b64[(v >> 18) & 63]);
        sb_putc(&b64buf, b64[(v >> 12) & 63]);
        sb_putc(&b64buf, rem > 1 ? b64[(v >> 6) & 63] : '=');
        sb_putc(&b64buf, rem > 2 ? b64[v & 63] : '=');
    }

    sb_printf(text_out, "capture_screen: %dx%d PNG, %zu bytes, via %s",
              w, h, png.len, origin ? origin : "stdio");
    sb_puts(content_out, "[{\"type\":\"text\",\"text\":");
    sb_put_json_string(content_out, text_out->buf ? text_out->buf : "");
    sb_puts(content_out, "},{\"type\":\"image\",\"data\":\"");
    if (b64buf.buf) sb_puts(content_out, b64buf.buf);
    sb_puts(content_out, "\",\"mimeType\":\"image/png\"}]");
    sb_free(&png);
    sb_free(&b64buf);
    return 0;
#endif
}
