# The NEos core, from the repo as it is: the kernel, the NB toolchain
# (parse, bytecode, interpreter: no native compiler, it makes ARM code),
# the host services and the shell (the module loader).
set(R ${CMAKE_CURRENT_LIST_DIR}/../../../../..)
file(GLOB HOST_SRCS ${R}/host/*.c)
idf_component_register(
    SRCS
        ${R}/kernel/kernel.c
        ${R}/nb/nb_parse.c ${R}/nb/nb_emit_bytecode.c ${R}/nb/nb_interp.c
        ${R}/nb/nb_validate.c ${R}/nb/nb_runtime.c
        ${HOST_SRCS}
        ${R}/shell/shell_host.c
        ${R}/fs/fat.c
    INCLUDE_DIRS
        ${R}/kernel ${R}/nb ${R}/host ${R}/shell ${R}/lib ${R}/fs ${R}/drivers/rpi
    PRIV_INCLUDE_DIRS
        ${R}/drivers/usb ${R}/arch/arm64
    PRIV_REQUIRES neos_port
    LDFRAGMENTS linker.lf)
# The repo's code builds with -Wall on the Pi; here its warnings show
# but do not stop the build.
# int32_t is a long on this chip: the %d prints are right (both 32 bits).
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu11 -Wno-error -Wno-error=format -Wno-format)
# A measuring build (shell/shell_memtrace.h): idf.py -D NEOS_MEM_TRACE=1
# (the watch interpreter is slower: steps 4 s apart, from 40 s).
if(NEOS_MEM_TRACE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NEOS_MEM_TRACE MT_START_MS=40000 MT_STEP_MS=4000)
endif()
