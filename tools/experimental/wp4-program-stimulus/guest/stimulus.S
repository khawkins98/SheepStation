/* Ordinary CFM PowerPC leaf functions. The descriptor is not the code PC.
 * Volatile r5/r6 carry application nonce data for an independent instruction
 * trace. These functions never write MSR, exception state or kernel state. */
    .toc
    .csect .text[PR],5
    .align 2
    .globl wp4_benign[DS]
    .globl .wp4_benign
    .csect wp4_benign[DS]
wp4_benign:
    .long .wp4_benign, TOC[tc0], 0
    .csect .text[PR],5
.wp4_benign:
    mr 5,3
    mr 6,4
    li 7,0x6a17
    .long 0x60000000
    mr 3,7
    blr

    .globl wp4_illegal[DS]
    .globl .wp4_illegal
    .csect wp4_illegal[DS]
wp4_illegal:
    .long .wp4_illegal, TOC[tc0], 0
    .csect .text[PR],5
.wp4_illegal:
    mr 5,3
    mr 6,4
    li 7,0x6a17
    .long 0x00000000
    mr 3,7
    blr

    .globl wp4_privileged[DS]
    .globl .wp4_privileged
    .csect wp4_privileged[DS]
wp4_privileged:
    .long .wp4_privileged, TOC[tc0], 0
    .csect .text[PR],5
.wp4_privileged:
    mr 5,3
    mr 6,4
    li 7,0x6a17
    .long 0x7ce000a6
    mr 3,7
    blr
