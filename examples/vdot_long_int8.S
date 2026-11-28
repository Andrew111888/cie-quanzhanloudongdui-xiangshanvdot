    .text

    .macro dot16 dest, lhs, rhs
    .word 0x0e00000b | (\rhs << 20) | (\lhs << 15) | (\dest << 7)
    .endm

    .macro dot_block dest, lhs, rhs
    vle8.v v\lhs,(a0)
    vle8.v v\rhs,(a1)
    dot16 \dest,\lhs,\rhs
    addi a0,a0,16
    addi a1,a1,16
    .endm

    # a0/a1: two signed byte streams, a2: length, a3: 16-byte output.
    # Store the sum modulo 2^32 and clear the other three words.
    .p2align 6
    .globl vdot16_dual_int8
    .type vdot16_dual_int8,@function
vdot16_dual_int8:
    fence rw,rw
    rdcycle t5
    vsetivli zero,16,e8,m1,ta,ma
    vmv.v.i v16,0
    vmv.v.i v17,0
    srli t0,a2,6
    andi a2,a2,63
    beqz t0,.Ldot_tail
.Ldot_loop:
    dot_block 16,0,4
    dot_block 17,1,5
    dot_block 16,2,6
    dot_block 17,3,7
    addi t0,t0,-1
    bnez t0,.Ldot_loop
.Ldot_tail:
    li t0,16
    bltu a2,t0,.Ldot_partial
    dot_block 16,0,4
    addi a2,a2,-16
    j .Ldot_tail
.Ldot_partial:
    beqz a2,.Ldot_sum
    # The short load keeps zeros in v0's tail. Only active bytes are read.
    vmv.v.i v0,0
    vsetvli zero,a2,e8,m1,tu,mu
    vle8.v v0,(a0)
    vle8.v v4,(a1)
    vsetivli zero,16,e8,m1,ta,ma
    dot16 16,0,4
.Ldot_sum:
    vsetivli zero,2,e32,m1,ta,ma
    vadd.vv v16,v16,v17
    vsetivli zero,2,e64,m1,ta,ma
    vmv.x.s t1,v16
    srli t2,t1,32
    addw t1,t1,t2
    sw t1,0(a3)
    sw zero,4(a3)
    sd zero,8(a3)
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .size vdot16_dual_int8,.-vdot16_dual_int8

    .macro widen_block lhs, rhs, product
    vle8.v v\lhs,(a0)
    vle8.v v\rhs,(a1)
    vwmul.vv v\product,v\lhs,v\rhs
    addi a0,a0,16
    addi a1,a1,16
    .endm

    .macro rvv_long name, accumulators
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    fence rw,rw
    rdcycle t5
    vsetivli zero,16,e32,m4,ta,ma
    vmv.v.i v16,0
    vmv.v.i v20,0
    .if \accumulators == 4
    vmv.v.i v24,0
    vmv.v.i v28,0
    .endif
    srli t0,a2,6
    andi a2,a2,63
    beqz t0,.Lrvv_tail\@
.Lrvv_loop\@:
    vsetivli zero,16,e8,m1,ta,ma
    widen_block 0,1,8
    widen_block 2,3,10
    widen_block 4,5,12
    widen_block 6,7,14
    vsetivli zero,16,e16,m2,ta,ma
    vwadd.wv v16,v16,v8
    vwadd.wv v20,v20,v10
    .if \accumulators == 4
    vwadd.wv v24,v24,v12
    vwadd.wv v28,v28,v14
    .else
    vwadd.wv v16,v16,v12
    vwadd.wv v20,v20,v14
    .endif
    addi t0,t0,-1
    bnez t0,.Lrvv_loop\@
.Lrvv_tail\@:
    beqz a2,.Lrvv_sum\@
.Lrvv_tail_loop\@:
    vsetvli a4,a2,e8,m1,ta,ma
    vle8.v v0,(a0)
    vle8.v v1,(a1)
    vwmul.vv v8,v0,v1
    # Preserve the lanes that already hold contributions from earlier steps.
    vsetvli zero,a4,e16,m2,tu,mu
    vwadd.wv v16,v16,v8
    add a0,a0,a4
    add a1,a1,a4
    sub a2,a2,a4
    bnez a2,.Lrvv_tail_loop\@
.Lrvv_sum\@:
    vsetivli zero,16,e32,m4,tu,mu
    vadd.vv v16,v16,v20
    .if \accumulators == 4
    vadd.vv v24,v24,v28
    vadd.vv v16,v16,v24
    .endif
    vmv.v.i v0,0
    vredsum.vs v0,v16,v0
    vs1r.v v0,(a3)
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .size \name,.-\name
    .endm

    rvv_long rvv_dual_int8,2
    rvv_long rvv_quad_int8,4
