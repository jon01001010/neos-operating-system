#include <stdio.h>
#include <stdlib.h>

/* Mock the host_draw_* externs by recording what was called.
 * The test verifies our render functions emit the right call sequence
 * with the right values from the CSS. */

static int last_fill_r, last_fill_g, last_fill_b;
static int last_rect_x, last_rect_y, last_rect_w, last_rect_h;
static int call_count;

void host_draw_fill(int r, int g, int b) {
    last_fill_r = r; last_fill_g = g; last_fill_b = b;
    call_count++;
}
void host_draw_rect(int x, int y, int w, int h) {
    last_rect_x = x; last_rect_y = y; last_rect_w = w; last_rect_h = h;
    call_count++;
}
void host_draw_stroke_color(int r, int g, int b) { (void)r;(void)g;(void)b; }
void host_draw_stroke(int w) { (void)w; }
void host_draw_rect_stroke(int x,int y,int w,int h) { (void)x;(void)y;(void)w;(void)h; }
void host_draw_str(int x,int y,int s) { (void)x;(void)y;(void)s; }
void host_draw_clear(int r,int g,int b) { (void)r;(void)g;(void)b; }

extern int card_width(void);
extern int card_height(void);
extern int card_bg(void);
extern int card_color(void);
extern int card_radius(void);
extern int card_padding_top(void);
extern int card_padding_right(void);
extern int card_padding_bottom(void);
extern int card_padding_left(void);
extern void card_render(int x, int y);

extern int title_color(void);
extern int title_font_size(void);
extern int title_font_weight(void);

extern int button_width(void);
extern int button_height(void);
extern int button_bg(void);
extern int button_color(void);
extern int button_radius(void);
extern void button_render(int x, int y);

int main(void) {
    printf("--- Static accessor checks ---\n");
    printf("card_width       = %d (expect 320)\n", card_width());
    printf("card_height      = %d (expect 200)\n", card_height());
    printf("card_bg          = %#08x (expect 0xffffff)\n", card_bg());
    printf("card_color       = %#08x (expect 0x333333)\n", card_color());
    printf("card_radius      = %d (expect 8)\n", card_radius());
    printf("card_padding_top = %d (expect 16)\n", card_padding_top());
    printf("title_color      = %#08x (expect 0x1166cc)\n", title_color());
    printf("title_font_size  = %d (expect 24)\n", title_font_size());
    printf("title_font_weight= %d (expect 700)\n", title_font_weight());
    printf("button_width     = %d (expect 120)\n", button_width());
    printf("button_height    = %d (expect 32)\n", button_height());
    printf("button_bg        = %#08x (expect 0x4488ff)\n", button_bg());
    printf("button_color     = %#08x (expect 0xffffff)\n", button_color());

    printf("\n--- Render check ---\n");
    call_count = 0;
    card_render(10, 20);
    printf("card_render(10,20) → %d calls\n", call_count);
    printf("  fill rgb = (%d,%d,%d)  (expect 255,255,255)\n",
           last_fill_r, last_fill_g, last_fill_b);
    printf("  rect xywh = (%d,%d,%d,%d)  (expect 10,20,320,200)\n",
           last_rect_x, last_rect_y, last_rect_w, last_rect_h);

    call_count = 0;
    button_render(50, 100);
    printf("button_render(50,100) → %d calls\n", call_count);
    printf("  fill rgb = (%d,%d,%d)  (expect 68,136,255)\n",
           last_fill_r, last_fill_g, last_fill_b);
    printf("  rect xywh = (%d,%d,%d,%d)  (expect 50,100,120,32)\n",
           last_rect_x, last_rect_y, last_rect_w, last_rect_h);

    return 0;
}
