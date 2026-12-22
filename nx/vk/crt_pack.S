/* h2nx: the CRT styles' pack (scripts/crt_bake.py), linked in whole for
 * crt_chain.c. The build bakes crt.pack into its vkr_gen folder and passes
 * that folder to the assembler (-Wa,-I). */
    .section .rodata
    .balign 16
    .global crt_pack_start
crt_pack_start:
    .incbin "crt.pack"
    .global crt_pack_end
crt_pack_end:
    .byte 0
#if defined(__linux__) && defined(__ELF__)
    .section .note.GNU-stack,"",%progbits
#endif
