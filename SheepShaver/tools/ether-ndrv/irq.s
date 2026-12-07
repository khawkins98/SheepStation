# File offsets in the pinned full PEF. The runtime keeps its original CFM TOC.
# New state occupies zero-filled storage beyond the original data section.
.set id,0x640
.set ist,0x650
.set prop_size,0x690
.set get_irq,0x694
.set install_irq,0x698
.set old_ref,0x69c
.set old_handler,0x6a0
.set enable,0x6a4
.set disable,0x6a8
.set isr_tv,0x6ac
.set installed,0x6b4
.set was_enabled,0x6b8
.set dispatch,0x6bc
.macro begin
 mflr 0
 stw 0,8(1)
 stwu 1,-128(1)
 stw 2,64(1)
.endm
.macro end
 lwz 0,136(1)
 addi 1,1,128
 mtlr 0
 blr
.endm
.macro calltv
 lwz 0,0(12)
 lwz 2,4(12)
 mtctr 0
 bctrl
 lwz 2,64(1)
.endm
.macro member
 lwz 3,ist(2)
 lwz 4,ist+4(2)
 lwz 5,old_ref(2)
.endm
.text
.org 0x240
 b .Linit
.org 0x290
 b .Lterm
.org 0x700
 b .Lcapture
.Lresume:
.org 0x26f0
.Lfind:
.org 10960
.Lcapture:
 stw 3,id(2)
 mflr 0
 b .Lresume
.Lhost:
 .long 0x18001bc2  # FN=1, trial PCI selector 47
.Linit:
 begin
 stw 29,104(1)
 lwz 0,installed(2)
 cmpwi 0,0
 bne .Lfail
 cmpwi 3,0
 beq .Lfail
 stw 3,dispatch(2)
 lwz 0,0xc8(2)
 cmpwi 0,0
 beq .Lfail
 lwz 0,0xc4(2)
 cmpwi 0,0
 beq .Lfail
 cmpwi 31,1
 bne .Lfail
 bl .Lnames_end
.Lnames:
.Lnr: .byte 15; .ascii "NameRegistryLib"
.Lds: .byte 17; .ascii "DriverServicesLib"
.Lprop: .byte 19; .ascii "RegistryPropertyGet"
.Lget: .byte 21; .ascii "GetInterruptFunctions"
.Linstall: .byte 25; .ascii "InstallInterruptFunctions"
.Lkey: .asciz "driver-ist"
.balign 4
.Lnames_end:
 mflr 29
 addi 3,29,.Lds-.Lnames
 addi 4,29,.Lget-.Lnames
 bl .Lfind
 stw 3,get_irq(2)
 cmpwi 3,0
 beq .Lfail
 addi 3,29,.Lds-.Lnames
 addi 4,29,.Linstall-.Lnames
 bl .Lfind
 stw 3,install_irq(2)
 cmpwi 3,0
 beq .Lfail
 addi 3,29,.Lnr-.Lnames
 addi 4,29,.Lprop-.Lnames
 bl .Lfind
 mr 12,3
 cmpwi 3,0
 beq .Lfail
 li 0,64
 stw 0,prop_size(2)
 lwz 3,id(2)
 cmpwi 3,0
 beq .Lfail
 addi 4,29,.Lkey-.Lnames
 addi 5,2,ist
 addi 6,2,prop_size
 calltv
 stw 3,88(1)
 mr 4,3
 lwz 5,ist(2)
 lwz 6,ist+4(2)
 li 3,1
 bl .Lhost
 lwz 3,88(1)
 cmpwi 3,0
 bne .Lfail
 lwz 0,prop_size(2)
 cmplwi 0,8
 blt .Lfail
 member
 addi 5,2,old_ref
 addi 6,2,old_handler
 addi 7,2,enable
 addi 8,2,disable
 lwz 12,get_irq(2)
 calltv
 cmpwi 3,0
 bne .Lfail
 lwz 12,disable(2)
 cmpwi 12,0
 beq .Lfail
 lwz 0,enable(2)
 cmpwi 0,0
 beq .Lfail
 member
 calltv
 stw 3,was_enabled(2)
 addi 0,29,.Lisr-.Lnames
 stw 0,isr_tv(2)
 stw 2,isr_tv+4(2)
 member
 addi 6,2,isr_tv
 lwz 7,enable(2)
 lwz 8,disable(2)
 lwz 12,install_irq(2)
 calltv
 cmpwi 3,0
 bne .Lrestore_enable
 li 0,1
 stw 0,installed(2)
 member
 lwz 12,enable(2)
 calltv
 lwz 3,dispatch(2)
 lwz 4,0xc8(2)
 lwz 5,0xc4(2)
 mr 6,31
 bl .Lnative_init
 cmpwi 3,0
 bne .Lready
 # Native init refused after installation. Restore the original guest tuple.
 bl .Lterm
 b .Lfail
.Lready:
 li 3,5
 bl .Lhost
 li 3,1
 b .Lout
.Lrestore_enable:
 lwz 0,was_enabled(2)
 cmpwi 0,0
 beq .Lfail
 member
 lwz 12,enable(2)
 calltv
.Lfail:
 li 3,0
.Lout:
 lwz 29,104(1)
 end
.Lnative_init: .long 0x18001242
.Lisr:
 begin
 stw 3,80(1)
 stw 4,84(1)
 stw 6,88(1)
 # Align the private scratch buffer to a page so a VM translation can
 # always admit an entire Ethernet frame in one span.
 addi 4,2,0x1800
 rlwinm 4,4,0,0,19
 stw 4,92(1)
 li 3,2
 bl .Lhost
 cmpwi 3,0
 beq .Lother
 stw 3,96(1)
 lwz 12,0xc8(2)
 calltv
 lwz 3,92(1)
 lwz 4,96(1)
 lwz 12,dispatch(2)
 calltv
 lwz 12,0xc4(2)
 calltv
 li 3,3
 bl .Lhost
 li 3,0
 b .Ldone
.Lother:
 lwz 12,old_handler(2)
 cmpwi 12,0
 beq .Lunhandled
 lwz 3,80(1)
 lwz 4,84(1)
 lwz 5,old_ref(2)
 lwz 6,88(1)
 calltv
 b .Ldone
.Lunhandled: li 3,-1
.Ldone: end
.Lterm:
 begin
 lwz 0,installed(2)
 cmpwi 0,0
 beq .Lterm_native
 member
 lwz 12,disable(2)
 calltv
 li 3,4
 bl .Lhost
 member
 lwz 6,old_handler(2)
 lwz 7,enable(2)
 lwz 8,disable(2)
 lwz 12,install_irq(2)
 calltv
 cmpwi 3,0
 bne .Lterm_native
 li 0,0
 stw 0,installed(2)
 lwz 0,was_enabled(2)
 cmpwi 0,0
 beq .Lterm_native
 member
 lwz 12,enable(2)
 calltv
.Lterm_native:
 bl .Lnative_term
 end
.Lnative_term: .long 0x18001282
.balign 16
