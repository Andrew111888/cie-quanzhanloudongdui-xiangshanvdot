#if GEMV_M != 1 && GEMV_M != 4 && GEMV_M != 8
#error GEMV_M must be 1, 4 or 8
#endif

    .section .rodata
    .p2align 4
dup_index:
    .byte 0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7
nibble_shift:
    .byte 4,0,4,0,4,0,4,0,4,0,4,0,4,0,4,0
weight_mask:
    .half 0x00ff

    .text
    .altmacro

    .macro clear reg
    vmv.v.i v\reg,0
    .endm

    .macro finish reg,partials
    vmv.x.s t0,v\reg
    .if \partials
    srli t2,t0,32
    addw t0,t0,t2
    .endif
    sw t0,0(a3)
    sw zero,4(a3)
    sd zero,8(a3)
    addi a3,a3,16
    .endm

    .macro start_cycles
    fence rw,rw
    rdcycle t5
    .endm

    .macro end_cycles
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .endm

    .macro mask_weights
    vsetivli zero,16,e8,m1,ta,ma
    la t0,weight_mask
    vlm.v v0,(t0)
    .endm

    .macro int4_row dest,weight
    vle8.v v\weight,(t1),v0.t
    # vdot4.acc vd, v1, vs2 (vm=1, funct6=4, custom-0).
    .word 0x1200000b | (\weight << 20) | (1 << 15) | (\dest << 7)
    .endm

    # a0 activation, a1 packed weights, a2 K (positive multiple of 16),
    # a3 output (16 bytes per row), a4 weight row stride in bytes.
    .p2align 6
    .globl gemv_int4
    .type gemv_int4,@function
gemv_int4:
    start_cycles
    mask_weights
    .set row,0
    .rept GEMV_M
    clear %(16 + row)
    .set row,row + 1
    .endr
    srli a2,a2,4
1:
    vle8.v v1,(a0)
    mv t1,a1
    .set row,0
    .rept GEMV_M
    int4_row %(16 + row),%(2 + row)
    .set row,row + 1
    .if row < GEMV_M
    add t1,t1,a4
    .endif
    .endr
    addi a0,a0,16
    addi a1,a1,8
    addi a2,a2,-1
    bnez a2,1b
    vsetivli zero,2,e64,m1,ta,ma
    .set row,0
    .rept GEMV_M
    finish %(16 + row),1
    .set row,row + 1
    .endr
    end_cycles
    .size gemv_int4,.-gemv_int4

    .macro rvv_row acc,packed
    .if \packed
    vle8.v v2,(t1),v0.t
    # Duplicate each packed byte, move each desired nibble to the sign bit,
    # then sign-extend both lanes with one arithmetic shift.
    vrgather.vv v3,v2,v4
    vsll.vv v3,v3,v5
    vsra.vi v3,v3,4
    vwmacc.vv v\acc,v1,v3
    .else
    vle8.v v3,(t1)
    vwmacc.vv v\acc,v1,v3
    .endif
    .endm

    .macro reduce dest,acc
    vwredsum.vs v\dest,v\acc,v\dest
    .endm

    .macro rvv_kernel name,packed
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    start_cycles
    .if \packed
    mask_weights
    la t0,dup_index
    vle8.v v4,(t0)
    la t0,nibble_shift
    vle8.v v5,(t0)
    .else
    vsetivli zero,16,e8,m1,ta,ma
    .endif
    .set row,0
    .rept GEMV_M
    clear %(8 + row)
    .set row,row + 1
    .endr
    srli a2,a2,4
2:
    # Each widened lane receives at most 16 products. Even (-128)*(-8)
    # accumulated 16 times fits in int16. The row totals are int32.
    li t3,16
    bgeu a2,t3,3f
    mv t3,a2
3:
    sub a2,a2,t3
    vsetivli zero,16,e16,m2,ta,ma
    .set row,0
    .rept GEMV_M
    clear %(16 + 2 * row)
    .set row,row + 1
    .endr
    vsetivli zero,16,e8,m1,ta,ma
4:
    vle8.v v1,(a0)
    mv t1,a1
    .set row,0
    .rept GEMV_M
    rvv_row %(16 + 2 * row),\packed
    .set row,row + 1
    .if row < GEMV_M
    add t1,t1,a4
    .endif
    .endr
    addi a0,a0,16
    .if \packed
    addi a1,a1,8
    .else
    addi a1,a1,16
    .endif
    addi t3,t3,-1
    bnez t3,4b
    vsetivli zero,16,e16,m2,ta,ma
    .set row,0
    .rept GEMV_M
    reduce %(8 + row),%(16 + 2 * row)
    .set row,row + 1
    .endr
    bnez a2,2b
    vsetivli zero,4,e32,m1,ta,ma
    .set row,0
    .rept GEMV_M
    finish %(8 + row),0
    .set row,row + 1
    .endr
    end_cycles
    .size \name,.-\name
    .endm

    rvv_kernel gemv_rvv_int4,1
    rvv_kernel gemv_rvv_unpacked,0
