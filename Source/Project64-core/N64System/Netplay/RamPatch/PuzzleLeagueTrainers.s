# Puzzle League trainer-select extension. Lives in RAM only, inside the
# block of libultra debug strings that the retail game never prints.
        .set    noat
        .set    reorder
        .text
        .globl  _start
_start:
# ---- data -------------------------------------------------------------
eff:    .half   0, 1            # trainer each player really plays (0..16)
tbl:    .half   0, 1            # trainer whose pick-screen tables are shown
flag:   .byte   0, 0, 0, 0      # 1 = player switched to the hidden trainer
orig:   .word   0, 0, 0, 0      # {glyph pointer, length} of the two stock names
own16:  .word   0               # not 0: stubW put this 2P match on stage 16 (see there)
        .word   4
altg:   .half   0x1807, 0x1801, 0x1812, 0x1819, 0, 0          # GARY, all capitals
        .word   6
altm:   .half   0x180D, 0x1C05, 0x1C17, 0x1C14, 0x1C17, 0x1C0F, 0, 0   # Mewtwo

# ---- stub A: runs for each player every tick of the trainer screen ------
# in: a0 screen, a1 player, a2 actions (all passed on to the stock handler)
        .globl  stubA
stubA:
        addiu   $sp, $sp, -0x28
        sw      $ra, 0x24($sp)
        sw      $a0, 0x18($sp)
        sw      $a1, 0x1c($sp)
        sw      $a2, 0x20($sp)
        sw      $s0, 0x10($sp)
        sw      $s1, 0x14($sp)
        move    $s0, $a1
        sltiu   $t0, $s0, 2
        beqz    $t0, a_done
        jal     hidden_for              # v0 = cursor, v1 = hidden id or -1
        move    $s1, $v1
        la      $t4, flag
        addu    $t4, $t4, $s0
        bgez    $s1, a_can
        sb      $zero, 0($t4)
        b       a_set
a_can:
        lui     $t5, %hi(STATE)
        lh      $t6, %lo(STATE)($t5)
        li      $t7, 2
        bne     $t6, $t7, a_set
        lh      $t6, %lo(STATE+2)($t5)
        bne     $t6, $t7, a_set
        sll     $t0, $s0, 1
        lui     $t5, %hi(CONF)
        addu    $t5, $t5, $t0
        lh      $t6, %lo(CONF)($t5)
        bnez    $t6, a_set
        sll     $t1, $s0, 4
        lui     $t5, %hi(PAD)
        addu    $t5, $t5, $t1
        lhu     $t6, %lo(PAD+4)($t5)    # buttons pressed this tick
        andi    $t6, $t6, 0x2000        # Z
        beqz    $t6, a_set
        lhu     $t6, %lo(PAD+6)($t5)    # buttons held
        andi    $t6, $t6, 0x0030        # L or R held: leave it to the game
        bnez    $t6, a_set
        lbu     $t6, 0($t4)
        xori    $t6, $t6, 1
        sb      $t6, 0($t4)
        lui     $t5, %hi(LASTNAME)
        addu    $t5, $t5, $t0
        li      $t7, -1
        sh      $t7, %lo(LASTNAME)($t5) # redraw the name
        move    $a0, $s1
        bnez    $t6, 1f
        move    $a0, $v0
1:      li      $a1, 1
        beqz    $s0, 2f
        li      $a1, 2
2:      jal     VOICE
a_set:
        jal     hidden_for
        la      $t4, flag
        addu    $t4, $t4, $s0
        lbu     $t6, 0($t4)
        move    $t7, $v0                # eff
        move    $t8, $v0                # tbl
        beqz    $t6, 3f
        bltz    $v1, 3f
        move    $t7, $v1
        li      $t8, 15
        li      $t9, 16
        bne     $v1, $t9, 3f
        li      $t8, 0
3:      sll     $t0, $s0, 1
        la      $t4, eff
        addu    $t4, $t4, $t0
        sh      $t7, 0($t4)
        sh      $t8, 4($t4)
a_done:
        lw      $ra, 0x24($sp)
        lw      $a0, 0x18($sp)
        lw      $a1, 0x1c($sp)
        lw      $a2, 0x20($sp)
        lw      $s0, 0x10($sp)
        lw      $s1, 0x14($sp)
        addiu   $sp, $sp, 0x28
        j       TRINPUT

# v0 = cursor of player s0, v1 = hidden trainer for that cursor (-1: none)
hidden_for:
        sll     $t0, $s0, 1
        lui     $t1, %hi(CURSOR)
        addu    $t1, $t1, $t0
        lh      $v0, %lo(CURSOR)($t1)
        li      $v1, 15
        li      $t2, 1
        beq     $v0, $t2, 4f
        li      $v1, 16
        li      $t2, 4
        beq     $v0, $t2, 4f
        li      $v1, -1
4:      jr      $ra

# ---- stub B: the name under a trainer is about to be shown --------------
# in: a0 screen, a1 text tag (0x384 + trainer); t9 = player
        .globl  stubB0, stubB1, stubC0, stubC1
stubB1: li      $t9, 1
        b       b_common
stubB0: li      $t9, 0
b_common:
        li      $t1, 0
        la      $t7, altg
        addiu   $t0, $a1, -0x385
        beqz    $t0, 5f
        li      $t1, 1
        la      $t7, altm
        addiu   $t0, $a1, -0x388
        bnez    $t0, b_out
5:      bltz    $a0, b_out
        lui     $t2, %hi(GNSCREEN)
        lw      $t3, %lo(GNSCREEN)($t2)
        slt     $t3, $a0, $t3
        beqz    $t3, b_out
        lw      $t2, %lo(GASCREEN)($t2)
        sll     $t3, $a0, 3
        subu    $t3, $t3, $a0
        sll     $t3, $t3, 3
        addu    $t2, $t2, $t3
        lw      $t4, 0x0c($t2)
        lw      $t5, 0x1c($t2)
6:      blez    $t4, b_out
        lw      $t6, 0($t5)
        beq     $t6, $a1, 7f
        addiu   $t5, $t5, 0x6c
        addiu   $t4, $t4, -1
        b       6b
7:      lw      $t8, 0x50($t5)
        la      $t6, orig
        sll     $t3, $t1, 3
        addu    $t6, $t6, $t3
        beq     $t8, $t7, 8f
        sw      $t8, 0($t6)
        lw      $t3, 0x20($t5)
        sw      $t3, 4($t6)
8:      la      $t3, flag
        addu    $t3, $t3, $t9
        lbu     $t3, 0($t3)
        beqz    $t3, 9f
        lui     $t3, %hi(MENUTYPE)      # not on the profile viewer
        lw      $t3, %lo(MENUTYPE)($t3)
        li      $t4, 0x2b
        beq     $t3, $t4, 9f
        lw      $t3, 0x20($t5)          # never longer than the stock name
        lw      $t4, -4($t7)
        slt     $t3, $t3, $t4
        bnez    $t3, b_out
        sw      $t7, 0x50($t5)
        sw      $t4, 0x20($t5)
        b       b_out
9:      lw      $t3, 0($t6)
        beqz    $t3, b_out
        sw      $t3, 0x50($t5)
        lw      $t3, 4($t6)
        sw      $t3, 0x20($t5)
b_out:  j       SHOWTEXT

# ---- stub C: the name's colour is about to be set ------------------------
# in: a1 text tag, a3 colour
stubC1: li      $t9, 1
        b       c_common
stubC0: li      $t9, 0
c_common:
        addiu   $t0, $a1, -0x385
        beqz    $t0, 1f
        addiu   $t0, $a1, -0x388
        bnez    $t0, c_out
1:      la      $t3, flag
        addu    $t3, $t3, $t9
        lbu     $t3, 0($t3)
        beqz    $t3, c_out
        lui     $t3, %hi(MENUTYPE)
        lw      $t3, %lo(MENUTYPE)($t3)
        li      $t4, 0x2b
        beq     $t3, $t4, c_out
        li      $a3, 0xFFD700FF
c_out:  j       SETCOLOR

# ---- stub W: a 2P match is being set up ----------------------------------
# Replaces the load of P1's cursor: v1 = trainer P1 plays. With trainer 16
# on either side the match goes to stage 16, the one the game itself uses
# for that trainer (his backdrop and music). own16 keeps the stage the menu
# had picked, plus 1.
        .globl  stubW, stubN, stubS
stubW:  lui     $at, %hi(eff)
        lh      $v1, %lo(eff)($at)
        lh      $v0, %lo(eff+2)($at)
        li      $at, 16
        beq     $v1, $at, 1f
        beq     $v0, $at, 1f
        li      $v0, 0
        b       2f
1:      lui     $v0, %hi(GWORLD)
        lw      $v0, %lo(GWORLD)($v0)
        beq     $v0, $at, 3f            # a rematch: own16 is already right
        addiu   $v0, $v0, 1
        lui     $at, %hi(own16)
        sw      $v0, %lo(own16)($at)
        li      $v0, 16
        lui     $at, %hi(GWORLD)
        sw      $v0, %lo(GWORLD)($at)
        b       3f
2:      lui     $at, %hi(own16)
        sw      $v0, %lo(own16)($at)
3:      jr      $ra

# ---- stub N: the game's own stage-16 match is being set up ---------------
stubN:  lui     $at, %hi(own16)
        sw      $zero, %lo(own16)($at)
        j       NATIVE16

# ---- stub S: v0 = the stage, for code that treats stage 16 as the game's
# own special match (no best of three, fixed rematch, no menu backdrop).
# A match that stubW put there is an ordinary 2P match, so this answers
# with the stage the menu had picked.
stubS:  lui     $at, %hi(own16)
        lw      $v0, %lo(own16)($at)
        beqz    $v0, 8f
        lui     $at, %hi(GSELECT)
        lw      $at, %lo(GSELECT)($at)
        addiu   $at, $at, -0xA0         # the three 2P modes
        beqz    $at, 9f
        addiu   $at, $at, -0x14
        beqz    $at, 9f
        addiu   $at, $at, -0x14
        beqz    $at, 9f
8:      lui     $at, %hi(GWORLD)
        lw      $v0, %lo(GWORLD)($at)
        jr      $ra
9:      addiu   $v0, $v0, -1
        jr      $ra

# ---- stub V: winner screen, which trainer won -----------------------------
# Finishes the game's "stage / 100" (v1 and v0 hold the two halves) into s0.
# That screen numbers its 16 pictures differently: 15 is trainer 16, and
# trainer 15 has none of his own, so he gets the one of trainer 1.
        .globl  stubV
        .set    noreorder
stubV:  subu    $s0, $v1, $v0
        addiu   $v0, $s0, -15
        bnez    $v0, 1f
        addiu   $v0, $v0, -1
        jr      $ra
        li      $s0, 1
1:      bnez    $v0, 2f
        nop
        li      $s0, 15
2:      jr      $ra
        nop
        .set    reorder
        .globl  _end
_end:

# ---- stub F: the stage backdrop is about to be set up ---------------------
# Lives in a second block: two of the game's own error strings, which only
# ever go to osSyncPrintf (a no-op in the retail game).
# in: a0 = the backdrop (uObjBg). The stage-16 picture has that trainer on
# the right; when stubW put the match there and player 1 is trainer 16,
# show it mirrored so he is on player 1's side.
        .section .flip, "ax"
        .globl  stubF
stubF:  lui     $t0, %hi(own16)
        lw      $t0, %lo(own16)($t0)
        beqz    $t0, 1f
        lui     $t0, %hi(eff)
        lh      $t0, %lo(eff)($t0)
        addiu   $t0, $t0, -16
        bnez    $t0, 1f
        li      $t0, 1                  # G_BG_FLAG_FLIPS
        sh      $t0, 0x18($a0)          # imageFlip
1:      j       BGINIT
        .globl  _flipend
_flipend:

