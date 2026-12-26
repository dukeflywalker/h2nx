/* h2nx: the player's 1.5 executables (scripts/xbe_bake.py), linked in whole
 * for h2nx_xbe.c. The build passes the folder of xbe.pack (-Wa,-I). */
    .section .rodata
    .balign 16
    .global h2nx_xbe_pack
h2nx_xbe_pack:
    .incbin "xbe.pack"
    .global h2nx_xbe_pack_end
h2nx_xbe_pack_end:
    .byte 0
#if defined(__linux__) && defined(__ELF__)
    .section .note.GNU-stack,"",%progbits
#endif
