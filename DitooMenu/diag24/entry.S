.section .text.entry,"ax"
.global diagnostic_entry
diagnostic_entry:
    lwi $r0, [$r8 + 0x164]
    move $r1, $r7
    lhi $r2, [$r6 + 2]
    /* Dispatcher length still includes the two transport checksum bytes. */
    addi $r2, $r2, -2
    jal diagnostic
    j stock_dispatch_end
