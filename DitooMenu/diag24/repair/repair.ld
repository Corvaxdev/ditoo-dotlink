ENTRY(diagnostic_entry)
stock_present = 0x752bc;
native_rx = 0x2b208;
native_tx = 0x8ae0e;
native_dispatch = 0x39984;
native_response_resume = 0x38efc;
native_pump = 0x4a480;
native_event = 0x4a3b0;
native_menu_key = 0x54560;
stock_menu_button = 0x38e34;
stock_post_button = 0x77a80;
native_ticks = 0x77bec;
native_memset = 0x155388;
memset = 0x155388;
memcpy = 0x1552ac;
stock_reply = 0x39014;
stock_dispatch_end = 0x3b2b6;
stock_dispatch_resume = 0x398c4;
stock_clear_resume = 0x39130;
stock_build_reply = 0x392b4;
stock_send = 0x77700;
stock_drop_reply = 0x39084;
stock_free_debug = 0x77b10;
native_cpu_hz = 0x120d8;
native_sys_hz = 0x12144;
stock_meter = 0x71cdc;
stock_gallery = 0x49284;
stock_sco_send = 0x1142ce;
stock_link_busy = 0x106348;
stock_send_gain = 0x114292;
SECTIONS {
 .patch.gain_send 0x135b0 : { *(.patch.gain_send) }
 .patch.sco_tx_a 0x13880 : { *(.patch.sco_tx_a) }
 .patch.sco_tx_b 0x138c8 : { *(.patch.sco_tx_b) }
 .patch.sco_tx_c 0x139f4 : { *(.patch.sco_tx_c) }
 .patch.hf_ready 0x14d0c : { *(.patch.hf_ready) }
 .patch.mic 0x22b80 : { *(.patch.mic) }
 .patch.gain_mode 0x23a18 : { *(.patch.gain_mode) }
 .patch.sco_rx 0x7d570 : { *(.patch.sco_rx) }
 .patch.usb_reply 0x38ef8 : { *(.patch.usb_reply) }
 .patch.clear 0x3912c : { *(.patch.clear) }
 .patch.pump 0x397d8 : { *(.patch.pump) }
 .patch.dispatch 0x398c0 : { *(.patch.dispatch) }
 .patch.menu_priority 0x3b7e2 : { *(.patch.menu_priority) }
 .patch.image 0x43156 : { *(.patch.image) }
 .patch.usb_task 0x475f0 : { *(.patch.usb_task) }
 .patch.game_allowed 0x5270a : { *(.patch.game_allowed) }
 .patch.game_default 0x5271e : { *(.patch.game_default) }
 .patch.game_switch 0x52a0c : { *(.patch.game_switch) }
 .patch.hot_next 0x52e16 : { *(.patch.hot_next) }
 .patch.hot_open 0x52ea8 : { *(.patch.hot_open) }
 .patch.back 0x544fc : { *(.patch.back) }
 .patch.present 0x5464c : { *(.patch.present) }
 .patch.reconnect 0x7e016 : { *(.patch.reconnect) }
 .patch.root 0x546a0 : { *(.patch.root) }
 .patch.cache_size 0x75178 : { *(.patch.cache_size) }
 .patch.cache_zero 0x751b2 : { *(.patch.cache_zero) }
 .patch.usb_rx 0x799c2 : { *(.patch.usb_rx) }
 .patch.usb_tx 0x799e0 : { *(.patch.usb_tx) }
 .patch.volume 0x15e750 : { *(.patch.volume) }
 .model 0x57440 : { *hooks.S.o(.rodata.example) }
 .usb 0x1c8300 : { *usb.c.o(.text.debug* .text.dot_volume* .text.dot_call_flow* .text.checksum* .text.run* .text.service* .text.event* .text.allowed* .rodata*) }
 .text 0x1c9000 : { *(.text.entry) *(.text*) *(.rodata*) }
 .data : { *(.data*) *(.sdata*) }
 .bss : { *(.bss*) *(.sbss*) *(COMMON) }
 /DISCARD/ : { *(.comment) *(.note*) }
}
ASSERT(SIZEOF(.data)==0 && SIZEOF(.bss)==0, "repair must have no RAM globals")
ASSERT(SIZEOF(.model)==24 && ADDR(.model)+SIZEOF(.model)<=0x5e660, "self-test overlaps Tank")
ASSERT(SIZEOF(.patch.clear)==4 && SIZEOF(.patch.pump)==4 && SIZEOF(.patch.dispatch)==4 && SIZEOF(.patch.image)==4, "patch width")
ASSERT(SIZEOF(.patch.root)==8 && SIZEOF(.patch.back)==8 && SIZEOF(.patch.present)==4, "menu patch width")
ASSERT(SIZEOF(.patch.cache_size)==4 && SIZEOF(.patch.cache_zero)==4, "mailbox patch width")
ASSERT(SIZEOF(.patch.volume)==4, "menu key callback width")
ASSERT(SIZEOF(.patch.menu_priority)==4, "menu priority callback width")
ASSERT(SIZEOF(.patch.gain_mode)==4 && SIZEOF(.patch.gain_send)==4, "HFP volume hooks")
ASSERT(SIZEOF(.patch.reconnect)==4, "reconnect guard width")
ASSERT(SIZEOF(.patch.usb_rx)==4 && SIZEOF(.patch.usb_tx)==4 && SIZEOF(.patch.usb_task)==4 && SIZEOF(.patch.usb_reply)==4, "USB call width")
ASSERT(SIZEOF(.usb)>0 && ADDR(.usb)+SIZEOF(.usb)<=0x1c9000, "USB must fit padding after stock")
ASSERT(. < 0x1d0000, "extension exceeds the six verified free sectors")
