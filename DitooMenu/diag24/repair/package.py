"""Build a device-specific Ditoo Pro Hardware24 image off device."""
import argparse, binascii, hashlib, io, json, pathlib, re, struct, sys, zipfile
ROOT=pathlib.Path(__file__).resolve().parent
sys.path.insert(0,str(ROOT.parent))
from build_package import build,crc_code,validate_stock,u32,CODE,STOCK_SHA
if not __debug__: raise RuntimeError("Package validation requires Python assertions")

BASE=ROOT.parents[1]/'vendor-firmware/24020-test.MVA'
BLOB=ROOT.parents[2]/'firmware/Ditoo-1.15.1.d2patch'
MARKER=b'D2PAIR'
PARTS=tuple("""back.bin cache_size.bin cache_zero.bin clear.bin dispatch.bin gain_mode.bin gain_send.bin game_allowed.bin game_default.bin game_switch.bin hf_ready.bin hot_next.bin hot_open.bin image.bin menu_priority.bin mic.bin model.bin present.bin pump.bin reconnect.bin repair.bin root.bin sco_rx.bin sco_tx_a.bin sco_tx_b.bin sco_tx_c.bin symbols.txt usb.bin usb_reply.bin usb_rx.bin usb_task.bin usb_tx.bin volume.bin""".split())

def pack(directory):
    io_file=io.BytesIO()
    with zipfile.ZipFile(io_file,'w') as archive:
        for name in PARTS:
            item=zipfile.ZipInfo(name,(2026,1,1,0,0,0))
            archive.writestr(item,(directory/name).read_bytes())
    return io_file.getvalue()

PATCH_SHA='6fef442d43be8763022c836241600b3723bef2e21393dc3471e8c6cc2a7e7dad'

def parts():
    raw=BLOB.read_bytes()
    if hashlib.sha256(raw).hexdigest()!=PATCH_SHA:
        raise ValueError('Unexpected public patch digest')
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        if sorted(archive.namelist())!=list(PARTS):
            raise ValueError('Invalid patch contents')
        return {name:archive.read(name) for name in PARTS}

def parse_address(value):
    if not re.fullmatch(r'[0-9a-fA-F]{2}(:[0-9a-fA-F]{2}){5}',value):
        raise ValueError('Use the Bluetooth address printed by BTADDR')
    addr=bytes.fromhex(value.replace(':',''))
    if addr in (MARKER,bytes(6),bytes([255])*6):
        raise ValueError('Reserved address')
    return addr

def address_slot(data):
    syms={name:int(addr,16) for addr,_,name in (row.split() for row in
          data['symbols.txt'].decode('ascii').splitlines() if len(row.split())==3)}
    offset=syms['bridge_addr']-0x1c8300
    usb=data['usb.bin']
    if offset<0 or usb.count(MARKER)!=1 or usb[offset:offset+6]!=MARKER:
        raise ValueError('Incorrect address slot')
    return offset

def assemble(stock, address, data):
    if len(address)!=6 or address in (MARKER,bytes(6),bytes([255])*6):
        raise ValueError('Missing Bluetooth binding')
    offset=address_slot(data)
    original,_=validate_stock(stock)
    raw,report=build(stock,data['repair.bin'])
    code=bytearray(raw[CODE:-4])
    usb=bytearray(data['usb.bin'])
    usb[offset:offset+6]=address
    assert len(original)<=0x1c8300 and 0<len(usb)<=0xd00
    assert not any(code[0x1c8300:0x1c9000])
    code[0x1c8300:0x1c8300+len(usb)]=usb
    patches={'clear':(0x3912c,'0403005b'),'pump':(0x397d8,'3a6fa8bc'),
             'dispatch':(0x398c0,'3a6fa4bc'),'image':(0x43156,'49016085'),
             'back':(0x544fc,'46000179580007b8'), 'present':(0x5464c,'49010638'),
             'root':(0x546a0,'46000179580007b8'),
             'volume':(0x15e750,'348e0300'),
             'cache_size':(0x75178,'44000310'), 'cache_zero':(0x751b2,'44200310'),
             'usb_rx':(0x799c2,'49fd8c23'), 'usb_tx':(0x799e0,'49008a17'),
             'usb_reply':(0x38ef8,'3a6fb0bc'), 'usb_task':(0x475f0,'49001748')}
    patches.update(game_allowed=(0x5270a,'e6d1e90a'),game_default=(0x5271e,'84c1'),
                   game_switch=(0x52a0c,'49ffffca'))
    voice_patches={
        'menu_priority':(0x3b7e2,'02808001','wake_priority_entry'),
        'hot_open':(0x52ea8,'49ffb1ee','limited_gallery'),
        'hot_next':(0x52e16,'49ffb237','limited_gallery'),
        'gain_mode':(0x23a18,'49ff9c30','dot_volume_mode'),
        'gain_send':(0x135b0,'49080671','dot_send_gain'),
        'reconnect':(0x7e016,'49044199','dot_link_busy'),
        'hf_ready':(0x14d0c,'2e005228','hf_ready'),
        'mic':(0x22b80,'490278ae','observe_mic'),
        'sco_rx':(0x7d570,'4be00801','observe_rx'),
        'sco_tx_a':(0x13880,'49080527','observe_tx'),
        'sco_tx_b':(0x138c8,'49080503','observe_tx'),
        'sco_tx_c':(0x139f4,'4908046d','observe_tx'),
    }
    patches.update({k:v[:2] for k,v in voice_patches.items()})
    for name,(at,guard) in patches.items():
        width=len(bytes.fromhex(guard))
        assert original[at:at+width].hex()==guard
        replacement=data[name+'.bin']
        assert len(replacement)==width
        code[at:at+width]=replacement
    # Verify linked addresses, menu links, frame data bounds and every stock menu record.
    syms={name:int(addr,16) for addr,_,name in (row.split() for row in
          data['symbols.txt'].decode('ascii').splitlines() if len(row.split())==3)}
    root=syms['dot_root']
    page=syms['dot_page']
    assert syms['diagnostic_entry']==0x1c9000 and syms['stock_present']==0x752bc
    assert all(0x1c9000<=syms[name]<len(code) for name in ('dot_present','dot_root','dot_page','rgb','tile','status'))
    assert code[0x75178:0x7517c].hex()=='44003320' and code[0x751b2:0x751b6].hex()=='44203320'
    assert original[0x22b78:0x22b80].hex()=='001010098007fe54'
    assert 'wake_block' in syms and 'wake_tick' in syms
    # The 14 removed game IDs share 13 initializers. Tank follows the last
    # one. Pin the region, boundaries, all direct calls and stock dispatch.
    lo,hi=0x5743c,0x5e660
    assert hashlib.sha256(original[lo:hi]).hexdigest()=='98b900bb8a6ddf2cc2478b747e1b8b0650672152b714dfd33c25bd59a2f80944'
    assert original[lo-4:lo]==original[hi-4:hi]==bytes.fromhex('dd9e9200')
    assert original[0x17a958:].startswith(b'divoom_disp_game_tank_init')
    assert original[0x52648:0x52650].hex()=='800249006a898020'
    assert code[0x5270a:0x5270e].hex()=='5a600f0b' and code[0x5271e:0x52720].hex()=='84cf'
    assert code[0x52a0c:0x52a10].hex()=='48000008'
    assert syms['stock_gallery']==0x49284
    launch=struct.unpack_from('<18I',original,0x52574)
    assert launch[15:17]==(0x52648,0x52652)
    removed=tuple(range(1,15))+(17,)
    calls={launch[k]+2 for k in removed}
    assert len(calls)==13
    def incoming(buf):
        return {i for i in range(0,0x155f00,2)
                if not lo<=i<hi and buf[i] in (0x48,0x49)
                and lo<=i+int.from_bytes(buf[i+1:i+4],'big',signed=True)*2<hi}
    assert incoming(original)==calls
    for k in removed:
        struct.pack_into('<I',code,0x52574+4*k,launch[16])
    for i in calls:
        assert 0x525bc<=i<0x52648 and original[i]==0x49
        struct.pack_into('>I',code,i,0x48000000|((launch[16]-i)//2))
    assert not incoming(code)
    assert code[hi:0x5fbd4]==original[hi:0x5fbd4]
    model=data['model.bin']
    model_at=syms['example']
    assert model_at==0x57440 and model==bytes(24)  # No test recordings.
    assert 'wake_pull' in syms and 'wake_exchange' in syms
    code[lo:hi]=bytes([255])*(hi-lo)
    code[model_at:model_at+len(model)]=model
    game_ranges=[(lo,hi-lo)]+[(0x52574+4*k,4) for k in removed]+[(i,4) for i in sorted(calls)]
    for patch,symbol in [('usb_rx','debug_receive'),('usb_tx','debug_send'),('usb_reply','debug_reply'),('usb_task','debug_pump')]:
        site=patches[patch][0]
        target=syms[symbol]
        assert 0x1c8300<=target<0x1c8300+len(usb)
        instruction=0x48000000 if patch=='usb_reply' else 0x49000000
        assert code[site:site+4]==struct.pack('>I',instruction|((target-site)//2))
    for site,guard,target in voice_patches.values():
        assert 0x1c8300<=syms[target]<len(code)
        assert code[site:site+4]==struct.pack('>I',0x49000000|((syms[target]-site)//2))
    assert syms['stock_meter']==0x71cdc and syms['stock_sco_send']==0x1142ce
    assert syms['stock_link_busy']==0x106348
    assert syms['stock_send_gain']==0x114292
    assert original[0x135ac:0x135b4].hex()=='0003018c49080671'
    assert original[0x14bbc:0x14bc2].hex()=='84003c0fdd88'
    assert original[0x14bf0:0x14bf8].hex()=='2e07a5a749007708'
    assert original[0x17278:0x1727e].hex()=='3c0de955dd9e'
    assert original[0x23a1c:0x23a24].hex()=='5a0807103e67a5a8'
    assert original[0x23a3c:0x23a40].hex()=='3e67a5a7'
    assert original[0x31b58:0x31b64].hex()=='00208063ae8100208064ae87'
    assert original[0x106348:0x106354].hex()=='fc4184c0f08185293ea85574'
    assert original[0x7e01a:0x7e034].hex()=='c01746000181580009444906ba5c3e085238441007d049fca44a'
    assert original[0x15e740]==0x16 and syms['stock_menu_button']==u32(original,0x15e750)
    assert u32(code,0x15e750)==syms['dot_volume_key']
    assert 0x1c8300<=syms['dot_volume_key']<0x1c8300+len(usb)
    assert syms['stock_post_button']==0x77a80
    assert original[0x45268:0x4526c].hex()=='49ffff6c' and original[0x45274:0x45278].hex()=='49019406'
    assert original[0x77a86:0x77a8a].hex()=='49fcfb7f'
    for row,key,msg in [(1,0x16,0x7f56),(9,0x0c,0x7f57)]:
        assert struct.unpack_from('<3H',original,0x17f600+row*10+2)==(key,key,key)
        assert struct.unpack_from('<H',original,0x15b14c+row*10+2)==(msg,)
    assert syms['native_cpu_hz']==0x120d8 and syms['native_sys_hz']==0x12144
    assert original[0x1067e:0x10682].hex()=='3e4853a8'
    assert original[0x120d8:0x120e2].hex()=='3a6f98bceff846040021'
    assert original[0x12144:0x1214e].hex()=='3bfffcbceff449ffffc7'
    assert original[0x84c02:0x84c06].hex().endswith('9300')
    assert u32(original,0xb4)==u32(original,0x100b4)==0x1f0000
    # Preserve the known glyphs without requiring obsolete firmware images.
    art_sha={
        'tile': '8b54557f884137f46ff2c6f1e92090cd344757902a8f09f4c170143813bee03c',
        'status': '60107e19be28020946bbb829d6ab2ed3d814d7df4708feb9e0b03c4b39e0bc74',
        'sound': 'ffc04bebb5c670f78a5d56e17a5d499a2476a81421d9e7ff93fb995e51b0066a',
        'battery': 'c2d8ad5b79bd12a3453b51db28cfc6e19ab45bf54f497bf9ee2d54b600b1bf2c',
        'mic_icon': '77640b0202483e3288fba1aa08fd3be4bbfc7798e3a57bdde52cfb9d5dbfd38a',
    }
    for name in ('tile','status','sound','battery','mic_icon'):
        start=syms[name]
        assert 0x1c9000<=start<=len(code)-128
        art=code[start:start+128]
        assert all(v>>4<=9 and v&15<=9 for v in art)
        assert hashlib.sha256(art).hexdigest()==art_sha[name]
    for at in (0x544fc,0x546a0):
        assert code[at:at+8]==struct.pack('>II',0x46000000|(root>>12),0x58000000|(root&4095))
    assert code[0x5464c:0x54650]==struct.pack('>I',0x49000000|((syms['dot_present']-0x5464c)//2))
    for slot,index,child in [(1,0,0x179968),(2,2,0x179928),(3,3,0),(4,4,0x1798f8)]:
        record=0x1797b8+index*16
        assert code[root+16*slot:root+16*slot+16]==original[record:record+12]+struct.pack('<I',child)
    assert [code[i] for i in range(0x179928,0x179968,16)]==[9,10,11,29]
    assert [code[i] for i in range(0x1798f8,0x179918,16)]==[28,29]
    test=syms['dot_test']
    mic=syms['dot_mic_test']
    call=syms['dot_call']
    for record,node_id,child in ((root,30,page),(page,31,call),(call,37,page),(page+16,32,test),(page+32,33,root),(page+48,35,mic),(mic,36,page),(test,34,page)):
        assert code[record:record+16]==struct.pack('<H',node_id)+original[0x1797ca:0x1797d4]+struct.pack('<I',child)
    for end in (root+80,page+64,test+16,mic+16,call+16):
        assert code[end:end+16]==original[0x179808:0x179818]==bytes([29])+bytes(15)
    assert 0x1ca < (len(code)+4095)//4096 <= 0x1d0
    struct.pack_into('<I',code,0x100cc,crc_code(code[0x10000:],len(code)-0x10000))
    assert u32(code,0x100cc) !=u32(original,0x100cc)
    struct.pack_into('<I',code,0xcc,crc_code(code,len(code)))
    assert crc_code(code,0xa488)==0x35b9
    allowed=set(range(0xcc,0xd4))|set(range(0x100cc,0x100d0))|set(range(0x39a8c,0x39a90))
    for at,guard in patches.values():allowed.update(range(at,at+len(bytes.fromhex(guard))))
    for at,width in game_ranges:allowed.update(range(at,at+width))
    assert all(i in allowed for i in range(len(original)) if original[i]!=code[i])
    assert len(code)<0x1d0000
    result=bytearray(raw[:CODE]);result.extend(code);result.extend(struct.pack('<I',binascii.crc_hqx(result,0)))
    assert 0x1c8300<=syms['dot_call_flow']<0x1c8300+len(usb)
    assert len(result)==CODE+len(code)+4
    assert crc_code(code[0x10000:],len(code)-0x10000)==u32(code,0x100cc)
    assert crc_code(code,len(code))==u32(code,0xcc)
    return bytes(result)

def verified_kind(raw,stock_path=BASE):
    if hashlib.sha256(raw).hexdigest()==STOCK_SHA:
        validate_stock(raw)
        return 'official-24020-test'
    data=parts()
    position=CODE+0x1c8300+address_slot(data)
    expected=assemble(stock_path.read_bytes(),raw[position:position+6],data)
    if raw!=expected:
        raise ValueError('Image differs from the verified patch and stock combination')
    return 'menu-1.15.1'

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock',type=pathlib.Path,default=BASE)
    parser.add_argument('--bridge',help='local result of BTADDR')
    parser.add_argument('--out',required=True,type=pathlib.Path)
    parser.add_argument('--export-patch',action='store_true',help='use locally compiled binary sections only')
    args=parser.parse_args()
    if args.export_patch:
        if args.bridge or args.out.suffix!='.d2patch':parser.error('Export to a new .d2patch file without a binding')
        payload=pack(ROOT/'build')
    else:
        if not args.bridge or args.out.suffix.lower()!='.mva':
            parser.error('Supply --bridge and a new output file with .MVA extension')
        payload=assemble(args.stock.read_bytes(),parse_address(args.bridge),parts())
    with args.out.open('xb') as f:f.write(payload)
    print('bytes',len(payload),'sha256',hashlib.sha256(payload).hexdigest())

if __name__=='__main__':main()
