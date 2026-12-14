"""Package the exact 24020 test-channel image plus a passive diagnostic hook.
This script never opens USB/Bluetooth and cannot flash a device.
"""
import pathlib,struct,hashlib,binascii,json
ROOT=pathlib.Path(__file__).resolve().parent
STOCK_SHA='35e327db254485c8652d119e9a875fb07caf43b4e13d935395889a9dee0f9a65'
CODE=0x60f; ENTRY=0x1c9000; TABLE=0x39a8c; STOCK_END=0x1c8250
VERSION='1.0.1'
def crc_code(code,end):
    crc=0
    for start,stop in [(0,0xa4),(0xa8,0xbc),(0xc0,0xcc),(0xd4,0xe4),(0xec,end)]:
        crc=binascii.crc_hqx(code[start:stop],crc)
    return crc
def u32(data,off):return struct.unpack_from('<I',data,off)[0]
def validate_stock(raw):
    if hashlib.sha256(raw).hexdigest()!=STOCK_SHA: raise ValueError('Only SHA-pinned official 24020 test image accepted')
    if binascii.crc_hqx(raw[:-4],0)!=u32(raw,len(raw)-4):raise ValueError('Package CRC mismatch')
    code=raw[CODE:-4]
    assert len(code)==STOCK_END
    assert u32(code,0xd0)&0xffffff==len(code)
    assert u32(code,0xe0)&0xffffff==0xa488
    assert crc_code(code,0xa488)==u32(code,0xbc)
    assert crc_code(code,len(code))==u32(code,0xcc)
    guards={
     0x11d08:'47d2000d59de82f8', # application gp initialization
     0x399aa:'a1f2a6388e055c1000f7', # dispatcher: opcode - 5
     0x399b8:'44f399c4380782024a000000', # exact jump table
     TABLE:'b6b20300', # opcode 0x37 previously exits without dispatch
     0x39014:'3bfffc  bc'.replace(' ',''), # response entry, detailed bytes pinned by whole SHA
     0x3b2b6:'ecdc', # shared dispatcher exit
     0x835d8:'3c0de377', # heap free-byte load
     0x866ac:'46040030b4009601dd9e', # Chip_Version read-only implementation
     0x2da48:'2e07791fdd9e', # USB presence getter
     0x2db02:'3e07791e2e07791e', # charge input cache store/read
     0x75a78:'2e577d01', # charge request cache
    }
    for at,expected in guards.items():
        if code[at:at+len(bytes.fromhex(expected))]!=bytes.fromhex(expected):
            raise ValueError(f'Guard failed at {at:#x}: '+code[at:at+len(bytes.fromhex(expected))].hex())
    return code,guards
def build(raw,extension):
    original,guards=validate_stock(raw)
    if not 16<len(extension)<0x7000:raise ValueError('Extension length invalid')
    assert extension[:8]==bytes.fromhex('040400598027a4b1')
    code=bytearray(original)
    code.extend(bytes(ENTRY-len(code)))
    code.extend(extension);code.extend(bytes(-len(code)%4))
    assert len(code)<0x1d0000
    struct.pack_into('<I',code,TABLE,ENTRY)
    size=len(code);struct.pack_into('<I',code,0xd0,size|((sum(size.to_bytes(3,'little'))&255)<<24))
    marker=crc_code(code[0x10000:],len(code)-0x10000)
    assert marker!=u32(original,0x100cc)
    struct.pack_into('<I',code,0x100cc,marker)
    struct.pack_into('<I',code,0xcc,crc_code(code,len(code)))
    assert crc_code(code,0xa488)==u32(original,0xbc)
    allowed=set(range(TABLE,TABLE+4))|set(range(0xcc,0xd4))|set(range(0x100cc,0x100d0))
    changes=[i for i in range(len(original)) if original[i]!=code[i]]
    assert all(i in allowed for i in changes)
    assert code[0x10000:TABLE]==original[0x10000:0x100cc]+code[0x100cc:0x100d0]+original[0x100d0:TABLE]
    result=bytearray(raw[:CODE]);struct.pack_into('<I',result,0x607,len(code)+4)
    result.extend(code);result.extend(struct.pack('<I',binascii.crc_hqx(result,0)))
    report={'status':'offline-built; not flashed; hardware-unverified','base_version':24020,'base_channel':'official test','base_sha256':STOCK_SHA,
      'diagnostic_build':VERSION,'sha256':hashlib.sha256(result).hexdigest(),'bytes':len(result),'code_bytes':len(code),
      'entry':hex(ENTRY),'extension_bytes':len(extension),'command':'37 44 32 34 52 01 OP 00',
      'transport':'BLE stock reply; stock USB has no diagnostic command bridge',
      'boot_used_length':hex(0xa488),'boot_crc':hex(u32(original,0xbc)),
      'boot_executable_bytes_preserved':True,'boot_header_changed_fields':['overall code CRC @0xcc','overall code length @0xd0'],
      'application_changed_ranges':[[hex(0x100cc),4],[hex(TABLE),4]],'existing_code_changed_byte_offsets':[hex(i) for i in changes],
      'guards':{hex(k):v for k,v in guards.items()},
      'capabilities':['chip silicon revision','free heap','GPIO inputs/outputs and enables','raw GPIO mux','cached power state'],
      'not_supported':['charger model identification','I2C scanning','USB reverse power','chip UID','flash identity','full backup'],
      'safety':'no GPIO/charge configuration writes, bus transactions, flash writes or boot-time callback in extension'}
    return bytes(result),report
if __name__=='__main__':
    raw=(ROOT.parent/'vendor-firmware/24020-test.MVA').read_bytes()
    image,report=build(raw,(ROOT/'build/diagnostic.bin').read_bytes())
    (ROOT/f'build/24020-diag-{VERSION}.EXPERIMENTAL.MVA').write_bytes(image)
    (ROOT/'build/manifest.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps(report,indent=2))
