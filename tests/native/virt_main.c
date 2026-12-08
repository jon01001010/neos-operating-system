/* virt_main.c — main() for the host tests when they run bare-metal under
 * QEMU's virt machine (make check-native). picolibc's semihosting start
 * code passes no arguments, so this reads the command line through
 * semihosting and calls the test's own main, renamed test_main. */
#undef main
#include <semihost.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int test_main(int argc, char** argv);

int main(void) {
    static char line[8192];
    static char* argv[256];
    int argc = 0;
    if (sys_semihost_get_cmdline(line, sizeof line) != 0) line[0] = 0;
    for (char* p = strtok(line, " "); p && argc < 255; p = strtok(NULL, " "))
        argv[argc++] = p;
    argv[argc] = NULL;
    int r = test_main(argc, argv);
    fflush(stdout);
    exit(r);
}
