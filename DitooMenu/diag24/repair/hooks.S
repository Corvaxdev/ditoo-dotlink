.section .text.hooks,"ax"
.global repair_dispatch_entry
repair_dispatch_entry:
    /* Reproduce displaced stock prologue; align stack before the C call. */
    smw.adm $r6, [$sp], $r9, 2
    addi $sp, $sp, -4
    move $r6, $r1
    move $r0, $r1
    jal repair_input
    addi $sp, $sp, 4
    beqz $r0, .Lreject
    move $r1, $r6
    j stock_dispatch_resume
.Lreject:
    lmw.bim $r6, [$sp], $r9, 2
    ret

.global repair_image_entry
repair_image_entry:
    /* Stock descriptor includes one byte beyond the image's actual extent. */
    lhi $r3, [$r6]
    addi $r3, $r3, -1
    j repair_image

.global repair_clear_entry
repair_clear_entry:
    /* r0 is zero at this join in the original disconnect cleanup. */
    shi $r0, [$r6 + 0x13c]
    shi $r0, [$r6 + 0x13e]
    lwi $r0, [$r6 + 0x16c]
    j stock_clear_resume

/* Linked at the original patch locations, extracted separately by packager. */
.section .patch.dispatch,"ax"
    j repair_dispatch_entry
.section .patch.pump,"ax"
    j repair_pump
.section .patch.image,"ax"
    jal repair_image_entry
.section .patch.clear,"ax"
    j repair_clear_entry

/* Keep game 15. Use the existing invalid-ID path for all other requests.
 * The switch hook is reached only after the current ID, keys and special
 * commands have been handled. Return before closing the current game. */
.section .patch.game_allowed,"ax"
    beqc $r6, 15, .+0x16
.section .patch.game_default,"ax"
    movi55 $r6, 15
.section .patch.game_switch,"ax"
    j .+0x10
.section .patch.hot_next,"ax"
    jal limited_gallery
.section .patch.hot_open,"ax"
    jal limited_gallery

/* Preserve the stock load for every row except the native menu (0x16).
 * $r3 is overwritten by sethi immediately on return. */
.section .patch.menu_priority,"ax"
    jal wake_priority_entry
.section .text.hooks,"ax"
.global wake_priority_entry
wake_priority_entry:
    lhi $r8, [$r1 + 2]
    movi $r3, 0x90
    bne $r0, $r3, .Lpriority_done
    smw.adm $r0, [$sp], $r5, 2
    addi $sp, $sp, -4
    jal wake_menu_priority
    move $r8, $r0
    addi $sp, $sp, 4
    lmw.bim $r0, [$sp], $r5, 2
.Lpriority_done:
    ret

/* Keep navigation in the original UI task. Only the root address changes. */
.section .patch.back,"ax"
    la $r0, dot_root
.section .patch.present,"ax"
    jal dot_present
.section .patch.root,"ax"
    la $r0, dot_root
/* Only the menu schedule's key callback pointer changes. */
.section .patch.volume,"a"
    .long dot_volume_key

/* Reserve and clear a 16-byte volatile mailbox after the 0x310-byte
 * persistent display cache. This is allocated once, before the UI starts. */
.section .patch.cache_size,"ax"
    movi $r0, 0x3320
.section .patch.cache_zero,"ax"
    movi $r2, 0x3320

/* Vendor HID input and output only. The updater uses a separate feature
 * report and never passes through these sites. */
.section .patch.usb_rx,"ax"
    jal debug_receive
.section .patch.usb_tx,"ax"
    jal debug_send
.section .patch.usb_task,"ax"
    jal debug_pump
.section .patch.usb_reply,"ax"
    j debug_reply

.section .text.hooks,"ax"
.global native_response
native_response:
    smw.adm $r6, [$sp], $r12, 2
    j native_response_resume

.global native_command
native_command:
    /* Same 24020 frame as 0x398c0. Input is a length-checked local
     * request. Use a private zeroed context, never a BLE session pointer. */
    smw.adm $r6, [$sp], $r9, 2
    addi $sp, $sp, -220
    move $r6, $r0
    move $r8, $r1
    addi $r0, $sp, 200
    movi $r1, 0
    movi $r2, 12
    jal native_memset
    movi $r0, 15
    sbi $r0, [$sp + 204]
    j native_dispatch

.section .patch.hf_ready,"ax"
    jal hf_ready
.section .patch.gain_mode,"ax"
    jal dot_volume_mode
.section .patch.gain_send,"ax"
    jal dot_send_gain
.section .patch.reconnect,"ax"
    jal dot_link_busy
.section .patch.mic,"ax"
    jal observe_mic
.section .patch.sco_rx,"ax"
    jal observe_rx
.section .patch.sco_tx_a,"ax"
    jal observe_tx
.section .patch.sco_tx_b,"ax"
    jal observe_tx
.section .patch.sco_tx_c,"ax"
    jal observe_tx

/* Empty offset table. No lab voice samples in public builds. */
.section .rodata.example,"a"
.balign 4
.global example
example:
.zero 24
