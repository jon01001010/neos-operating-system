# CSS → NEos UI modules

The `css2pars.js` tool reads a CSS file (using postcss) and emits a
`.pars` JSON AST shaped for the rest of the pipeline:

```
style.css
   │
   ▼  postcss.parse — produces CSS AST
   │
   ▼  walk rules, collect properties per selector
   │
   ▼  emit FunctionDeclarations:
   │    - <selector>_<prop>() → i32  (getter per property)
   │    - <selector>_render(x, y)    (calls host_draw_*)
   │
style.pars.json
   │
   ▼  parstype → typed .pars
   │
   ▼  pars2nb --module=style --category=ui
   │
style.nb
   │
   ▼  SD card → NEos kernel
   │
[sdload]  style ... ok
[sdload]  style exports 21 functions
```

## What gets supported in v1.0

**Selectors:** class (`.card`), id (`#main`)

**Properties:**
- `width`, `height` → `<sel>_width`, `<sel>_height`
- `background`, `background-color` → `<sel>_bg` (packed RGB)
- `color` → `<sel>_color` (packed RGB)
- `border-color`, `border-width`, `border-radius`
- `padding`, `margin` → top/right/bottom/left getters
- `font-size`, `font-weight`

**Color values:** `#rgb`, `#rrggbb`, `rgb(r,g,b)`, named colors (`white`, `red`, `blue`, etc)

**Length values:** `12px` or `12` (treated as i32 pixel count)

## What does NOT get supported yet

- Multi-selector rules (`.foo, .bar { ... }`) — only first selector handled
- Descendant combinators (`.card h1`) — treated as one name
- `@media`, `@keyframes` — ignored
- Pseudo-classes (`:hover`, `:active`)
- Flex/grid layout
- Calc(), CSS variables

## Build

```sh
node css2pars.js theme.css \
  | node parstype.js \
  | node pars2nb.js --module=theme --category=ui \
                    --description="CSS-derived UI theme" \
  > theme.nb
```

## Verify off-device

```sh
node nbasm.js theme.nb > theme.json
node nb2arm.js theme.json > theme.s
aarch64-linux-gnu-gcc -static theme_driver.c theme.s -o theme.exe
qemu-aarch64 ./theme.exe
```

Driver `theme_driver.c` mocks `host_draw_*` and verifies the right
calls flow through with the right values.

## Verify on NEos

```sh
mcopy -i sd.img theme.nb ::modules/
qemu-system-aarch64 -M raspi3b -kernel kernel8.img -serial stdio \
  -display none -drive if=sd,index=0,file=sd.img,format=raw
```

Boot log should show:
```
[sdload]   theme ... ok
[sdload]   theme exports 21 functions
```

## Why this matters

CSS is already the world's most widely-known UI declaration language.
Every web designer, every front-end developer, knows it. By making CSS
compile to NEos `.nb` modules, the substrate gains a UI authoring path
that doesn't require learning a new language or DSL.

Combined with a future `html2pars`, the pipeline can lower **HTML +
CSS as a full UI layer** onto NEos. The substrate's existing
`canvas.nb` / `wm.nb` / `desktop.nb` modules become the rendering
backend; CSS becomes the styling layer; HTML becomes the structure.
The same web stack the world uses, running on a bare-metal Pi.

The pipeline is now a CSS engine targeting NEos.
