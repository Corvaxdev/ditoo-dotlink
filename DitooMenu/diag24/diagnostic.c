/* Ditoo 24020, passive diagnostic extension. No arbitrary addresses or writes.
 * The only external call is the existing bounded Bluetooth reply routine.
 * All peripheral reads are fixed registers corroborated by SDK getters.
 */
typedef unsigned int u32;
typedef unsigned char u8;
extern void stock_reply(u32 context, u32 opcode, const void *data, u32 size);
#ifdef DIAG_HOST_TEST
extern u32 diag_read32(u32 address);
extern u8 diag_read8(u32 address);
static u32 get_gp(void) { return 0x2000d2f8U; }
#else
static u32 diag_read32(u32 address) { return *(volatile const u32 *)address; }
static u8 diag_read8(u32 address) { return *(volatile const u8 *)address; }
static u32 get_gp(void) { u32 gp; __asm__ volatile("move %0, $gp":"=r"(gp)); return gp; }
#endif
#define GP_EXPECTED 0x2000d2f8U
#define MAGIC 0x52343244U /* D24R */
#define CAPS 15U /* info, GPIO state, pin-mux raw, cached power */
#ifndef DIAG_BUILD_VALUE
#define DIAG_BUILD_VALUE 0x00010001U
#endif

/* D2BR is separate from the unchanged, read-only D24R service.
 * Its only input is transient link status and a test or call acknowledgment. */
extern void dot_exchange(u32 context, const u8 *data);
#if DIAG_BUILD_VALUE >= 0x10c00U
extern void wake_exchange(u32 context,const u8 *data);
#endif
void diagnostic(u32 context, const u8 *data, u32 length) {
#if DIAG_BUILD_VALUE >= 0x10c00U
    if(length==10 && data[0]==0x37 && data[1]=='D' && data[2]=='2' &&
       data[3]=='W' && data[4]=='K' && data[5]==1 && data[6]<=1){
        if(get_gp()==GP_EXPECTED)wake_exchange(context,data);
        return;
    }
#endif
    if (length==10 && data[0]==0x37 && data[1]=='D' && data[2]=='2' &&
        data[3]=='B' && data[4]=='R' && data[5]==1 && data[6]<=3 && data[7]<=3) {
        if (get_gp()==GP_EXPECTED) dot_exchange(context, data);
        return;
    }
    if (length!=8 || data[0]!=0x37 || data[1]!='D' || data[2]!='2' ||
        data[3]!='4' || data[4]!='R' || data[5]!=1 || data[7]!=0) return;
    u32 reply[32], count=6, gp=get_gp(), op=data[6];
    reply[0]=MAGIC; reply[1]=1; reply[2]=op; reply[3]=0;
    reply[4]=24020; reply[5]=CAPS;
    if (gp!=GP_EXPECTED) reply[3]=2;
    else if (op==0) {
        reply[6]=DIAG_BUILD_VALUE; /* separate from vendor version */
        reply[7]=diag_read32(0x40030000U)&0xffffU; /* Chip_Version */
        reply[8]=gp;
        reply[9]=diag_read32(gp-29220U); /* same load as xPortGetFreeHeapSize */
        reply[10]=0x1c8250U; /* original vendor code payload size */
        reply[11]=0xa488U; /* original bootloader used length */
        reply[12]=0; /* UID not acquired */
        reply[13]=0; /* flash chip identity not acquired */
        count=14;
    } else if (op==1) {
        /* IN, OUT, input/output enables, analog, pull-up/down for ports A/B.
         * No SET/CLR/TOGGLE or interrupt status registers are accessed. */
        static const u8 index[7]={0,1,5,6,7,8,9};
        for(u32 port=0;port<2;port++) for(u32 i=0;i<7;i++)
            reply[count++]=diag_read32(0x40010000U+4U*(index[i]+port*12U));
    } else if (op==2) {
        /* Multiplexer registers read by the SDK GPIO_Port[AB]ModeGet getters.
         * Return raw registers; do not assume that configured I2C means a
         * charger is connected, or that inactive pins are unused. */
        for(u32 offset=0xe8;offset<=0xfc;offset+=4)
            reply[count++]=diag_read32(0x40010000U+offset);
    } else if (op==3) {
        reply[6]=diag_read32(gp-37104U); /* native coarse battery level */
        reply[7]=diag_read8(gp-34529U);  /* cached external USB power */
        reply[8]=diag_read8(gp-34530U);  /* cached charge-status input */
        reply[9]=diag_read32(gp-34516U); /* filtered raw battery estimate */
        reply[10]=diag_read32(gp-37096U);/* previous raw estimate */
        reply[11]=diag_read8(gp-33535U); /* charge-switch software request */
        reply[12]=diag_read8(gp-33536U); /* temperature-related charge request */
        reply[13]=7; /* native level scale; raw estimates are not calibrated V */
        count=14;
    } else reply[3]=1;
    stock_reply(context,0x37,reply,count*4U);
}
