/* D2US v1 for the 24020 vendor HID, not the upgrade feature report.
 * USB callbacks only transfer fixed reports. The stock main loop services
 * requests, including all UI calls. There is no address or code interface. */
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
#define GP 0x2000d2f8U
#define WORD(n) (*(volatile const u32 *)(GP-(n)))
#define BYTE(n) (*(volatile const u8 *)(GP-(n)))
#define MAGIC 0x53553244U
#define FENCE() __asm__ volatile ("dsb" ::: "memory")
extern void native_rx(const u8 *,u32), native_tx(const void *,u32,u32);
extern void native_pump(void), native_menu_key(const void *);
extern u32 native_ticks(void), native_event(const void *);
extern u32 native_response(u32,u32,u32,const u8 *,u32,u32,u32,u32);
extern void native_command(void *,void *);
extern int repair_image(const u8 *,u8 *,u32,u32);
extern void *memcpy(void *,const void *,u32), *memset(void *,int,u32);
extern const u8 dot_root[],dot_page[],dot_test[],dot_mic_test[],dot_call[];
extern u32 native_cpu_hz(void), native_sys_hz(void);
#include "bridge_peer.h"

/* EnterBtHfMode normally waits for A2DP + AVRCP. This one AG can run
 * the native hands-free state machine with only SLC and SCO. Do not set
 * btLinkState globally, call audio functions, or alter other sources. */
static int bridge_peer(void) {
    const volatile u8 *addr=(const volatile u8 *)(GP+0x5104+0xe0);
    u32 a=0,b=0;
    for(u32 i=0;i<6;i++) {
        a|=addr[i]^bridge_addr[i];
        b|=addr[i]^bridge_addr[5-i];
    }
    return !a || !b;
}
u32 hf_ready(void) {
    return BYTE(-0x5228) || (WORD(23212)==6 && WORD(-0x525c)==5 &&
        BYTE(-0x5262)==1 && bridge_peer());
}
/* 24020 frees the HFP context at 0x14bbe, then restores music at 0x14bf4
 * while the main mode still says HFP. Only the volume setter's choice of
 * slot changes. The stock mixer, limits, save queue and mode stay intact. */
u32 dot_volume_mode(void) {
    u32 mode=WORD(23212);
    if(mode==7 && !WORD(35296) && bridge_peer()) return 6;
    return mode;
}
/* Keep the stock HFP gain cache. Only skip the final notification to
 * this gateway, which has no remote speaker volume control. */
extern void stock_send_gain(u32 value);
void dot_send_gain(u32 value) {
    if(!bridge_peer()) stock_send_gain(value);
}
typedef struct {
    u32 in[64], out[64], tx[64], context[0x178/4];
    volatile u32 pending, pass;
    u32 since, ttl, commands, rejected;
    u32 peer;
    volatile u32 heart;
    u32 beats, lastView;
    u32 waiting, routing, issued, response, size;
    u8 reply[192];
    u32 trace[16][3], head;
    u8 frame[768], command[256];
    volatile u32 meter, hf[10];
    u32 armed;
    volatile u32 consent, sent;
    short control[60];
    volatile u32 frameTicket;
    u32 flowTick;
    u32 volumeTick; /* menu task only, limits repeats when holding an arrow */
    volatile u32 volumeKeys;
    volatile u32 reconnectDeferrals;
} Service;
_Static_assert(sizeof(Service)<=0x1000,"USB service RAM");
extern void wake_block(void *,const short *,u32);
extern void wake_tick(void *,u32,u32);
extern u32 wake_cmd(void *,u32,u32,u32 *);
static void *wake_area(Service *s){return (u8 *)s+0x1000;}
static Service *service(void) {
    u32 base=WORD(33660);
    return base ? (Service *)(base+0x320) : (Service *)0;
}
extern void wake_pull(void *,u32,const u8 *,u32);
void wake_exchange(u32 context,const u8 *data){
    Service *s=service();
    const volatile u8 *ctx=(const volatile u8 *)WORD(34060);
    if(!s || !ctx || ctx[2]!=1 || s->routing || !bridge_peer())return;
    wake_pull(wake_area(s),context,data,native_ticks());
}
/* Only the outgoing auto-reconnect decision at 0x7e016 calls this wrapper.
 * The existing busy branch schedules the vendor's 2 s timer. No changes
 * to connections, pairing, scan modes, addresses or the radio scheduler. */
extern u32 stock_link_busy(const u8 *address);
u32 dot_link_busy(const u8 *address) {
    u32 busy=stock_link_busy(address);
    if(busy || WORD(23212)!=6 || !WORD(33892))return busy;
    Service *s=service();
    if(!s || s->sent)return 0;
    const volatile u32 *m=(const volatile u32 *)((const u8 *)s-16);
    u32 v=m[0],tag=v&0xffff0000U;
    if(!tag || (v&255)-9U>1U || (s->consent&0xffff000cU)!=(tag|12U) ||
       native_ticks()-s->heart>=25000U)return 0;
    s->reconnectDeferrals++;
    return 1;
}
extern u32 stock_menu_button(u32 key,u32 kind);
extern void stock_post_button(const u32 *event);
/* Schedule 0x16 normally consumes every button. Zero lets the original
 * short press at 0x45268 continue through the vendor's main audio queue.
 * Only held keys need translation: the ADC table gives them MSG_NONE. */
u32 dot_volume_key(u32 key,u32 kind) {
    if((key!=0x16 && key!=0x0c) || kind-2U>2U || !WORD(33892) ||
       WORD(23212)!=7 || !BYTE(-0x5262)) goto stock;
    u32 base=WORD(33660);
    if(!base) goto stock;
    u32 page=*(volatile const u8 *)(base+0x310);
    if(page-7U>3U || !bridge_peer()) goto stock;
    Service *s=(Service *)(base+0x320);
    if(kind==2) {
        s->volumeKeys++;
        return 0;
    }
    u32 now=native_ticks();
    if(kind==4 && now-s->volumeTick<200U) return 1;
    s->volumeTick=now;
    u32 event[3]={key==0x16 ? 0x7f56U : 0x7f57U,0,0};
    stock_post_button(event);
    s->volumeKeys++;
    return 1;
stock:
    return stock_menu_button(key,kind);
}
/* Fixed, transient counters only. No PCM is queued or returned over USB.
 * The three original TX sites hand the same buffer to the stock HFP stack. */
extern u32 stock_meter(const short *,u32), stock_sco_send(const u8 *,u32);
typedef u32 (*sink_fn)(const u8 *,u32);
static u32 peak16(const void *src,u32 n,u32 top) {
    const u8 *p=src;
    if (p && n<=512) for(u32 i=0;i<n;++i) {
        int x=(short)(p[i*2] | ((u32)p[i*2+1]<<8));
        u32 v=x<0 ? -x : x;
        if(v>top) top=v;
    }
    return top;
}
u32 observe_mic(const short *p,u32 n) {
    Service *s=service();
    if(s)wake_block(wake_area(s),p,n);
    if(s && s->meter) {
        s->hf[0]++;
        s->hf[1]=n;
        s->hf[2]=peak16(p,n>>1,s->hf[2]);
    }
    return stock_meter(p,n);
}
u32 observe_rx(const u8 *p,u32 n,sink_fn target) {
    Service *s=service();
    if(s && s->meter) {
        s->hf[3]++;
        s->hf[4]=n;
        if(n==120 && p)
            s->hf[5]=peak16(p,60,s->hf[5]);
    }
    return target(p,n);
}
u32 observe_tx(const u8 *p,u32 n) {
    Service *s=service();
    u32 passing=0;
    if(s && s->meter) {
        s->hf[6]++;
        s->hf[7]=n;
        if(n==120) s->hf[8]=peak16(p,60,s->hf[8]);
    }
    /* The paired gateway releases BLE for the call. Keep the existing
     * SCO frames. Confirm a fresh selection at 1 kHz, replace voice with
     * 2 kHz on exit, even if the user left before SCO came up. */
    if(s && (s->consent&12)==12 && bridge_peer()) {
        const volatile u32 *m=(const volatile u32 *)(WORD(33660)+0x310);
        u32 v=m[0];
        if(!WORD(33892) || (v>>16)!=(s->consent>>16) || (v&255)<9)
            s->sent=~0U;
        if(s->sent==~0U || s->sent<100) {
            if(n!=120) return 0;
            for(u32 j=0;j<60;j++) {
                u32 phase=s->sent==~0U ? j : j/2;
                s->control[j]=(phase&2)?-6500:6500;
            }
            if(s->sent!=~0U) s->sent++;
            p=(const u8*)s->control;
        } else if(n==120) passing=v&0xffff0000U;
    }
    u32 ok=stock_sco_send(p,n);
    if(ok && passing) s->frameTicket=passing;
    if(ok && s && s->meter) s->hf[9]++;
    return ok;
}
/* Only a successful native send for this live ticket renews the menu.
 * Silence produces frames too. No PCM inspection or clock calls in SCO. */
u32 dot_call_flow(u32 tag,u32 ticks) {
    Service *s=service();
    if(!s || !tag || (s->consent&0xffff000cU)!=(tag|12U) ||
       s->sent!=100 || !bridge_peer()) return 0;
    if(s->frameTicket==tag) {
        s->frameTicket=0;
        s->flowTick=ticks;
    }
    return s->flowTick && ticks-s->flowTick<20U;
}
static u32 checksum(const u32 *r) {
    const u8 *p=(const u8*)r;
    u32 sum=0;
    for(u32 i=0;i<252;i++) sum=sum*31+p[i];
    return sum;
}

void debug_receive(const u8 *data, u32 n) {
    Service *s=service();
    if (n!=256 || data[0]!='D' || data[1]!='2' || data[2]!='U' || data[3]!='S') {
        if(s) s->pass=1;
        native_rx(data,n);
        return;
    }
    if (!s || s->pending) return;
    s->pass=0;
    memcpy(s->in,data,256);
    FENCE();
    s->pending=1;
}
void debug_send(const void *src,u32 n,u32 kind) {
    Service *s=service();
    if(!s || n!=256 || s->pass) {
        if(s) s->pass=0;
        native_tx(src,n,kind);
        return;
    }
    if (!s->pending && s->out[0]==MAGIC) memcpy(s->tx,s->out,256);
    else {
        memset(s->tx,0,256);
        s->tx[0]=MAGIC; s->tx[1]=DIAG_BUILD_VALUE;
        s->tx[3]=s->pending; /* bootstrap or pending, sequence zero */
    }
    native_tx(s->tx,256,kind);
}
static void event(Service *s,u32 now,u32 kind,u32 value) {
    if(!s->ttl) return;
    u32 *entry=s->trace[s->head++&15];
    entry[0]=now; entry[1]=kind; entry[2]=value;
}

/* Mirror one explicitly requested, matching native reply. Native Bluetooth
 * calls retain their original queue and transport lifetime. */
u32 debug_reply(u32 context,u32 outer,u32 op,const u8 *p,u32 n,u32 a,u32 b,u32 ack) {
    Service *s=service();
    if(s) {
        u32 code=outer==255 ? op : outer;
        if(code!=0x37 && s->waiting && s->waiting==code && (p || !n)) {
            s->waiting=0;
            s->size=n;
            if(n && n<=sizeof(s->reply)) memcpy(s->reply,p,n);
            s->response=code|((outer==255 ? (ack&255) : 0x55)<<8);
        }
        if(s->routing) return 1;
    }
    return native_response(context,outer,op,p,n,a,b,ack);
}

static int allowed(const u8 *p,u32 n) {
    const u32 x=p[1];
    switch(p[0]) {
        case 0x09: case 0x0b: case 0x42: case 0x46: case 0xac: case 0xb4: return n==1;
        case 0x08: return n==2 && x<=15;
        case 0x0a: case 0x12: case 0x23: return n==2 && x<=1;
        case 0x17: case 0x21: return n==2 && x>=1 && x<=5;
        case 0x2b: case 0x2d: return n==2 && (x<=1 || x==255);
        case 0x18: return n==9 && x<100 && p[2]==20 && p[3]>=1 && p[3]<=12 &&
            p[4]>=1 && p[4]<=31 && p[5]<24 && p[6]<60 && p[7]<60 && p[8]<7;
        case 0x43: return n==11 && x<10 && p[2]<2 && p[3]<24 && p[4]<60 &&
            p[5]<128 && p[6]<=4 && p[7]<=4 && p[10]<=100;
        case 0x44: return n>=12 && repair_image(p+5,0,16,n-5);
        case 0x45: return n>=2 && n<=16 && x<=6 && x!=3;
        case 0x5f: return n==3 && p[2]<=18;
        case 0x71: return n==2 && x<=3;
        case 0x72: return (x==0 && n==3 && p[2]<=2) ||
            (x==1 && n==7 && p[2]<2) || (x==3 && n==5 && p[2]<2 && p[4]<60);
        case 0x74: return n==2 && x<=100;
        case 0x97: return n==2 && x==0;
        case 0xa0: return n==3 && (x==0 || (x==1 && p[2]==15));
        case 0x11: case 0xb8: return n==3;
        case 0xb9: return n==2 && x<4;
        default: return 0;
    }
}
static u32 run(Service *s,u32 now) {
    u32 op=s->in[3], arg=s->in[4], n=s->in[5], *r=s->out;
    const u8 *menu=(const u8 *)WORD(33892);
    const volatile u32 *link=(const volatile u32 *)(WORD(33660)+0x310);
    if(op==2 && arg<=300) {
        s->meter=0;
        s->since=now; s->ttl=arg*1000;
        s->head=0; memset(s->trace,0,sizeof(s->trace));
        s->waiting=s->response=0;
    } else if(op!=1 && !s->ttl) return 3;
    r[6]=(s->ttl ? s->ttl-(now-s->since) : 0);
    if(op==1 || op==2) {
        r[7]=WORD(29220); r[8]=WORD(37104); r[9]=BYTE(34529);
        r[10]=BYTE(34530); r[11]=WORD(34516);
        r[12]=menu ? link[0] : link[0]&0xffff0000U;
        r[13]=link[1]; r[14]=s->beats ? now-s->heart : ~0U; r[15]=s->beats;
        if(menu) {
            const u8 *table=*(const u8 *const *)(menu+0x20);
            r[16]=table==dot_root ? 1 : table==dot_page ? 2 : table==dot_test ? 3 : table==dot_mic_test ? 5 : table==dot_call ? 6 : 4;
            r[17]=menu[1]; r[18]=menu[4]; r[19]=*(const u32 *)(menu+0x10);
            if(table && menu[1]<menu[4] && menu[4]<16)
                r[20]=*(const u16 *)(table+16*menu[1]);
        }
        r[21]=s->commands; r[22]=s->rejected;
        r[23]=BYTE(33535); r[24]=BYTE(33536); r[25]=24020;
        /* Read the stock driver's cached SPI data. No SPI transaction. */
        r[26]=WORD(-0x53a8);
        r[27]=WORD(-0x53a0)&0xffffffU;
        r[28]=native_cpu_hz();
        r[29]=native_sys_hz();
        r[30]=0x2004c000U-(GP+0x9300U);
        r[31]=BYTE(23128); r[32]=s->volumeKeys;
        r[33]=WORD(-0x51e0); r[34]=BYTE(-0x5234); r[35]=s->reconnectDeferrals;
        return 0;
    }
    if(op==9 && !n)return wake_cmd(wake_area(s),now,arg,r);
    if(op==8 && arg<=2) {
        if(arg) {
            s->meter=0;
            if(arg==1) {
                memset((void *)s->hf,0,sizeof(s->hf));
                s->armed=now;
                FENCE();
                s->meter=1;
            }
        }
        r[7]=s->meter;
        r[8]=WORD(23212);             /* native app mode */
        r[9]=WORD(-0x525c);           /* 0x7d0e8 */
        r[10]=BYTE(-0x5262);          /* SCO connected */
        r[11]=BYTE(-0x5291);          /* CVSD 1, mSBC 2 */
        r[12]=WORD(35296)!=0;         /* hands-free context */
        r[13]=WORD(30412)!=0;         /* SCO sink installed */
        r[14]=BYTE(34436);            /* voice path, 0x31a0c */
        r[15]=*(volatile const u16 *)(GP-30388);
        r[16]=WORD(35312);
        r[17]=WORD(35308);
        r[18]=WORD(35564);
        r[19]=BYTE(-0x5228);
        for(u32 i=0;i<10;i++) r[20+i]=s->hf[i];
        r[30]=bridge_peer();
        r[31]=WORD(29220);
        return 0;
    }
    if(op==3 && arg<4) {
        if(!arg) memcpy(s->frame,(const void *)(WORD(33660)+4),768);
        memcpy(r+8,s->frame+192*arg,192);
        return 0;
    }
    if(op==4 && arg<=5) {
        u32 e[3]={0,0,0};
        if(arg==5) {
            if(menu) return 0;
            e[0]=0x00161100; /* native menu open */
            return native_event(e) ? 0 : 5;
        }
        if(!menu) return 5;
        /* The debug keyboard cannot make a live call. */
        if(arg==2 && !menu[1] && *(const u8 *const *)(menu+0x20)==dot_page) return 4;
        e[1]=arg;
        native_menu_key(e);
        event(s,now,2,arg);
        return 0;
    }
    if(op==5 && n && n<=228) {
        memset(s->command,0,sizeof(s->command));
        u8 *p=s->command+3;
        memcpy(p,s->in+6,n);
        if(!allowed(p,n)) return 4;
        struct { u16 pad,len,received,reserved; u8 *data; } packet={0,n+2,n+2,0,p};
        memset(s->context,0,sizeof(s->context));
        s->issued=now; s->waiting=p[0]; s->size=s->response=0;
        event(s,now,3,p[0]);
        s->routing=1;
        native_command(&packet,s->context);
        s->routing=0;
    } else if(op!=6) {
        if(op!=7) return 4;
        r[7]=s->head;
        memcpy(r+8,s->trace,sizeof(s->trace));
        return 0;
    }
    r[7]=s->response; r[8]=s->size;
    if(s->size>sizeof(s->reply)) return 6;
    if(s->size) memcpy(r+9,s->reply,s->size);
    return 0;
}
void debug_pump(void) {
    native_pump();
    Service *s=service();
    if(!s) return;
    const volatile u32 *link=(const volatile u32 *)(WORD(33660)+0x310);
    u32 now=native_ticks();
    if(s->peer!=link[1]) {
        s->peer=link[1]; s->heart=now; s->beats++;
        if((s->peer&12)!=12) s->consent=0;
        else if((s->peer>>16)!=(s->consent>>16)) {
            s->sent=0;
            s->frameTicket=s->flowTick=0;
            s->consent=s->peer;
        }
    }
    if(s->ttl && (now-s->since>=s->ttl || !BYTE(34529))) {
        s->ttl=0;
        s->response=s->waiting=0;
    }
    if(s->meter && (!s->ttl || now-s->armed>=15000)) s->meter=0;
    if(s->waiting && now-s->issued>=1500) s->waiting=0;
    u32 view=WORD(33892) ? link[0] : 0;
    if(view!=s->lastView) { s->lastView=view; event(s,now,1,view); }
    wake_tick(wake_area(s),now,s->beats && now-s->heart<2700U && (s->peer&3)==3 && bridge_peer());
    if(!s->pending) return;
    u32 *q=s->in,*r=s->out;
    if(q[1]!=DIAG_BUILD_VALUE || !q[2] || checksum(q)!=q[63]) s->rejected++;
    else if(q[2]!=r[2]) {
        memset(r,0,256);
        r[0]=MAGIC; r[1]=DIAG_BUILD_VALUE; r[2]=q[2]; r[4]=q[3]; r[5]=now;
        s->commands++;
        r[3]=run(s,now);
        if(r[3]) s->rejected++;
        r[63]=checksum(r);
    }
    FENCE();
    s->pending=0;
}
