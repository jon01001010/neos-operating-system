# Network security tests (net/neos_net.c with lwIP and Mbed TLS, host build)

glue.c includes the real net/neos_net.c unchanged and links it with lwIP,
Mbed TLS and the NB core, built for the host with ASan/UBSan. Module
memory is a real NB program, so the real bounds checks apply. Frames go
in through host_net_input and out through host_net_output, as ip.nb does.

Build (from the repo root): make -f tests/security/net/Makefile -j4
(output in build/secnet)

| What | Command |
|---|---|
| TLS read with a negative max (stack overflow in hs_read) | sh tests/security/net/mkcerts.sh && ASAN_OPTIONS=detect_leaks=0 build/secnet/tlsread build/secnet/certs -1 |
| host_net_output with a negative length (mem_write wrap) | ASAN_OPTIONS=detect_leaks=0 build/secnet/scenarios outneg |
| Handle scenarios: no owner, slot reuse, DNS race, 64 KB drop, tiny window | ASAN_OPTIONS=detect_leaks=0 build/secnet/scenarios |
| Frame fuzz (40 seeds x 2 modes x 50000 steps) | sh tests/security/net/campaign.sh 40 50000 |

Not done: hostile HTML to browser.nb, hostile replies to claudeapi.nb
(prompt injection end to end), WPA2/EAPOL frames.
