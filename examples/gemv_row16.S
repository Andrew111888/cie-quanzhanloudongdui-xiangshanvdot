#if GEMV_M < 1 || GEMV_M > 8
#error Row tile must have one to eight outputs
#endif

    .section .text.gemv_row16,"ax",@progbits
    .altmacro

    .macro zero_row reg
    vmv.v.i v\reg, 0
    .endm

    .macro row_dot dest, weight, input
    .word 0x0e00000b | (\weight << 20) | (\input << 15) | (\dest << 7)
    .endm

    .macro load_row reg
    vle8.v v\reg, (t1)
    .endm

    .macro row_block input, first, acc
    vle8.v v\input, (a0)
    mv t1, a1
    .set row, 0
    .rept GEMV_M
    load_row %(\first + row)
    row_dot %(\acc + row), %(\first + row), \input
    .set row, row + 1
    .if row < GEMV_M
    add t1, t1, a4
    .endif
    .endr
    addi a0, a0, 16
    addi a1, a1, 16
    .endm

    # Merge two modular partial sums. Preserve the full 16-byte result layout.
    .macro finish_row reg
    vmv.x.s t1, v\reg
    srli t2, t1, 32
    addw t1, t1, t2
    sw t1, 0(a3)
    sw zero, 4(a3)
    sd zero, 8(a3)
    addi a3, a3, 16
    .endm

    # At VL=16 clear the scratch vector, then load exactly the remaining bytes.
    # Tail-undisturbed retains zeros across the short load.
    .macro tail_load reg, ptr
    vsetivli zero,16,e8,m1,tu,mu
    vmv.v.i v\reg,0
    vsetvli zero,t4,e8,m1,tu,mu
    vle8.v v\reg,(\ptr)
    .endm

    .macro row_kernel name, strided, split
    .p2align 6
    .globl \name
    .type \name,@function
\name:
    li a4,512
    .globl \strided
    .type \strided,@function
\strided:
    fence rw,rw
    rdcycle t5
    vsetivli zero,16,e8,m1,ta,ma
    .set row,0
    .rept GEMV_M
    zero_row %(16 + row)
    .set row,row + 1
    .endr
    .if \split
    zero_row 17
    .endif
    andi t4,a2,31
    srli a2,a2,5
    beqz a2,2f
1:
    row_block 0,2,16
    .if \split
    row_block 1,24,17
    .else
    row_block 1,24,16
    .endif
    addi a2,a2,-1
    bnez a2,1b
2:
    beqz t4,4f
    li t3,16
    bltu t4,t3,3f
    row_block 0,2,16
    addi t4,t4,-16
    beqz t4,4f
3:
    tail_load 0,a0
    mv t1,a1
    .set row,0
    .rept GEMV_M
    tail_load 2,t1
    vsetivli zero,16,e8,m1,tu,mu
    row_dot %(16 + row),2,0
    add t1,t1,a4
    .set row,row + 1
    .endr
4:
    .if \split
    vsetivli zero,2,e32,m1,ta,ma
    vadd.vv v16,v16,v17
    .endif
    vsetivli zero,2,e64,m1,ta,ma
    .set row,0
    .rept GEMV_M
    finish_row %(16 + row)
    .set row,row + 1
    .endr
    fence rw,rw
    rdcycle a0
    sub a0,a0,t5
    ret
    .size \name,.-\name
    .size \strided,.-\strided
    .endm

    row_kernel gemv_row16,gemv_row16_strided,0
#if GEMV_M == 1
    row_kernel gemv_row16_split,gemv_row16_split_strided,1
#endif
