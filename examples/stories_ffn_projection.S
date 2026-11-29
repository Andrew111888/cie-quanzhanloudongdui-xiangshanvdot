    .text
    .altmacro

    # a0 activation, a1 packed INT4 weights, a2 FP32 weight scales,
    # a3 output, a4 active rows (1..8), a5 K, a6 padded row stride,
    # a7 optional output of 8 signed sums per group, fa0 activation scale.
    # VLEN=128. A group is allocated for 32 activations and 8 padded rows.
    # Each row occupies 16 packed bytes, with 8 bytes per 16-term half.
    .macro begin_tile name,accumulator
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    vsetvli zero,a4,e32,m2,ta,ma
    vmv.v.i v\accumulator,0
    .endm

    .macro accumulate_scaled sums,pairs,scales,accumulator
    vsetvli zero,a4,e32,m2,ta,ma
    # Each sum is in the low word of one 64-bit pair. Narrowing reads those
    # low words directly into consecutive lanes, including the 1..7 row tail.
    vnsrl.wi v\sums,v\pairs,0
    beqz a7,1f
    vse32.v v\sums,(a7)
    addi a7,a7,32
1:
    vfcvt.f.x.v v\sums,v\sums
    vle32.v v\scales,(a2)
    vfmul.vf v\scales,v\scales,fa0
    vfmul.vv v\sums,v\sums,v\scales
    vfadd.vv v\accumulator,v\accumulator,v\sums
    slli t0,a6,4
    add a1,a1,t0
    slli t0,a6,2
    add a2,a2,t0
    addi a0,a0,32
    addi a5,a5,-32
    .endm

    .macro end_tile name,accumulator
    vse32.v v\accumulator,(a3)
    ret
    .size \name,.-\name
    .endm

    .macro dot4 vd,vs1,vs2
    .word 0x1200000b | (\vs2 << 20) | (\vs1 << 15) | (\vd << 7)
    .endm

    .macro dot4_init vd,vs1,vs2
    .word 0x1600000b | (\vs2 << 20) | (\vs1 << 15) | (\vd << 7)
    .endm

    .macro dot4_high vd,vs1,vs2
    .word 0x1a00000b | (\vs2 << 20) | (\vs1 << 15) | (\vd << 7)
    .endm

    .macro dot4_group vd,vs1,vs2
    .word 0x2200000b | (\vs2 << 20) | (\vs1 << 15) | (\vd << 7)
    .endm

    .macro zero_row reg
    vmv.v.i v\reg,0
    .endm

    .macro slide_row dest,src
    vslidedown.vi v\dest,v\src,8
    .endm

    begin_tile ffn_project_vdot4,12
.Ldot_group:
    vsetivli zero,16,e8,m1,ta,ma
    # The whole-register loads put one row in each register. Both
    # activation halves are allocated, including the zero-padded tail.
    vl2re8.v v8,(a0)
    vl8re8.v v0,(a1)
#ifdef W4A8_FULL_GROUP
    .set row,0
    .rept 8
    dot4_group %(16 + row),8,%row
    .set row,row + 1
    .endr
    # Each register already holds a full row sum. The integer activation
    # and weight tails are zero-padded to the complete 32-term group.
    vsetivli zero,16,e32,m4,ta,ma
    vnsrl.wi v8,v16,0
#else
#ifndef W4A8_FIRST_DOT
    .set row,0
    .rept 8
    zero_row %(16 + row)
    .set row,row + 1
    .endr
#endif
    .set row,0
    .rept 8
#ifdef W4A8_FIRST_DOT
    dot4_init %(16 + row),8,%row
#else
    dot4 %(16 + row),8,%row
#endif
    .set row,row + 1
    .endr
    li t3,16
    ble a5,t3,.Ldot_collect
#ifndef W4A8_HIGH_DOT
    .set row,0
    .rept 8
    slide_row %(24 + row),%row
    .set row,row + 1
    .endr
#endif
    .set row,0
    .rept 8
#ifdef W4A8_HIGH_DOT
    dot4_high %(16 + row),9,%row
#else
    dot4 %(16 + row),9,%(24 + row)
#endif
    .set row,row + 1
    .endr
.Ldot_collect:
    # v16..v23 contain [low,high,0,0] for each row. The two
    # narrowing shifts extract low/high from each 64-bit pair.
    vsetivli zero,16,e32,m4,ta,ma
    vnsrl.wi v4,v16,0
    li t0,32
    vnsrl.wx v8,v16,t0
    vadd.vv v8,v4,v8
#endif
    accumulate_scaled 4,8,8,12
    bgtz a5,.Ldot_group
    end_tile ffn_project_vdot4,12

    .macro rvv_row prod,weight
    vsll.vi v5,v\weight,4
    vsra.vi v5,v5,4
    vsra.vi v4,v\weight,4
    vwmul.vv v\prod,v2,v5
    vwmacc.vv v\prod,v3,v4
    .endm

    .macro reduce_row dest,prod
    vwredsum.vs v\dest,v\prod,v0
    .endm

    begin_tile ffn_project_rvv,6
.Lrvv_group:
    vsetivli zero,16,e8,m1,ta,ma
    vle16.v v4,(a0)
    vnsra.wi v2,v4,0
    vnsra.wi v3,v4,8
    vmv.v.i v0,0
    vl8re8.v v8,(a1)
    .set row,0
    .rept 8
    rvv_row %(16 + 2 * row),%(8 + row)
    .set row,row + 1
    .endr
    vsetivli zero,16,e16,m2,ta,ma
    .set row,0
    .rept 8
    reduce_row %(8 + row),%(16 + 2 * row)
    .set row,row + 1
    .endr
    vsetivli zero,16,e32,m4,ta,ma
    vnsrl.wi v20,v8,0
    accumulate_scaled 16,20,20,6
    bgtz a5,.Lrvv_group
    end_tile ffn_project_rvv,6
