"""Ditoo Pro Hardware24 + D2US through 1.15.1, local Windows HID console."""
import argparse, datetime, json, secrets, struct, sys, time, zlib
from pathlib import Path
ROOT=Path(__file__).resolve().parent
sys.path.insert(0,str(ROOT/'diag24'))
from flash_usb import APP_DESCRIPTOR, EXPECTED_SERIAL, ControlHid
import hid

MAGIC=0x53553244
BUILDS={0x10400,0x10500,0x10600,0x10700,0x10800,0x10900,0x10901,0x10902,0x10903,0x10904,0x10905,0x10906,0x10a00,0x10b00,0x10c00,0x10c01,0x10d00,0x10e00,0x10e01,0x10e02,0x10f00,0x10f01}
ACTIONS={'right':0,'left':1,'enter':2,'back':3,'exit':4,'menu':5}
VIEWS=['closed','home','speaker','battery','test-pending','test-finished','microphone','mic-pending','mic-finished','calling','call-state']
MENUS=['closed','main','dot','sound-test','stock-submenu','mic-test','call']
ERRORS={1:'pending',3:'debug lease expired',4:'unsupported command or arguments',
        5:'open the menu first',6:'reply exceeds the USB buffer'}
def check(b):
    h=0
    for v in b[:252]: h=(31*h+v)&0xffffffff
    return h
def words(b): return struct.unpack('<64I',b)
def label(names,i): return names[i] if i<len(names) else i
class Ditoo:
    def __init__(self):
        found=[i for i in hid.enumerate(0x8888,0) if
               (i['product_id'],i['interface_number']) in ((0x1719,4),(0x171e,0))
               and i['usage_page']==0xff00 and i['manufacturer_string']=='Divoom'
               and EXPECTED_SERIAL and i['serial_number']==EXPECTED_SERIAL]
        if len(found)!=1: raise RuntimeError('Expected exactly one Ditoo USB control interface')
        i=found[0]
        self.pid=i['product_id']
        device=hid.device()
        try:
            device.open_path(i['path'])
            if bytes(device.get_report_descriptor()).hex()!=APP_DESCRIPTOR:
                raise RuntimeError('Unknown HID descriptor')
        finally: device.close()
        self.io=ControlHid(i['path'])
        self.seq=secrets.randbelow(0x7ffffff0)+1
        self.own=False
        try:
            for _ in range(2):
                magic,self.build=words(self.io.read())[:2]
                if magic==MAGIC and self.build in BUILDS: break
            else: raise RuntimeError('No supported D2US capability. No output sent.')
        except BaseException:
            self.io.close()
            raise
    def __enter__(self): return self
    def __exit__(self,typ,value,tb):
        try:
            if self.own:
                try: self.cmd(2,0)
                except (OSError,RuntimeError) as e:
                    print('Debug will expire automatically:',e,file=sys.stderr)
        finally: self.io.close()
    def cmd(self,op,arg=0,data=b''):
        if len(data)>228: raise ValueError('Payload limit 228 bytes')
        self.seq=(self.seq+1)&0xffffffff or 1
        b=bytearray(256)
        struct.pack_into('<6I',b,0,MAGIC,self.build,self.seq,op,arg,len(data))
        b[24:24+len(data)]=data
        struct.pack_into('<I',b,252,check(b))
        self.io.write(bytes(b))
        deadline=time.monotonic()+2.5
        while time.monotonic()<deadline:
            time.sleep(.025)
            buf=self.io.read()
            r=words(buf)
            if r[:3]!=(MAGIC,self.build,self.seq): continue
            if r[4]!=op or check(buf)!=r[63]: raise RuntimeError('USB reply integrity error')
            if r[3]: raise RuntimeError(ERRORS.get(r[3],str(r[3])))
            return r
        raise RuntimeError('No matching USB reply. Command was not retried.')
    def status(self):
        r=self.cmd(1)
        flags=r[13]&255
        hw={}
        if self.build>=0x10600:
            hw=dict(flash_bytes=r[26],flash_id=struct.pack('<I',r[27])[:3].hex(),cpu_hz=r[28],
                    system_hz=r[29],heap_span=r[30])
        if self.build>=0x10900:
            hw['hfp_volume']=r[31]
            hw['dot_volume_keys' if self.build>=0x10901 else 'dot_volume_steps']=r[32]
        if self.build>=0x10903:
            hw.update(bt_access=r[33],bt_reconnect_flags=r[34],dot_deferrals=r[35])
        view='gpt' if self.build>=0x10905 else 'dot'
        if view=='gpt':
            hw['gpt_volume_keys']=hw.pop('dot_volume_keys')
            hw['gpt_deferrals']=hw.pop('dot_deferrals')
        hw[view]=label(VIEWS,r[12]&255)
        return dict(**hw,version='.'.join(str((self.build>>shift)&255) for shift in (16,8,0)),base=r[25],usb=f'{self.pid:04x}',tick_ms=r[5],debug_ms=r[6],
          free_heap=r[7],battery_level=r[8],battery_scale=7,usb_power=r[9],charge_input=r[10],
          battery_raw=r[11],charge_request=r[23],thermal_request=r[24],
          ticket=r[12]>>16,esp_seen_ms=None if r[14]==0xffffffff else r[14],
          wifi=bool(flags&1) if r[14]<15000 else None,ntp=bool(flags&2) if r[14]<15000 else None,
          sound_result=(flags>>2)&3,sound_ticket=r[13]>>16,esp_exchanges=r[15],
          menu=view if r[16]==2 else label(MENUS,r[16]),position=r[17],count=r[18],ticks_on_page=r[19],item=r[20],
          usb_requests=r[21],rejected=r[22])
    def hfp(self,action='read'):
        if self.build<0x10500: raise ValueError('HFP observation requires 1.5.0')
        r=self.cmd(8,{'read':0,'start':1,'stop':2}[action])
        fields=('observing','mode','call','sco','codec','context','sink','route','last_frame',
                'paused','starting','flags','bt_ready','mic_blocks','mic_size','mic_peak',
                'received','rx_size','rx_peak_120','offered','tx_size','tx_peak_120','accepted')
        if self.build>=0x10600: fields+=('bridge_peer','free_heap')
        return dict(tick_ms=r[5], **dict(zip(fields,r[7:])))
    def arm(self):
        r=self.cmd(1)
        if r[6]<5000:
            self.cmd(2,60)
            self.own=True
    def key(self,name):
        self.cmd(4,ACTIONS[name])
        time.sleep(.24)
        return self.status()
    def open_gpt(self):
        if self.status()['menu']=='closed': self.key('menu')
        s=self.key('back')
        if s['menu']!='main' or s['count']!=(5 if self.build>=0x10b00 else 6) or s['position']!=0:
            raise RuntimeError('Expected first item of the main menu')
        if self.build<0x10905: s=self.key('left')
        if s['menu']!='main' or s['item']!=30: raise RuntimeError('Call app not selected')
        s=self.key('enter')
        if s['menu'] not in ('gpt','dot'): raise RuntimeError('Call page not confirmed')
        return s
    def native(self,data,wait=False):
        r=self.cmd(5,data=data)
        if wait:
            deadline=time.monotonic()+1.3
            while not r[7] and time.monotonic()<deadline:
                time.sleep(.055)
                r=self.cmd(6)
            if not r[7]: raise RuntimeError(f'No native reply for {data[0]:02x}')
        if r[7] and (r[7]&255!=data[0] or r[7]>>8!=0x55):
            raise RuntimeError(f'Native reply {r[7]:04x}')
        return struct.pack('<48I',*r[9:57])[:r[8]]
    def snapshot(self):
        return b''.join(struct.pack('<48I',*self.cmd(3,i)[8:56]) for i in range(4))
    def trace(self):
        r=self.cmd(7)
        entries=[]
        for i in range(max(0,r[7]-16),r[7]):
            j=8+(i%16)*3
            t,k,v=r[j:j+3]
            entries.append(dict(tick_ms=t,event=label(['','page','key','command'],k),
             value=label(VIEWS,v&255) if k==1 else v, ticket=v>>16 if k==1 else None))
        return entries


def save_screen(path,pixels):
    # Lossless nearest-neighbour export of the actual display buffer.
    def chunk(t,v):
        return struct.pack('>I',len(v))+t+v+struct.pack('>I',zlib.crc32(t+v))
    if path.suffix.lower()!='.png': raise ValueError('Specify a new PNG file')
    buf=bytearray()
    for y in range(16):
        row=b'\0'+b''.join(pixels[i:i+3]*20 for i in range(y*48,y*48+48,3))
        buf.extend(row*20)
    png=b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('>IIBBBBB',320,320,8,2,0,0,0))
    with path.open('xb') as f: f.write(png+chunk(b'IDAT',zlib.compress(buf))+chunk(b'IEND',b''))
    return {'screen':str(path.resolve()),'pixels':'16x16 RGB'}

def bounded(x,maxval,minval=0):
    v=int(x)
    if not minval<=v<=maxval: raise ValueError(f'Expected {minval}..{maxval}')
    return v

def command(name,args):
    def numbers(count):
        if len(args)!=count: raise ValueError(f'{name} expects {count} arguments')
        return [int(a) for a in args]
    reads={'display':0x46,'alarms':0x42,'sd':0xb4,'playback':0x0b,'volume':9,'idle':0xac}
    setters={'volume':(8,15),'brightness':(0x74,100),'track':(0x12,1),'sdmode':(0xb9,3),
             'playback':(0xa,1),'backlight':(0x23,1),'stopwatch':(0x72,2),
             'hour24':(0x2d,1),'fahrenheit':(0x2b,1)}
    if name in reads and not args: return bytes([reads[name]]),True
    if name in ('hour24','fahrenheit') and not args: return bytes([setters[name][0],255]),True
    if name in setters:
        op,maxval=setters[name]
        value=bounded(numbers(1)[0],maxval)
        return bytes([op,0,value] if name=='stopwatch' else [op,value]),False
    if name in ('sdtrack','seek'):
        return struct.pack('<BH',0x11 if name=='sdtrack' else 0xb8,bounded(numbers(1)[0],65535)),False
    if name=='clock-msk':
        dt=datetime.datetime.now(datetime.timezone(datetime.timedelta(hours=3)))
        return bytes([0x18,dt.year%100,dt.year//100,dt.month,dt.day,dt.hour,dt.minute,dt.second,(dt.weekday()+1)%7]),False
    if name=='clock': return b'\x45\x00',False
    if name=='hot': return b'\x45\x02',False
    if name=='music': return bytes([0x45,4,bounded(numbers(1)[0],255)])+bytes(8),False
    if name=='light':
        if len(args)!=3: raise ValueError('light SUBMODE RRGGBB BRIGHTNESS')
        c=bytes.fromhex(args[1])
        if len(c)!=3: raise ValueError('Expected RRGGBB')
        return bytes([0x45,1,bounded(args[0],6)])+c+bytes([bounded(args[2],100),1,0,0,0]),False
    if name=='weather':
        t,condition=numbers(2)
        return bytes([0x5f,bounded(t,100,-100)&255,bounded(condition,18)]),False
    if name=='timer':
        m,s=numbers(2)
        return bytes([0x72,3,int(m+s>0),bounded(m,255),bounded(s,59)]),False
    if name=='score':
        left,right=numbers(2)
        return struct.pack('<BBBHH',0x72,1,1,bounded(left,65535),bounded(right,65535)),False
    if name=='tool': return bytes([0x71,bounded(numbers(1)[0],3)]),True
    if name=='game':
        game=bounded(numbers(1)[0],15)
        return bytes([0xa0,int(bool(game)),game or 1]),False
    if name=='alarm':
        if len(args)!=5: raise ValueError('alarm SLOT 0|1 HH:MM WEEK_MASK VOLUME')
        tm=datetime.time.fromisoformat(args[2])
        return bytes([0x43,bounded(args[0],9),bounded(args[1],1),tm.hour,tm.minute,bounded(args[3],127),0,1,0,0,bounded(args[4],100)]),False
    if name=='packet':
        data=bytes.fromhex(''.join(args))
        if not data: raise ValueError('Empty command')
        return data, data[0] in reads.values()
    raise ValueError(f'Invalid operation {name}')

def execute(d,name,args):
    if name=='status': return d.status()
    if name=='debug':
        if len(args)!=1: raise ValueError('debug on|off|SECONDS')
        seconds={'on':60,'off':0}.get(args[0],args[0])
        d.cmd(2,bounded(seconds,300))
        return d.status()
    d.arm()
    if name=='wake':
        if d.build<0x10a00: raise ValueError('Wake requires Ditoo 1.10.0 or later')
        ops={'status':0,'on':1,'off':2,'space':4}
        if d.build>=0x10b00:ops['log']=5
        if len(args)>1 or (args and args[0] not in ops): raise ValueError('wake ['+'|'.join(ops)+']')
        arg=ops[args[0]] if args else 0
        r=d.cmd(9,arg)
        out=dict(zip(('enabled','mode','blocks','frames','detections','openings','timeouts','tests',
                      'bad_format','working_bytes'),r[7:17]))
        if d.build>=0x10c00:
            out['sent_frames']=r[17]
            if arg in (3,6,7,8,9):
                out['stimulus']={3:'denis',6:'dmitri',7:'zira',8:'ruslan',9:'service'}[arg]
                if d.build>=0x10e01 and arg in (7,8):
                    out['stimulus']='privetesp-xenia' if arg==7 else 'privetesp-irina'
            if arg not in (4,5):
                out.update(zip(('polls','overruns','noise','events','current_id','last_poll_ms'),r[23:29]))
                if d.build>=0x10c01:
                    out.update(zip(('denied','parts','busy','packet_bytes','part_bytes'),r[29:34]))
                if d.build>=0x10d00:
                    out.update(zip(('voice_requests','wake_stage','cancelled'),r[34:37]))
                if d.build>=0x10e00:
                    out.update(zip(('rearms','armed_at_ms'),r[37:39]))
                if d.build>=0x10e01:
                    out.update(zip(('hfp_released_at_ms','rearm_delay_ms'),r[39:41]))
                if d.build>=0x10e02:
                    out.update(zip(('top_id','top_priority','menu_priority'),r[41:44]))
        else:
            out['best_score']=r[17]-(1<<32) if r[17]>>31 else r[17]
        if d.build>=0x10b00 and r[22]:
            out.update(gallery_count=r[21],gallery_position=r[22])
        if arg==5:
            if r[18]>10:raise RuntimeError('Invalid event count')
            events=[]
            for i in range(r[18]):
                t,ms,peak,flags=r[23+4*i:27+4*i]
                score=((flags&255)^128)-128
                events.append(dict(tick_ms=t,age_ms=(r[5]-t)&0xffffffff,duration_ms=ms,
                    source='test' if flags&512 else 'mic',peak=peak&65535,mono=peak>>16,
                    score=score,detected=bool(flags&256)))
                if d.build>=0x10c00:
                    del events[-1]['score']
                    events[-1]['id']=flags>>10
            out.update(event_count=r[20],events=events)
            out['overruns' if d.build>=0x10c00 else 'threshold']=r[19]
        if arg==4:
            out.update(empty_above_app=hex(r[23]),empty_reserved=hex(r[24]),mapping_ok=r[25])
        return out
    if name=='hfp':
        if len(args)>1 or (args and args[0] not in ('read','start','stop')):
            raise ValueError('hfp [read|start|stop]')
        result=d.hfp(*args)
        if args==['start']: d.own=False  # observation expires in 15s, debug lease in <=60s if acquired here
        return result
    if name in ('gpt','dot'): return d.open_gpt()
    if name in ACTIONS: return d.key(name)
    if name=='trace': return d.trace()
    if name=='screen':
        if len(args)!=1: raise ValueError('screen OUTPUT.png')
        return save_screen(Path(args[0]),d.snapshot())
    if name=='gamekey':
        code=bounded(args[0],5,1)
        d.native(bytes([0x17,code]))
        time.sleep(.09)
        d.native(bytes([0x21,code]))
        return {'key':code,'sent':True}
    data,wait=command(name,args)
    if d.build>=0x10b00 and data[:1]==b'\xa0' and (len(data)!=3 or (data[1] and data[2]!=15)):
        raise ValueError('Only game 15 (Tank) is installed')
    reply=d.native(data,wait)
    out={'sent':data.hex(),'reply':reply.hex() or None}
    if name=='display' and len(reply)>=11: out.update(mode=reply[0],brightness=reply[10])
    if len(reply)==1: out.update(value=reply[0])
    return out

def source(name):
    targets={'bt':4,'sd':6,'usb':7}
    if name not in targets: raise ValueError('source bt|sd|usb')
    selected=False
    lease=False
    try:
        with Ditoo() as d:
            before=d.status()
            if before['menu']!='closed': raise RuntimeError('Close the menu first')
            d.arm()
            lease=d.own
            s=d.key('menu')
            if d.build>=0x10905 and s['menu']=='main' and s['item']==30:
                s=d.key('right')
            if s['menu']!='main' or s['item']!=0: raise RuntimeError('Not the music menu')
            s=d.key('enter')
            for item in [4,6,7]:
                if item!=4: s=d.key('right')
                if (s['menu'],s['count'],s['item'])!=('stock-submenu',3,item):
                    raise RuntimeError('Unexpected source list')
                if item==targets[name]: break
            selected=True
            d.cmd(4,ACTIONS['enter'])
    except OSError:
        if not selected: raise
    # A change in the USB audio profile can remove the original HID handle.
    until=time.monotonic()+10
    last=None
    while time.monotonic()<until:
        time.sleep(.65)
        try:
            with Ditoo() as d:
                s=d.status()
                if lease and s['debug_ms']: d.cmd(2,0)
                last=s['usb']
                if s['menu']=='closed' and last==('1719' if name=='usb' else '171e'):
                    return dict(selected=name,menu_id=targets[name],usb_profile=last)
        except (OSError,RuntimeError): pass
    raise RuntimeError(f'Source change not confirmed, last USB profile {last}')

def main():
    parser=argparse.ArgumentParser(description='Ditoo 24020 D2US. Short local sessions, read-only discovery.')
    parser.add_argument('action',nargs='?',default='status',choices=[
      'status','watch','debug','hfp','wake','trace','screen','gpt','dot','source',*ACTIONS,'volume','playback','display','brightness',
      'clock','clock-msk','hour24','fahrenheit','hot','music','light','backlight','alarms','alarm','weather',
      'game','gamekey','score','timer','stopwatch','tool','sd','sdtrack','seek','sdmode','track','idle','packet'])
    parser.add_argument('args',nargs='*')
    a=parser.parse_args()
    if a.action=='source':
        if len(a.args)!=1: raise ValueError('source bt|sd|usb')
        print(json.dumps(source(a.args[0])))
        return
    with Ditoo() as d:
        if a.action=='watch':
            seconds=bounded(a.args[0] if a.args else 20,600,1)
            for _ in range(seconds):
                print(json.dumps(d.status()),flush=True)
                time.sleep(1)
        else:
            print(json.dumps(execute(d,a.action,a.args),indent=2,ensure_ascii=False))
if __name__=='__main__':
    try: main()
    except (OSError,ValueError,RuntimeError,IndexError,struct.error) as e:
        sys.exit(f'D2US: {e}')
