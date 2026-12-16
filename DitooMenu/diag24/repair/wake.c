/* 24020. Microphone callback produces IMA blocks, the native SPP task
 * reads completed blocks, and the UI task handles a confirmed voice command.
 * Only the native menu owns the call ticket. No USB audio export. */
#include "../../../DotPair/WakeCodec.h"
typedef unsigned int u32;
typedef unsigned char u8;
#define GP 0x2000d2f8U
#define WORD(n) (*(volatile const u32 *)(GP-(n)))
#define BYTE(n) (*(volatile const u8 *)(GP-(n)))
#define BARRIER() __asm__ volatile ("dsb" ::: "memory")
#define SLOTS 44U
#define LEAD 18U
#define TAIL 38U
#define LIMIT 160U
extern void *memset(void *,int,u32), *memcpy(void *,const void *,u32);
extern u32 native_event(const u32 *);
extern void native_menu_key(const u32 *);
extern u32 stock_reply(u32,u32,const void *,u32);
extern const u8 dot_root[],dot_page[],dot_call[];
extern int dot_call_finished(void);
extern int dot_face_ready(u32 *);
extern int dot_wake_idle(void);
extern const u32 example[];
typedef struct {u32 at,ms,levels,decision;} WakeEvent;

typedef struct {
    WKCodec coder,player;
    u32 phase,level,peak,raw,part,source,source_phase;
    int previous,older,dc;
    u32 hits,quiet,noise,paused,max_raw,max_mono,began;
    volatile u32 produced,start,id,end,ended;
} Engine;
typedef struct {
    Engine e;
    volatile u32 request,acknowledged,blocks,frames,wrong_format;
    volatile u32 trigger,confirmed,lease,pulls,copied,overflow;
    u32 reading,offset,serial;
    volatile u32 rejected,sent,busy,total,fragment;
    volatile u32 disabled,sim,sim_start,wait_menu,opened,opens,timeouts,tests,passed;
    u32 from_mic,owner,face_beat,voice_requests,cancelled;
    u32 source,step_at,armed_at,rearms;
    u32 switch_pull,had_hfp,released_at,last_rearm_ms;
    volatile u32 opening,top_id,top_priority,menu_priority;
    volatile u32 clock,head;
    volatile WakeEvent records[11];
    u32 response[3+3*WK_BYTES/4];
    u8 ring[SLOTS][WK_BYTES];
    u32 read_tag,read_at,read_from;
} Wake;
_Static_assert(sizeof(Wake)<=8192,"wake working area");

void wake_sent(u32 total,u32 count,u32 result){
    u32 base=WORD(33660);
    if(!base)return;
    Wake *w=(Wake *)(base+0x1320);
    w->total=total;w->fragment=count;
    if(result==1)++w->sent;else ++w->busy;
}

static int available(void){
    /* Native Bluetooth playback, USB audio and card playback only. HFP
     * owns the microphone until both SCO and its context are released. */
    u32 mode=WORD(23212);
    return (mode==6 || mode==10 || mode==16) && !BYTE(-0x5262) && !WORD(35296);
}
static void enable(Wake *w,u32 mode){
    if((w->request&3U)!=mode)w->request=((w->request+4U)&~3U)|mode;
}
static void record(Wake *w,int match){
    Engine *e=&w->e;
    if(!e->id || e->end)return;
    u32 head=w->head;
    volatile WakeEvent *ev=&w->records[head%11];
    ev->at=e->began;ev->ms=w->clock-e->began;
    ev->levels=e->max_raw|(e->max_mono<<16);
    ev->decision=(e->id<<10)|(match?256U:0)|((w->acknowledged&3)==2?512U:0);
    BARRIER();
    w->head=head+1;
    e->ended=w->clock;e->end=e->produced;
}
static void finish_frame(Wake *w){
    Engine *e=&w->e;
    u32 mean=e->level/WK_SAMPLES;
    /* Relative energy threshold plus peak floor. Two active frames out
     * of three reject isolated clicks. Pause the estimator during speech. */
    u32 floor=e->noise>>6;
    int hot=mean>floor+(floor>>1)+14 && e->peak>=154;
    if(!hot || e->paused)e->noise=e->noise-floor+mean;
    e->hits=((e->hits<<1)|hot)&7U;
    if(hot)e->quiet=0;else if(e->quiet<1000)++e->quiet;
    BARRIER();
    ++e->produced;++w->frames;
    if(e->paused && e->quiet>=20)e->paused=0;
    if(e->end && (w->clock-e->ended>720U || (!e->paused && e->hits>=3 && e->hits!=4))){
        e->id=0;e->end=0;
    }
    if(!e->id && !e->paused && e->hits>=3 && e->hits!=4){
        w->serial=w->serial%0x3fffffU+1;
        e->start=e->produced>LEAD?e->produced-LEAD:0;
        e->began=w->clock;e->max_mono=e->max_raw=0;
        BARRIER();
        e->id=w->serial;
    }
    if(e->id && !e->end){
        if(e->raw>e->max_raw)e->max_raw=e->raw;
        if(e->peak>e->max_mono)e->max_mono=e->peak;
        if(w->confirmed==e->id)record(w,1);
        else if(e->quiet>=TAIL || e->produced-e->start>=LIMIT){
            if(e->quiet<TAIL)e->paused=1;
            record(w,0);
        }
    }
    e->part=e->peak=e->raw=e->level=0;
}
/* Lab builds have 16 kHz fixtures. The public table has five empty entries.
 * Expand them to the mixer rate before the normal capture path. */
static int test_sample(Engine *e,unsigned index){
    if(e->source_phase<160U){
        unsigned i=e->source++;
        const u8 *buf=(const u8 *)(example+6)+example[index];
        if(i>=8000U && i-8000U<2*(example[index+1]-example[index])){
            i-=8000U;
            wk_decode(&e->player,buf[i/2]>>((1-(i&1))*4));
        }else e->player.sample=0;
    }
    e->source_phase+=160;
    if(e->source_phase>=441)e->source_phase-=441;
    return e->player.sample;
}
void wake_block(void *ptr,const short *samples,u32 n){
    Wake *w=ptr;
    u32 token=w->request,mode=token&3U;
    Engine *e=&w->e;
    if(w->acknowledged!=token){
        if(e->id && e->id==w->confirmed)record(w,1);
        memset(e,0,sizeof(*e));
        e->noise=24*64;
        BARRIER();
        w->acknowledged=token;
    }
    u32 sim=w->sim;
    if(!mode || !available() || (mode==2 && (!sim || sim>5)))return;
    if(!samples || n!=512 || BYTE(16935)!=2){++w->wrong_format;return;}
    ++w->blocks;
    for(u32 j=0;j<n;j+=2){
        int a,b;
        if(mode==2)a=b=test_sample(e,sim-1);
        else {a=samples[j];b=samples[j+1];}
        u32 raw=a<0?-a:a, second=b<0?-b:b;
        if(second>raw)raw=second;
        if(raw>e->raw)e->raw=raw;
        int x=(a+b)>>1;
        int y=(x+2*e->previous+e->older)>>2;
        e->older=e->previous;e->previous=x;
        e->phase+=160;
        if(e->phase<441)continue;
        e->phase-=441;
        e->dc+=y-(e->dc>>7);y=wk_clip(y-(e->dc>>7));
        u32 magnitude=y<0?-y:y;
        if(magnitude>e->peak)e->peak=magnitude;
        e->level+=magnitude;
        u8 *p=w->ring[e->produced%SLOTS];
        if(!e->part){
            p[0]=e->coder.sample;p[1]=e->coder.sample>>8;p[2]=e->coder.step;p[3]=0;
        }
        unsigned val=wk_encode(&e->coder,y);
        if(e->part&1)p[4+e->part/2]|=val<<4;
        else p[4+e->part/2]=val;
        if(++e->part==WK_SAMPLES)finish_frame(w);
    }
}
/* SPP is request/reply. Only the authenticated, already paired gateway can
 * renew the capture lease. State: 0 stopped, 1 idle, 2 voice, 3 open/menu. */
void wake_pull(void *ptr,u32 context,const u8 *data,u32 now){
    Wake *w=ptr;Engine *e=&w->e;
    u32 *r=w->response;
    u32 t=w->request,id=e->id;
    u32 count=0,state=0;
    /* A regular D2WK poll has three unused bytes. A new gateway puts a
     * nonzero read tag and D2 A5 there. A hit can never be a replay. */
    u32 tag=(!data[6] && data[8]==0xd2 && data[9]==0xa5)?data[7]:0;
    w->lease=now;++w->pulls;
    r[0]=0x4b573244U;r[1]=0;r[2]=0;
    if(!dot_wake_idle())state=3;
    else if((t&3U) && t==w->acknowledged && available()){
        BARRIER();
        state=1;
        if(id && id==e->id){
            if(w->reading!=id){w->reading=id;w->offset=0;w->read_tag=0;}
            u32 hit=data[7]|(data[8]<<8)|(data[9]<<16);
            u32 first=e->start,produced=e->produced,end=e->end;
            int replay=tag && w->read_tag==tag && now-w->read_at<250U;
            u32 offset=replay?w->read_from:w->offset;
            if(data[6] && hit==id && w->offset && w->offset<=LIMIT &&
               (!end || now-e->ended<720U) && w->request==t && id==e->id){
                w->confirmed=id;
                BARRIER();
                w->trigger=t;state=3;
            }else if(offset<LIMIT && (!end || first+offset<end)){
                u32 cursor=first+offset;
                BARRIER();
                if(produced-cursor>=SLOTS){++w->overflow;w->offset=LIMIT;}
                else{
                    /* The same tag reads the same range, even if a fresh
                     * audio block arrived since the damaged response. */
                    u32 upto=replay?first+w->offset:(end?end:produced);
                    while(count<3 && cursor+count<upto){
                        memcpy((u8 *)(r+3)+count*WK_BYTES,w->ring[(cursor+count)%SLOTS],WK_BYTES);
                        ++count;
                    }
                    BARRIER();
                    if(t!=w->request || t!=w->acknowledged || id!=e->id || e->produced-cursor>=SLOTS ||
                       !dot_wake_idle() || !available())count=0;
                    else{
                        state=2;r[1]=id;r[2]=offset|(count<<16);
                        if(!replay){
                            w->read_tag=tag;w->read_from=offset;w->read_at=now;
                            w->offset+=count;w->copied+=count;
                        }
                    }
                }
            }
        }
    }
    r[1]|=tag<<24;
    r[2]|=state<<24;
    if(!stock_reply(context,0x37,r,12+WK_BYTES*count))++w->rejected;
}
enum { ROOT=1, BACK, ENTERING, FACE, MUSIC, BT_ITEM, SWITCHING };
/* The stock scheduler already holds its lock. Only the synchronous,
 * voice-originated request for the native menu can take precedence over
 * the current display. No edits to the queue, the priority table or the
 * interrupted application's close/resume decisions. */
u32 wake_menu_priority(void){
    u32 base=WORD(33660);
    if(!base)return 2;
    Wake *w=(Wake *)(base+0x1320);
    if(!w->opening)return 2;
    const volatile u8 *queue=(const volatile u8 *)WORD(34056);
    u32 count=queue?queue[0]:0;
    w->top_id=w->top_priority=0;
    w->menu_priority=2;
    if(count && count<=6){
        const volatile u8 *top=queue+8+12*(count-1);
        u32 priority=*(const volatile u32 *)(top+4);
        w->top_id=top[0]|((u32)top[1]<<8);
        w->top_priority=priority;
        if(priority>=2 && priority<=1000 && top[0]!=0x16 && top[0]!=0x12 && top[0]!=0x15)
            w->menu_priority=priority+1;
    }
    return w->menu_priority;
}
static void key(u32 action){
    const u32 event[3]={0,action,0};
    native_menu_key(event);
}
static int start_menu(Wake *w,u32 now,const u8 *menu){
    const u32 event[3]={0x00161100,0,0};
    if(!menu){
        w->opening=1;
        int opened=native_event(event);
        w->opening=0;
        if(!opened)return 0;
    }
    w->step_at=now;
    w->owner=(u32)menu;
    w->wait_menu=ROOT;
    return 1;
}
/* Only a confirmed live window may press the lever on the face. The
 * diagnostic uses the same navigation, then stops at the ready face. */
static void navigate(Wake *w,u32 now,const u8 *menu,int ok){
    u32 stage=w->wait_menu;
    if(w->disabled)goto cancel;
    if(stage==SWITCHING){
        /* Source selection closes the native menu and can briefly drop
         * SPP. Do not retry the key or act on a different menu. */
        if(now-w->opened>9000U)goto timeout;
        if(menu){
            if(w->owner!=(u32)menu)goto cancel;
            return;
        }
        w->owner=0;
        if(!ok || WORD(23212)!=6){w->switch_pull=w->pulls;return;}
        if(w->switch_pull==w->pulls)return;
        w->source=6;
        if(!start_menu(w,now,0))goto cancel;
        return;
    }
    if(!ok || WORD(23212)!=w->source)goto cancel;
    if(now-w->step_at>3000U)goto timeout;
    if(!w->owner){
        if(!menu || now-w->step_at<180U)return;
        w->owner=(u32)menu;
    }
    if(!menu || (u32)menu!=w->owner || menu[7])goto cancel;
    if(menu[8])return;
    const u8 *table=*(const u8 *const *)(menu+0x20);
    int root=table==dot_root && menu[4]==5;
    int face=table==dot_page && menu[4]==4 && !menu[1];
    if(stage==MUSIC){
        if(!root || menu[1]!=1)goto cancel;
        w->wait_menu=BT_ITEM;
        key(2);
        return;
    }
    if(stage==BT_ITEM){
        /* Stock music submenu, first row is Bluetooth. Never enter
         * another source or an application selected by the user. */
        if((u32)table!=0x179968 || menu[4]!=3 || menu[1])goto cancel;
        w->switch_pull=w->pulls;
        w->wait_menu=SWITCHING;
        key(2);
        return;
    }
    if(stage==ROOT && !(face && w->source==6) && (!root || menu[1])){
        if(!dot_wake_idle())goto cancel;
        w->wait_menu=BACK;
        key(3);
        return;
    }
    if(stage==BACK || (stage==ROOT && root)){
        if(!root || menu[1])goto cancel;
        if(w->source==6){w->wait_menu=ENTERING;key(2);}
        else {w->wait_menu=MUSIC;key(0);}
        return;
    }
    if(!face)goto cancel;
    w->wait_menu=FACE;
    if(!dot_face_ready(&w->face_beat))return;
    w->wait_menu=0;
    ++w->opens;
    if(w->from_mic){
        w->from_mic=0;
        ++w->voice_requests;
        key(2);
    }
    return;
timeout:
    ++w->timeouts;
cancel:
    w->from_mic=0;w->wait_menu=0;++w->cancelled;
}
void wake_tick(void *ptr,u32 now,u32 connected){
    Wake *w=ptr;
    w->clock=now;
    const u8 *menu=(const u8 *)WORD(33892);
    int ok=!w->disabled && connected && available();
    if(WORD(23212)==7 || BYTE(-0x5262) || WORD(35296))w->had_hfp=1;
    else if(w->had_hfp==1){w->had_hfp=2;w->released_at=now;}
    if(w->wait_menu){
        navigate(w,now,menu,ok);
        return;
    }
    /* Only the UI owner exits the menu. Leave a manually selected screen
     * alone, even if the bridge completes its Stop handshake later. */
    if(menu && !menu[7] && !menu[8] && *(const u8 *const *)(menu+0x20)==dot_call &&
       w->had_hfp!=1 && dot_call_finished()){
        key(4);
        return;
    }
    int idle=ok && dot_wake_idle() && w->pulls && now-w->lease<1000U;
    if(w->sim && (!idle || now-w->sim_start>2900U)){
        w->sim=0;++w->timeouts;enable(w,0);
    }
    if(!idle){
        enable(w,0);return;
    }
    /* Every re-arm starts a fresh generation and a fresh audio window,
     * even if the previous session ended before the first word. */
    if(!(w->request&3U) && !w->sim){
        w->armed_at=now;++w->rearms;
        if(w->had_hfp==2){
            w->had_hfp=0;w->last_rearm_ms=now-w->released_at;
        }
    }
    enable(w,w->sim?2:1);
    if(w->trigger==w->request && w->confirmed && w->confirmed==w->e.id &&
       w->acknowledged==w->request){
        ++w->passed;
        w->from_mic=!w->sim && (w->request&3U)==1;
        w->trigger=0;
        enable(w,0);
        if(w->sim)++w->tests;
        w->sim=0;
        w->opened=now;w->source=WORD(23212);w->face_beat=0;
        if(!start_menu(w,now,menu)){w->from_mic=0;++w->timeouts;}
    }
}
/* Fixed read-only flash occupancy summary. No payload, address or contents
 * can be supplied. The packaged application is always below 0x1d0000. */
static u32 empty_sectors(u32 start,u32 count){
    u32 mask=0;
    for(u32 i=0;i<count;i++){
        const volatile u32 *p=(const volatile u32 *)(start+i*4096U);
        u32 value=~0U;
        for(u32 k=0;k<1024;k++)value &= p[k];
        if(value==~0U)mask|=1U<<i;
    }
    return mask;
}
u32 wake_cmd(void *ptr,u32 now,u32 arg,u32 *r){
    Wake *w=ptr;
    if(arg==1 || arg==2){
        w->disabled=arg==2;
        w->sim=w->wait_menu=0;
        enable(w,0);
    }else if(arg==3 || (arg>=6 && arg<=9)){
        if((w->request&3)!=1 || w->sim || !dot_wake_idle() || !available())return 5;
        w->sim_start=now;w->sim=arg==3?1:arg-4;
    }else if(arg==4){
        if(WORD(33892) || !available())return 5;
        r[23]=empty_sectors(0x1d0000,32);
        r[24]=empty_sectors(0x1f0000,16);
        r[25]=*(volatile const u32 *)0x1c9000U==0x59000404U;
    }else if(arg==5){
        u32 head=w->head;
        BARRIER();
        u32 count=head<10?head:10;
        r[18]=count;r[19]=w->overflow;r[20]=head;
        for(u32 i=0;i<count;i++){
            const volatile WakeEvent *ev=&w->records[(head-count+i)%11];
            u32 j=23+4*i;
            r[j]=ev->at;r[j+1]=ev->ms;r[j+2]=ev->levels;r[j+3]=ev->decision;
            if((r[j+3]>>10)==w->confirmed)r[j+3]|=256;
        }
        BARRIER();
        if(w->head-head>1)return 1;
    }else if(arg)return 4;
    const volatile u8 *gallery=(const volatile u8 *)WORD(33912);
    if(gallery){r[21]=*(const volatile unsigned short *)(gallery+8);r[22]=1+*(const volatile unsigned short *)gallery;}
    r[7]=!w->disabled;r[8]=w->request&3U;r[9]=w->blocks;r[10]=w->frames;
    r[11]=w->passed;r[12]=w->opens;r[13]=w->timeouts;r[14]=w->tests;
    r[15]=w->wrong_format;r[16]=sizeof(*w);r[17]=w->copied;
    if(arg!=4 && arg!=5){
        r[23]=w->pulls;r[24]=w->overflow;r[25]=w->e.noise>>6;
        r[26]=w->serial;r[27]=w->e.id;r[28]=w->pulls?now-w->lease:~0U;
        r[29]=w->rejected;r[30]=w->sent;r[31]=w->busy;r[32]=w->total;r[33]=w->fragment;
        r[34]=w->voice_requests;r[35]=w->wait_menu;r[36]=w->cancelled;
        r[37]=w->rearms;r[38]=w->armed_at;
        r[39]=w->released_at;r[40]=w->last_rearm_ms;
        r[41]=w->top_id;r[42]=w->top_priority;r[43]=w->menu_priority;
    }
    return 0;
}
