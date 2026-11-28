#if GEMV_M != 1 && GEMV_M != 4 && GEMV_M != 8
#error GEMV_M must be 1, 4 or 8
#endif

    .text
    .altmacro

    .macro mac_even_odd even, odd
    vle8.v v4,(t1)
    vsll.vi v5,v4,4
    vsra.vi v5,v5,4
    vsra.vi v4,v4,4
    vwmacc.vv v\even,v2,v5
    vwmacc.vv v\odd,v3,v4
    .endm

    .macro clear_row reg
    vmv.v.i v\reg,0
    .endm

    .macro clear_acc even, odd
    vmv.v.i v\even,0
    vmv.v.i v\odd,0
    .endm

    .macro reduce_acc dest, even, odd
    vwredsum.vs v\dest,v\even,v\dest
    vwredsum.vs v\dest,v\odd,v\dest
    .endm

    .macro store_result reg
    vmv.x.s t0,v\reg
    sw t0,0(a3)
    sw zero,4(a3)
    sd zero,8(a3)
    addi a3,a3,16
    .endm

    # ABI, data layout and timing boundaries match gemv_rvv_int4.
    .macro packed_kernel name,segmented
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    fence rw,rw
    rdcycle t5
    vsetivli zero,8,e16,m1,ta,ma
    .set row,0
    .rept GEMV_M
    clear_row %(8 + row)
    .set row,row + 1
    .endr
    srli a2,a2,4
1:
    # At most 16 * 1024 per signed 16-bit lane before widening reduction.
    li t3,16
    bgeu a2,t3,2f
    mv t3,a2
2:
    sub a2,a2,t3
    vsetivli zero,8,e16,m1,ta,ma
    .set row,0
    .rept GEMV_M
    clear_acc %(16 + row),%(24 + row)
    .set row,row + 1
    .endr
    vsetivli zero,8,e8,mf2,ta,ma
3:
    .if \segmented
    vlseg2e8.v v2,(a0)
    .else
    # A single contiguous 16-byte load followed by two narrowing shifts.
    vle16.v v6,(a0)
    vnsra.wi v2,v6,0
    vnsra.wi v3,v6,8
    .endif
    mv t1,a1
    .set row,0
    .rept GEMV_M
    mac_even_odd %(16 + row),%(24 + row)
    .set row,row + 1
    .if row < GEMV_M
    add t1,t1,a4
    .endif
    .endr
    addi a0,a0,16
    addi a1,a1,8
    addi t3,t3,-1
    bnez t3,3b
    vsetivli zero,8,e16,m1,ta,ma
    .set row,0
    .rept GEMV_M
    reduce_acc %(8 + row),%(16 + row),%(24 + row)
    .set row,row + 1
    .endr
    bnez a2,1b
    vsetivli zero,4,e32,m1,ta,ma
    .set row,0
    .rept GEMV_M
    store_result %(8 + row)
    .set row,row + 1
    .endr
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .size \name,.-\name
    .endm

    packed_kernel gemv_rvv_segmented,1
    packed_kernel gemv_rvv_unit_stride,0
