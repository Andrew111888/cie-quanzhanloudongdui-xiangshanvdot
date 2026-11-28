    .text
    .macro accumulate opcode,vd
    .word \opcode | (9 << 20) | (8 << 15) | (\vd << 7)
    .endm

    .macro wakeup_chain name,opcode,width,chains
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    fence rw,rw
    rdcycle t5
    vsetivli zero,16,e8,m1,ta,ma
    vle8.v v8,(a0)
    vle8.v v9,(a1)
    vmv.v.i v16,1
    .if \chains == 4
    vmv.v.i v17,2
    vmv.v.i v18,3
    vmv.v.i v19,4
    .endif
    vsetivli zero,\width,e8,m1,tu,mu
1:
    .rept (16 / \chains)
    accumulate \opcode,16
    .if \chains == 4
    accumulate \opcode,17
    accumulate \opcode,18
    accumulate \opcode,19
    .endif
    .endr
    addi a3,a3,-1
    bnez a3,1b
    vs1r.v v16,(a2)
    .if \chains == 4
    addi a2,a2,16
    vs1r.v v17,(a2)
    addi a2,a2,16
    vs1r.v v18,(a2)
    addi a2,a2,16
    vs1r.v v19,(a2)
    .endif
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .size \name,.-\name
    .endm

    wakeup_chain wakeup_acc8_one,0x0600000b,8,1
    wakeup_chain wakeup_acc8_four,0x0600000b,8,4
    wakeup_chain wakeup_acc16_one,0x0e00000b,16,1
    wakeup_chain wakeup_acc16_four,0x0e00000b,16,4
