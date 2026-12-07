        .section .text.init,"ax"
        moveq #0,%d1
        move.w #143,%d1
1:      move.l #0xa5a5a5a5,(%a0)+
        dbra %d1,1b
        rts
        .section .text.item,"ax"
        move.l %a2,-(%sp)
        movea.l %a0,%a2
        move.w #0xa5a5,528(%a2)
        move.l #0xa5a5a5a5,532(%a2)
        move.l #0xa5a5a5a5,536(%a2)
        move.l #0xa5a5a5a5,540(%a2)
        move.l %d2,-(%sp)
        move.w %d3,-(%sp)
        lea 528(%a2),%a0
        move.l %a0,-(%sp)
        lea 532(%a2),%a0
        move.l %a0,-(%sp)
        lea 536(%a2),%a0
        move.l %a0,-(%sp)
        .word 0xa98d
        movea.l (%sp)+,%a2
        rts
        .section .text.size,"ax"
        .word 0xa025
        move.w 0x0220:w,%d1
        rts
        .section .text.text,"ax"
        lea 256(%a0),%a1
        move.w #63,%d1
2:      move.l #0xa5a5a5a5,(%a1)+
        dbra %d1,2b
        move.l %d2,-(%sp)
        lea 256(%a0),%a0
        move.l %a0,-(%sp)
        .word 0xa990
        rts
