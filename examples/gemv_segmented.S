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

    .macro mac_full_row acc
    vle8.v v4,(t1)
    vsll.vi v5,v4,4
    vsra.vi v5,v5,4
    vsra.vi v4,v4,4
    vwmul.vv v\acc,v2,v5
    vwmacc.vv v\acc,v3,v4
    .endm

    .macro reduce_full_row dest,acc
    vwredsum.vs v\dest,v\acc,v0
    .endm

    # Use the same 16-byte row load for the 32-term group.
    # Sum the signed even and odd products in each lane before widening reduction.
    .macro rvv_full_rows
    vsetivli zero,16,e8,m1,ta,ma
    vle16.v v4,(a0)
    vnsra.wi v2,v4,0
    vnsra.wi v3,v4,8
    mv t1,a1
    .set row,0
    .rept GEMV_M
    mac_full_row %(16 + 2 * row)
    .set row,row + 1
    .if row < GEMV_M
    add t1,t1,a4
    .endif
    .endr
    vsetivli zero,1,e32,m1,ta,ma
    vmv.s.x v0,zero
    vsetivli zero,16,e16,m2,ta,ma
    .set row,0
    .rept GEMV_M
    reduce_full_row %(8 + row),%(16 + 2 * row)
    .set row,row + 1
    .endr
    .endm

    # Data layout and timing boundaries match the corresponding gather kernel.
    .macro packed_kernel name,segmented,timed,full_group
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    .if \timed
    fence rw,rw
    rdcycle t5
    .endif
    .if \full_group
    li t3,32
    bne a2,t3,4f
    rvv_full_rows
    j 5f
4:
    .endif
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
5:
    vsetivli zero,4,e32,m1,ta,ma
    .set row,0
    .rept GEMV_M
    store_result %(8 + row)
    .set row,row + 1
    .endr
    .if \timed
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    .endif
    ret
    .size \name,.-\name
    .endm

#ifdef GEMV_FFN
    packed_kernel gemv_rvv_segmented_ffn,1,0,0
    packed_kernel gemv_rvv_unit_stride_ffn,0,0,FFN_VARIANT==3
#else
    packed_kernel gemv_rvv_segmented,1,1,0
    packed_kernel gemv_rvv_unit_stride,0,1,0
#endif
