/* qr_neos.c: NEos's calls to Nayuki's QR Code generator (third_party/
 * qrcodegen, MIT licence, unchanged), made into the module qr.nb by
 * tools/pipeline/c2nb.sh (--public qr_neos.c).
 *
 *   qr_make(text)        a QR code of the text (bytes as they are, error
 *                        correction medium, the smallest version that
 *                        holds it): its size in squares a side, or -1
 *   qr_size()            the size of the code made last, 0 if none
 *   qr_at(x, y)          1 if square (x, y) is dark, else 0
 *   qr_draw(x, y, w, h)  draws the code made last, as large as fits in
 *                        the rectangle with a quiet border of 4 squares
 *                        (white), centred: the side drawn, 0 if none
 *
 * The code is kept until the next qr_make (one at a time: 3.9 KB); a
 * qr_make of the same text as the last one only answers its size, so a
 * window can ask for its code before each draw (another module may have
 * made one in between). */
#include <stdint.h>
#include <stdbool.h>
#include "qrcodegen.h"

extern void host_draw_fill(int r, int g, int b);
extern void host_draw_rect(int x, int y, int w, int h);

static uint8_t code[qrcodegen_BUFFER_LEN_MAX];
static uint8_t temp[qrcodegen_BUFFER_LEN_MAX];
static int made;
static char last[512];
static int cached;

int make(const char *text)
{
    int i = 0;
    if (made && cached && text) {
        while (i < (int)sizeof last && text[i] == last[i] && text[i]) i++;
        if (i < (int)sizeof last && text[i] == last[i]) return qrcodegen_getSize(code);
    }
    made = 0;
    cached = 0;
    if (!text || !qrcodegen_encodeText(text, temp, code, qrcodegen_Ecc_MEDIUM,
                                       qrcodegen_VERSION_MIN, qrcodegen_VERSION_MAX,
                                       qrcodegen_Mask_AUTO, true))
        return -1;
    made = 1;
    for (i = 0; i < (int)sizeof last - 1 && text[i]; i++) last[i] = text[i];
    last[i] = 0;
    cached = !text[i];
    return qrcodegen_getSize(code);
}

int size(void)
{
    return made ? qrcodegen_getSize(code) : 0;
}

int at(int x, int y)
{
    return made && qrcodegen_getModule(code, x, y) ? 1 : 0;
}

int draw(int x, int y, int w, int h)
{
    if (!made) return 0;
    int n = qrcodegen_getSize(code), all = n + 8;
    int side = w < h ? w : h, cell = side / all;
    if (cell < 1) return 0;
    side = cell * all;
    x += (w - side) / 2;
    y += (h - side) / 2;
    host_draw_fill(255, 255, 255);
    host_draw_rect(x, y, side, side);
    host_draw_fill(0, 0, 0);
    x += 4 * cell;
    y += 4 * cell;
    for (int r = 0; r < n; r++) {
        /* a run of dark squares in a row is one rectangle */
        int c = 0;
        while (c < n) {
            if (!qrcodegen_getModule(code, c, r)) { c++; continue; }
            int s = c;
            while (c < n && qrcodegen_getModule(code, c, r)) c++;
            host_draw_rect(x + s * cell, y + r * cell, (c - s) * cell, cell);
        }
    }
    return side;
}
