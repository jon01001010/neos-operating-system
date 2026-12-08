# Upstream patches applied to the neos-host sources

These are bugs found in the upstream neos-host source while bringing it up
on bare metal. Each is a minimal, surgical fix; original line is preserved
in a comment so it's clear what changed.

## 1. host_draw.c line 352 — bitmap font bit-order mirror

**Bug:** The 5×7 ASCII font in `font_ascii[]` is stored MSB-left (bit 4 is
the leftmost pixel of each row), but the renderer in `draw_glyph` reads
LSB-left (bit 0 is treated as leftmost). The result: every glyph is
horizontally mirrored. Digits "1" and "2" render as "I" and "S"
respectively. Text becomes unreadable.

**Original:**
```c
if (g[row] & (1 << col))
    fill_rect(s, x + col * cell, y + row * cell, cell, cell);
```

**Patched:**
```c
if (g[row] & (1 << (4 - col)))   /* font data is MSB-left, not LSB-left */
    fill_rect(s, x + col * cell, y + row * cell, cell, cell);
```

**Verification:** the font definition for `'/'` is
`{0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10}`. With MSB-left interpretation,
row 0 (`0x01 = 00001`) has its set pixel at the rightmost column; row 6
(`0x10 = 10000`) has its set pixel at the leftmost. That traces a forward
slash. The unpatched code produced a backslash.

This patch should go upstream into `host_draw.c` in the source tree.
