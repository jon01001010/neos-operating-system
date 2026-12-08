#!/bin/bash
# NEos pipeline — one-shot install + verify script.
# Idempotent: safe to re-run.

set -e
cd "$(dirname "$0")/pipeline"

echo "=== NEos Pipeline install + verify ==="
echo

# 1. node_modules — vendored in this bundle, but npm install is safe to re-run
if [ ! -d node_modules ]; then
    echo "Installing npm dependencies (acorn, parse5, postcss)..."
    npm install --silent --no-audit --no-fund
fi

# 2. nbparse_native — rebuild if missing or older than sources
if [ ! -x nbparse_native ] || [ kernel_src/nb_parse.c -nt nbparse_native ]; then
    echo "Building nbparse_native..."
    gcc -Ikernel_src nbparse_native.c kernel_src/nb_parse.c kernel_src/nb_emit_bytecode.c -o nbparse_native
fi

# 3. Verify tools
echo
echo "=== Tool check ==="
node check_tools.js

# 4. Run the suite
echo
echo "=== Running test suite ==="
CAS9_MODE=strict node test.js | tail -5

echo
echo "=== Ready ==="
echo "Try: node css2pars.js examples-css/theme.css > /tmp/theme.pars.json"
echo "     node pars2nb.js /tmp/theme.pars.json"
