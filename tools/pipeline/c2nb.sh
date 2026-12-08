#!/bin/sh
# c2nb.sh: translate C into a NEos module, one command.
#
#   sh tools/pipeline/c2nb.sh [-o OUT.nb] [--name NAME] [--description TEXT]
#        [--root DIR] [--public FILE.c] [-DNAME[=VALUE]] FILE.c [FILE.h ...]
#   sh tools/pipeline/c2nb.sh --check MODULE.nb [MORE.nb ...]
#   sh tools/pipeline/c2nb.sh --again MODULE.nb [MORE.nb ...]
#
# The road: the C files (copied into a scratch folder with the headers
# given) -> clang --target=wasm32 with the flags below -> .wasm with its
# C line table (-g) -> tools/pipeline/wasm2nb_neos.js -> NAME.nb (the C
# carried inside, blocks `source`, `source2` ...) -> tools/cas10_align.py
# (the footer) -> NEos's parser and checker, and the module's init run
# (tests/pipeline/pipeline_run.c). This is a translator (transpile): the
# .nb is readable source made from source, never a compiled blob.
#
# The C library (part 6, tools/pipeline/libc, its README): the program is
# built against libc/include (musl's headers). The pieces of the C library
# it uses (string.h, ctype.h, stdlib.h, stdio.h, malloc, frexp ...) are
# found the way a linker finds them: the program's objects linked against
# the C library as an archive (built once, build/pipe/libc-*), whose
# members wasm-ld pulls in (--trace) are the files needed. Those C files
# are then translated INTO the module with the program, like its own C,
# and carried in its block `libc`. A file given on the command line that
# lies in tools/pipeline/libc (libc/src/..., libc/libm/...) is a C library
# file too (libm.nb is made that way). C's maths functions of plain
# values (pow sin ...) are not in the archive: the translator sends them
# to the shared module libm.nb.
#
# --root DIR: the files keep their paths below DIR (a library's tests/x.c
# that includes "../lib.c" and "unity/src/unity.h"), carried under those
# paths; without it every file is copied flat, by its name.
# --public FILE.c (repeatable): only the functions defined in FILE.c are
# exported (<module>_<name>); the rest of the program's C (a library the
# file wraps) stays inside the module, as the C library's functions do.
# -DNAME[=VALUE]: a macro for the program's C (as a library's build sets
# it, e.g. cJSON's -DENABLE_LOCALES); it is in the clang line.
# --flat: C recursion without NB recursion (part 8, tools/pipeline/
# nb_flatcalls.js): functions that call each other in a cycle run in one
# NB function, their calls kept on a stack in the module's memory, so C
# may recurse as deep as C2NB_STACK allows, not NEos's 256 calls.
# --budget N: the module's header line `// budget: N` (a system module's
# own instruction budget a call, the shell's; js.nb runs scripts).
# All three are written in the module's header, and --check uses them.
#
# --check: take the C out of each module's source blocks (and the C
# library files out of block libc), translate it again with the flags
# its header names, and compare: the module must be exactly what its
# carried source translates to now (the date line and the footer aside).
# Exit 1 if one differs. --again: translate each module anew from its
# carried C (after a change to the translator or the C library), keeping
# its footer.
#
# Environment: C2NB_OPT (default "-O2 -fno-inline -fno-unroll-loops", see NEOS-STATUS.md "Which -O"),
# C2NB_STACK (bytes of C stack, default 8192), NODE, CLANG, W2NB (another
# translator to use, e.g. an older one for measure.sh's before/after).
set -u
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../.." && pwd)
NODE=${NODE:-$(command -v node || echo /opt/node22/bin/node)}
CLANG=${CLANG:-clang}
AR=${AR_WASM:-$(command -v llvm-ar || command -v llvm-ar-18 || echo llvm-ar)}
OPT=${C2NB_OPT:--O2 -fno-inline -fno-unroll-loops}
STACK=${C2NB_STACK:-8192}
LIBC="$HERE/libc"
# how the C library's files are built (as musl builds itself: C99, no
# strict aliasing, its internal headers first)
LIBC_FLAGS="-std=c99 -fno-strict-aliasing -D_XOPEN_SOURCE=700 -nostdinc -Ilibc/arch/neos -Ilibc/src/include -Ilibc/src/internal -isystem libc/include -w"
B="$ROOT/build/pipe"
ROOTDIR=""; PUBLIC=""; DEFS=""; BUDGET=""; FLAT=""
mkdir -p "$B"

piperun() {
  if [ ! -x "$B/piperun" ] || [ "$ROOT/tests/pipeline/pipeline_run.c" -nt "$B/piperun" ]; then
    cc -O1 -w -I"$ROOT/nb" -o "$B/piperun" "$ROOT/tests/pipeline/pipeline_run.c" \
       "$ROOT/nb/nb_parse.c" "$ROOT/nb/nb_emit_bytecode.c" "$ROOT/nb/nb_interp.c" "$ROOT/nb/nb_validate.c" \
       -rdynamic -lm -ldl || exit 1
  fi
  # shellcheck disable=SC2086
  "$B/piperun" $(with_mods "$@") "$@"
}

# the modules a translated module calls through the kernel, to load
# beside it: i64.nb, f64.nb, libm.nb (libm.nb itself calls both)
with_mods() {
  w=""; l=0
  for x in "$@"; do
    grep -q '^// extern i32 libm_' "$x" 2>/dev/null && l=1
  done
  for x in "$@"; do
    { [ $l = 1 ] || grep -q '^// extern i32 i64_' "$x" 2>/dev/null; } && w="--with $ROOT/modules/shell/i64.nb"
  done
  for x in "$@"; do
    { [ $l = 1 ] || grep -q '^// extern i32 f64_' "$x" 2>/dev/null; } && w="$w --with $ROOT/modules/shell/f64.nb"
  done
  [ $l = 1 ] && w="$w --with $ROOT/modules/shell/libm.nb"
  echo "$w"
}
[ "${1:-}" = "--with-mods" ] && { shift; with_mods "$@"; exit 0; }

# a path in tools/pipeline/libc: its part from libc/ on, else nothing
libc_rel() { echo "/$1" | sed -n 's|.*/\(libc/src/.*\)$|\1|p; t; s|.*/\(libc/libm/.*\)$|\1|p'; }

# the C library as an archive of its files (libc/src, one member a file),
# only to find which files a program needs; built again when a file changed
libc_archive() {
  key=$(echo "$CLANG $OPT $LIBC_FLAGS" | md5sum | cut -c1-8)
  A="$B/libc-$key"
  if [ ! -f "$A/libc.a" ] || [ -n "$(find "$LIBC" -type f -newer "$A/libc.a" | head -1)" ]; then
    rm -rf "$A"; mkdir -p "$A"
    for f in $(cd "$HERE" && find libc/src -name '*.c' | sort); do
      # shellcheck disable=SC2086
      ( cd "$HERE" && $CLANG --target=wasm32 $OPT -mno-bulk-memory $LIBC_FLAGS -c "$f" \
          -o "$A/$(echo "$f" | sed 's|^libc/||; s|/|@|g').o" ) || { echo "c2nb: the C library: $f does not build" >&2; return 1; }
    done
    "$AR" rc "$A/libc.a" "$A"/*.o || return 1
  fi
  echo "$A/libc.a"
}

# translate NAME OUT DATE DESC FILES... (files are paths; .c compiled, all carried)
translate() {
  name=$1; out=$2; date=$3; desc=$4; shift 4
  work=$(mktemp -d "$B/c2nb.XXXXXX")
  # the C library's headers: the same for every module, not carried
  mkdir -p "$work/libc/src/internal"
  cp -r "$LIBC/include" "$LIBC/arch" "$work/libc/" && cp -r "$LIBC/src/include" "$work/libc/src/" &&
    cp "$LIBC/src/internal/"*.h "$work/libc/src/internal/" || { rm -rf "$work"; return 1; }
  srcs=""; cs=""
  for f in "$@"; do
    rel=$(libc_rel "$f")
    if [ -n "$rel" ]; then
      mkdir -p "$work/$(dirname "$rel")" && cp "$f" "$work/$rel" || exit 1
    else
      # --root: its path below the root, else its name
      bn=$(basename "$f")
      if [ -n "$ROOTDIR" ]; then
        af="$(cd "$(dirname "$f")" && pwd)/$bn"
        case $af in "$ROOTDIR"/*) bn=${af#"$ROOTDIR"/} ;; esac
      fi
      mkdir -p "$work/$(dirname "$bn")" && cp "$f" "$work/$bn" || exit 1
      srcs="$srcs --source $bn"
      case $bn in *.c) cs="$cs $bn" ;; esac
    fi
  done
  for x in $PUBLIC; do srcs="$srcs --public $x"; done
  # setjmp/longjmp (part 8): a program whose C uses them is built with
  # clang's Emscripten lowering (LLVM splits each function that calls
  # setjmp, calls that may longjmp go through invoke_*; the helpers are
  # libc/src/emscripten/emscripten_setjmp.c, the unwinding is the
  # translator's): decided from the C itself, so --check does the same
  sjlj=""
  for f in $srcs; do
    case $f in --*) ;; *) grep -qw -e setjmp -e longjmp "$work/$f" 2>/dev/null && sjlj=" -mllvm -enable-emscripten-sjlj" ;; esac
  done
  wl="-Wl,--no-entry -Wl,--export-all -Wl,--allow-undefined -Wl,--no-merge-data-segments -Wl,--stack-first -Wl,-z,stack-size=$STACK"
  cflags="--target=wasm32 $OPT -g -nostdlib -mno-bulk-memory -nostdinc -isystem libc/include$DEFS$sjlj"
  flags="$cflags $wl"
  lflags="--target=wasm32 -nostdlib $wl"
  lib=$(libc_archive) || { rm -rf "$work"; return 1; }
  # a .c file another one #includes (cJSON's tests include ../cJSON.c) is
  # part of that one, not compiled by itself
  inc=""
  for c in $cs; do
    # shellcheck disable=SC2086
    inc="$inc $(cd "$work" && $CLANG $cflags -M "$c" 2>/dev/null | tr ' \\' '\n\n' | grep '\.c$' | grep -v "^$c\$")"
  done
  if [ -n "$(echo $inc)" ]; then
    keep=""
    for c in $cs; do
      ac=$(cd "$work" && realpath "$c")
      skip=0
      for i in $inc; do [ "$(cd "$work" && realpath "$i" 2>/dev/null)" = "$ac" ] && skip=1; done
      [ $skip = 0 ] && keep="$keep $c"
    done
    cs=$keep
  fi
  # shellcheck disable=SC2086
  (
    cd "$work" || exit 1
    for c in $cs; do $CLANG $cflags -c "$c" -o "$(echo "$c" | tr / @).o" || exit 1; done
    # the C library files given or needed: the archive's members the link pulls in
    lcs() { find libc/src libc/libm -name '*.c' 2>/dev/null | grep -v '^libc/src/include/' | sort; }
    for c in $(lcs); do $CLANG --target=wasm32 $OPT -g -mno-bulk-memory $LIBC_FLAGS -c "$c" -o "$(echo "$c" | tr / @).o" || exit 1; done
    objs() { for c in $cs; do echo "$(echo "$c" | tr / @).o"; done; for c in $(lcs); do echo "$(echo "$c" | tr / @).o"; done; }
    for m in $($CLANG $lflags -Wl,--trace -o probe.wasm $(objs) "$lib" 2>/dev/null | sed -n 's|.*libc\.a(\(.*\)\.o)$|\1|p'); do
      rel="libc/$(echo "$m" | tr @ /)"
      mkdir -p "$(dirname "$rel")" && cp "$LIBC/${rel#libc/}" "$rel" || exit 1
      # its own headers (beside it, e.g. picolibc's nano-malloc.h) go with it
      case $rel in libc/src/internal/*) ;; *)
        for h in "$LIBC/$(dirname "${rel#libc/}")"/*.h; do
          [ -f "$h" ] && [ ! -f "$(dirname "$rel")/$(basename "$h")" ] && cp "$h" "$(dirname "$rel")/"; done ;;
      esac
      $CLANG --target=wasm32 $OPT -g -mno-bulk-memory $LIBC_FLAGS -c "$rel" -o "$(echo "$rel" | tr / @).o" || exit 1
    done
    $CLANG $lflags -o m.wasm $(objs) || exit 1
  ) || { echo "c2nb: clang failed" >&2; rm -rf "$work"; return 1; }
  for f in $(cd "$work" && { find libc/src libc/libm -type f 2>/dev/null | grep -v '^libc/src/include/' | grep -v '^libc/src/internal/.*\.h$' | sort; }); do
    srcs="$srcs --source $f"
  done
  ver=$($CLANG --version | head -1)
  # shellcheck disable=SC2086
  ( cd "$work" && "$NODE" "${W2NB:-$HERE/wasm2nb_neos.js}" m.wasm --name "$name" $srcs $([ -z "$cs" ] && echo --export-libc) --clang "clang $flags$cs" \
      --clang-version "$ver" --libc-flags "clang --target=wasm32 $OPT -g -mno-bulk-memory $LIBC_FLAGS" \
      --date "$date" ${desc:+--description "$desc"} ${BUDGET:+--budget "$BUDGET"} $FLAT ) >"$out"
  rc=$?
  python3 "$ROOT/tools/cas10_align.py" "$out" >/dev/null || rc=1
  rm -rf "$work"
  return $rc
}

again=0
[ "${1:-}" = "--again" ] && { again=1; shift; set -- --check "$@"; }
if [ "${1:-}" = "--check" ]; then
  shift; bad=0
  if [ ! -x "$NODE" ] || ! $CLANG --print-targets 2>/dev/null | grep -q wasm32 ||
     ! { command -v llvm-dwarfdump || command -v llvm-dwarfdump-18; } >/dev/null; then
    echo "c2nb --check: skipped (needs node, clang with the wasm32 target, llvm-dwarfdump)"; exit 0
  fi
  for mod in "$@"; do
    name=$(sed -n 's|^// name: *||p' "$mod" | head -1)
    date=$(sed -n 's|^//   translated: *||p' "$mod" | head -1)
    desc=$(sed -n 's|^// description: *||p' "$mod" | head -1)
    BUDGET=$(sed -n 's|^// budget: *||p' "$mod" | head -1)
    FLAT=""; grep -q '^//   flat calls: ' "$mod" && FLAT=--flat
    line=$(sed -n 's|^//   clang: *||p' "$mod" | head -1)
    DEFS=$(echo "$line" | sed 's/ -Wl,.*//' | grep -o ' -D[^ ]*' | tr -d '\n')
    PUBLIC=$(sed -n 's|^//   public: *\(.*\) (only the functions.*|\1|p' "$mod" | head -1)
    OPT=$(echo "$line" | sed -n "s|.*--target=wasm32 \(.*\) -g -nostdlib.*|\1|p")
    STACK=$(echo "$line" | sed -n 's/.*stack-size=\([0-9]*\).*/\1/p')
    ex=$(mktemp -d "$B/check.XXXXXX")
    ROOTDIR=$ex
    # each block `source*` back into its file, block libc into its files
    # (each starts with a line `==== FILE (...) ====`); the files in order
    "$NODE" -e '
      const fs = require("fs"), path = require("path");
      const [mod, d] = process.argv.slice(1);
      const L = fs.readFileSync(mod, "utf8").split("\n");
      const out = []; let f = null, on = false, lib = false, buf = [];
      const flush = () => { if (f) { fs.mkdirSync(path.dirname(path.join(d, f)), { recursive: true });
        fs.writeFileSync(path.join(d, f), buf.join("\n") + "\n"); out.push(f); } f = null; buf = []; };
      for (const l of L) {
        let mm;
        if ((mm = /^\/\/ The C this module was translated from: (\S+) /.exec(l))) { f = mm[1]; continue; }
        if (/^\/\/ data source/.test(l)) { on = true; continue; }
        if (l === "// data libc") { lib = true; continue; }
        if ((on || lib) && /^\/\/ end /.test(l)) { flush(); on = lib = false; continue; }
        if (!on && !lib) continue;
        const t = l.replace(/^\/\/\| ?/, "");
        if (lib && (mm = /^==== (\S+) \(.*\) ====$/.exec(t))) { flush(); f = mm[1]; continue; }
        // a program of many files, all in block source (one line before each)
        if (on && (mm = /^==== (\S+) \(the program.s C\) ====$/.exec(t))) { flush(); f = mm[1]; continue; }
        buf.push(t);
      }
      console.log(out.join("\n"));' "$mod" "$ex" >"$ex/files" || bad=1
    set --
    for f in $(cat "$ex/files"); do set -- "$@" "$ex/$f"; done
    case "$desc" in "translated from C ("*") by tools/pipeline") desc="" ;; esac
    [ $again = 1 ] && date=$(date +%Y-%m-%d)
    translate "$name" "$ex/again.nb" "$date" "$desc" "$@" 2>"$ex/err"
    if [ $again = 1 ]; then
      # --again: the module translated anew from its carried C (today's
      # date), its footer kept
      if [ -s "$ex/again.nb" ]; then
        # (but its `data:` line from the new text: the blocks' names may change)
        dl=$(grep '^// data: ' "$ex/again.nb" | tail -1)
        { sed '/^\/\/ cas10:/,$d' "$ex/again.nb"; sed -n '/^\/\/ cas10:/,$p' "$mod" | sed "s|^// data: .*|$dl|"; } >"$ex/new" && cp "$ex/new" "$mod" &&
          python3 "$ROOT/tools/cas10_align.py" "$mod" >/dev/null && echo "$mod: translated again from its carried C"
      else echo "$mod: could not be translated again"; head -5 "$ex/err"; bad=1; fi
      rm -rf "$ex"; continue
    fi
    sed '/^\/\/ cas10:/,$d' "$mod" >"$ex/a"; sed '/^\/\/ cas10:/,$d' "$ex/again.nb" >"$ex/b"
    if cmp -s "$ex/a" "$ex/b"; then echo "$mod: the carried C translates to this text"
    else echo "$mod: DIFFERS from what its carried C translates to now:"; grep -v 'warning\|^ *[0-9]* |\|^ *|\|^ *\^' "$ex/err" | head -5
      diff "$ex/a" "$ex/b" | head -20; bad=1; fi
    rm -rf "$ex"
  done
  exit $bad
fi

out=""; name=""; desc=""
while [ $# -gt 0 ]; do
  case $1 in
    -o) out=$2; shift 2 ;;
    --root) ROOTDIR=$(cd "$2" && pwd) || exit 2; shift 2 ;;
    --public) PUBLIC="$PUBLIC $2"; shift 2 ;;
    -D*) DEFS="$DEFS $1"; shift ;;
    --budget) BUDGET=$2; shift 2 ;;
    --flat) FLAT=--flat; shift ;;
    --name) name=$2; shift 2 ;;
    --description) desc=$2; shift 2 ;;
    *) break ;;
  esac
done
[ $# -gt 0 ] || { echo "usage: c2nb.sh [-o OUT.nb] [--name NAME] [--description TEXT] FILE.c [FILE.h ...]" >&2; exit 2; }
[ -n "$name" ] || name=$(basename "$1" .c)
# --public: by the file's name as carried (its path below --root)
PUBLIC=$(for x in $PUBLIC; do
  if [ -n "$ROOTDIR" ] && [ -f "$x" ]; then a="$(cd "$(dirname "$x")" && pwd)/$(basename "$x")"; echo "${a#"$ROOTDIR"/}"
  else basename "$x"; fi; done | tr '\n' ' ')
[ -n "$out" ] || out="$name.nb"
translate "$name" "$out" "$(date +%Y-%m-%d)" "$desc" "$@"
rc=$?
piperun "$out" | sed 's/^/c2nb: /'
[ "$(piperun "$out" | tail -1)" = PASSED ] || rc=1
exit $rc
