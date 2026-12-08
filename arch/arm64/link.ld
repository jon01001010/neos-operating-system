ENTRY(_start)

SECTIONS {
    . = 0x80000;
    .text : {
        KEEP(*(.text.boot))
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    /* CherryUSB's class drivers list themselves here (CLASS_INFO_DEFINE). */
    .usbh_class_info : {
        __usbh_class_info_start__ = .;
        KEEP(*(.usbh_class_info))
        __usbh_class_info_end__ = .;
    }
    .data   : { *(.data*) }

    . = ALIGN(16);
    __bss_start = .;
    .bss : { *(.bss*) *(COMMON) }
    . = ALIGN(16);
    __bss_end = .;

    /* 4 MB stack. The interpreter recurses once per NB call, with a few
     * KB of C stack per call; a large program (doom.nb) nests deeply. */
    . = ALIGN(16);
    __stack_bottom = .;
    . = . + 0x400000;
    __stack_top = .;

    /* Cores 1-3: 4 MB each, for the same reason (a module placed on
     * another core runs the interpreter there). Core n's stack top is
     * __stack2_top - (n - 1) * __stack2_size. */
    __stack2_size = 0x400000;
    . = ALIGN(16);
    . = . + 3 * 0x400000;
    __stack2_top = .;

    /* 384 MB heap. The ~200 modules of the desktop and library use about
     * 15 MB between them; a large program such as doom.nb takes 32 MB of
     * linear memory, and growing a module's memory briefly needs the old
     * and new copy at once. The Pi 3B has 1 GB, of which the firmware
     * keeps the top for the GPU (gpu_mem, 64 MB by default), and the
     * framebuffer it hands out lies above this. */
    . = ALIGN(16);
    __heap_start = .;
    . = . + 0x18000000;
    __heap_end = .;
}
