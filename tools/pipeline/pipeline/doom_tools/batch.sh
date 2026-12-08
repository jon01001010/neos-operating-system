#!/bin/bash
# batch.sh <file.c> [extra -D flags] — the per-file loop
F="$1"; shift
B=$(basename "$F" .c)
./prepass.sh "$F" "$@" > /tmp/${B}_clean.c 2>/dev/null || { echo "$B: PREPASS FAIL"; exit 1; }
cd pipeline/pipeline_only/pipeline
timeout 60 node c2nb-v9.js /tmp/${B}_clean.c > /tmp/${B}.nb 2>/tmp/${B}.terr
[ $? -ne 0 ] && { echo "$B: TRANSLATE FAIL/HANG"; exit 2; }
node nbasm.js /tmp/${B}.nb > /tmp/${B}.json 2>/tmp/${B}.aerr
if [ $? -ne 0 ]; then echo "$B: ASSEMBLE FAIL: $(grep -m1 'Error' /tmp/${B}.aerr | head -c 80)"; exit 3; fi
echo "$B: OK ($(grep -cE '^export func' /tmp/${B}.nb) funcs, $(grep -c '^data ' /tmp/${B}.nb) data lines)"
