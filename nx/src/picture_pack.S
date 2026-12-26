/* h2nx: the h2nx Settings picture (assets/settings-picture), baked by
 * scripts/picture_bake.py into the game's texture and linked in whole for
 * h2nx_picture.c. The build bakes it into its own folder and passes that
 * folder to the assembler (-Wa,-I). */
#if defined(__APPLE__)      /* Mach-O: its section, and C names begin with _ */
#define h2nx_picture_start _h2nx_picture_start
#define h2nx_picture_end _h2nx_picture_end
    .section __TEXT,__const
#else
    .section .rodata
#endif
    .balign 16
    .global h2nx_picture_start
h2nx_picture_start:
    .incbin "settings-picture.bin"
    .global h2nx_picture_end
h2nx_picture_end:
    .byte 0
#if defined(__linux__) && defined(__ELF__)
    .section .note.GNU-stack,"",%progbits
#endif
