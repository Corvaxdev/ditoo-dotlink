/* Narrow reliability repair for SHA-pinned stock 24020, NDS32 ABI2.
 * No flash, charger, GPIO or boot configuration changes. No new RAM globals.
 * Native context layout is asserted by offline instruction tests and image SHA.
 */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
#ifdef REPAIR_HOST_TEST
typedef unsigned long uptr;
extern void *repair_context(void);
#else
typedef unsigned int uptr;
static void *repair_context(void) {
    u32 gp; __asm__ volatile("move %0, $gp":"=r"(gp));
    if(gp!=0x2000d2f8U) return (void *)0;
    return *(void **)(gp-34060U);
}
#endif
static u32 rd32(const void *p,u32 o) { return *(const u32 *)((const u8 *)p+o); }
static u32 rd16(const void *p,u32 o) { return *(const u16 *)((const u8 *)p+o); }
static void wr32(void *p,u32 o,u32 v) { *(u32 *)((u8 *)p+o)=v; }
static void wr16(void *p,u32 o,u32 v) { *(u16 *)((u8 *)p+o)=(u16)v; }
static void *ptr(const void *p,u32 o) { return (void *)(uptr)rd32(p,o); }
static u32 le16(const u8 *p) { return (u32)p[0]|((u32)p[1]<<8); }

/* Validate the two 16x16 formats actually accepted by this stock decoder.
 * Color indices and the entire source are bounded. A zero palette count
 * means 256 colors; the old decoder calculated that palette offset wrongly.
 * dst==NULL is validation-only, before any display state changes occur.
 */
int repair_image(const u8 *src,u8 *dst,u32 width,u32 size) {
    if(!src || width!=16 || size<7 || src[0]!=0xaa) return 0;
    u32 declared=le16(src+1);
    if(declared<7 || declared>size) return 0;
    if(src[5]==13) {
        if(declared<775) return 0;
        if(dst) for(u32 i=0;i<768;i++) dst[i]=src[7+i];
        return 1;
    }
    if(src[5]!=0) return 0;
    u32 colors=src[6]?src[6]:256, bits=0;
    for(u32 v=colors-1;v;v>>=1) bits++;
    u32 indices=7+colors*3, required=indices+32*bits;
    if(required>declared) return 0;
    for(u32 pixel=0,bit=0;pixel<256;pixel++) {
        u32 index=0;
        for(u32 b=0;b<bits;b++,bit++) index|=((src[indices+bit/8]>>(bit%8))&1U)<<b;
        if(index>=colors) return 0;
        if(dst) for(u32 c=0;c<3;c++) dst[pixel*3+c]=src[7+index*3+c];
    }
    return 1;
}

int repair_input(const void *packet) {
    const u8 *ctx=repair_context();
    if(!ctx || !packet) return 0;
    u32 n=rd16(packet,2);
    const u8 *data=ptr(packet,8);
    if(!data || n<3 || n>4096) return 0;
    if(ctx[2]==0) {
        u32 prefix=data[0]?5:1;
        if(n<prefix+3) return 0;
        data+=prefix; n-=prefix;
    } else if(ctx[2]!=1) return 0;
    n-=2; /* two checksum bytes are not command arguments */
    switch(data[0]) {
        case 0x44:
            if(n<12) return 0;
            return repair_image(data+5,(void *)0,16,n-5);
        case 0x07: return n>=5; /* two 16-bit arguments */
        case 0x35: case 0x45: case 0x51: case 0x97:
        case 0xa0: case 0xb8: case 0xb9: case 0xbb:
            if(n<2) return 0;
            if(data[0]==0xb8) return n>=3;
            if((data[0]==0xa0 && data[1]) || (data[0]==0xbb && data[1]==1)) return n>=3;
            return 1;
        default: return 1;
    }
}

extern void stock_build_reply(void *,u32,u32);
extern u32 stock_send(const void *,u32,u32);
extern void stock_drop_reply(void *);
extern void stock_free_debug(void *,const char *,u32);

/* Called by the original readiness-controlled pump. One fragment per call:
 * no blocking wait, busy-loop, allocation per fragment or retransmitted prefix.
 * Native 0x13c/0x13e fields retain progress until the complete frame is sent.
 */
int repair_pump(void) {
    u8 *ctx=repair_context();
    if(!ctx) return 0;
    u8 *q=ptr(ctx,0x158);
    if(!q || ctx[2]>1) return 0;
    u32 total=rd16(ctx,0x13e),offset=rd16(ctx,0x13c);
    if(!total) {
        u32 length=rd16(q,0x10);
        if(length>4096) { stock_drop_reply(ctx); return 0; }
        wr16(q,0x0e,length);
        stock_build_reply(ctx,length,length);
        if(!ptr(ctx,0x138)) {
            wr32(ctx,0x138,(u32)(uptr)(ctx+12));
            wr16(ctx,0x13c,0); wr16(ctx,0x13e,0);
            return 0; /* retain the queue item and retry after memory recovers */
        }
        total=rd16(ctx,0x13e);offset=rd16(ctx,0x13c);
    }
    if(offset>total || !total || !ptr(ctx,0x138)) return 0;
    if(offset<total) {
        u32 count=total-offset;
        if(ctx[2]==0 && count>20) count=20; /* fits every valid BLE ATT MTU */
#if DIAG_BUILD_VALUE >= 0x10c01U
        /* Bound only D2WK audio writes. Keep the whole reply alive until
         * the native SPP pump signals completion of its last fragment. */
        int wake=ctx[2]==1 && q[1]==255 && q[2]==0x37 && rd16(q,0x10)>=168 &&
                 rd32(ptr(q,8),0)==0x4b573244U;
        if(wake && count>163)count=163;
#endif
        u32 result=stock_send((u8 *)ptr(ctx,0x138)+offset,count,ctx[2]);
#if DIAG_BUILD_VALUE >= 0x10c01U
        if(wake){
            extern void wake_sent(u32,u32,u32);
            wake_sent(total,count,result);
        }
#endif
        if((ctx[2]==0 && result!=0) || (ctx[2]==1 && result!=1)) return 0;
        offset+=count; wr16(ctx,0x13c,offset);
        if(offset<total || ctx[2]==1) return 1;
        /* Classic SPP retains the source pointer: release it only on the
         * NEXT readiness callback. BLE copied these bytes before returning. */
    }
    void (*callback)(u32)=(void (*)(u32))(uptr)rd32(q,0x18);
    u32 argument=rd32(q,0x1c);
    void *buffer=ptr(ctx,0x138);
    if(buffer!=ctx+12) stock_free_debug(buffer,"repair_pump",0);
    wr32(ctx,0x138,(u32)(uptr)(ctx+12));
    wr16(ctx,0x13c,0);wr16(ctx,0x13e,0);
    stock_drop_reply(ctx);
    if(callback) callback(argument);
    return 1;
}
