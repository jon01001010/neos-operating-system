#!/usr/bin/env bash
# run_verilog_tests.sh — compile each NB test to Verilog, simulate
# under iverilog, report pass/fail.
#
# Requires: node, iverilog, vvp.
# On Debian/Ubuntu: sudo apt install iverilog nodejs

set -e
cd "$(dirname "$0")"

PIPELINE_DIR=".."
TESTS=(test_if:tb_max test_chain:tb_chain test_loop:tb_loop test_divmod:tb_divmod test_phi:tb_phi test_ifonly:tb_ifonly test_nest:tb_nest)

total_pass=0
total_fail=0

for entry in "${TESTS[@]}"; do
  src="${entry%%:*}"
  tb="${entry##*:}"

  echo "── ${src} ──────────────────────────────"

  # Regenerate Verilog from .nb (proves the pipeline is reproducible)
  node "${PIPELINE_DIR}/nbasm.js"     "${src}.nb"  > "${src}.json"
  node "${PIPELINE_DIR}/nb2verilog.js" "${src}.json" > "${src}.v"

  # Compile and run
  iverilog -o "${tb}" "${src}.v" "${tb}.v"
  out=$(vvp "${tb}" 2>&1)
  echo "${out}" | grep -E '^(PASS|FAIL|Result)'

  pass=$(echo "${out}" | grep -c '^PASS' || true)
  fail=$(echo "${out}" | grep -c '^FAIL' || true)
  total_pass=$((total_pass + pass))
  total_fail=$((total_fail + fail))

  rm -f "${src}.json" "${tb}"
  echo
done

echo "═══════════════════════════════════════════"
echo "TOTAL: ${total_pass} passed, ${total_fail} failed"
[ "${total_fail}" -eq 0 ]
