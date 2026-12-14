"""Windows application-only updater for the pinned Ditoo 24020 images.
Default: offline plan. --write performs a real erase/write. Does not write bootloader.
Recovery requires --recover-path matching the exact HID path from this run's log.
"""
import argparse
import binascii
import ctypes
from ctypes import wintypes
import datetime
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT.parent / 'deps'))
from build_package import crc_code, u32

APP_DESCRIPTOR = '0600ff0aaa55a1010901150026ff00750896000181020901150026ff00750896000191020901150026ff0075089508b102c0'
BOOT_DESCRIPTOR = '0600ff0a55aaa1010901150026ff00750896000181020901150026ff00750896000191020901150026ff0075089501b102c0'
from repair.package import verified_kind, BASE
EXPECTED_SERIAL = os.environ.get('DITOO_USB_SERIAL','').strip()
EXPECTED_LOCATION = os.environ.get('DITOO_USB_LOCATION','').strip()
REPORT = 256
BLOCK = 4096
APP_START = 0x10000

def prepare(path, force=False, stock=BASE):
    raw = path.read_bytes()
    sha = hashlib.sha256(raw).hexdigest()
    kind = verified_kind(raw,stock)
    if binascii.crc_hqx(raw[:-4], 0) != u32(raw, len(raw)-4):
        raise ValueError('MVA CRC invalid')
    code = raw[0x60f:-4]
    if u32(code, 0xd0) & 0xffffff != len(code) or len(code) >= 0x1d0000:
        raise ValueError('Invalid code bounds')
    if u32(code, 0xe0) & 0xffffff != 0xa488 or u32(code, 0xbc) != 0x35b9:
        raise ValueError('Unexpected bootloader')
    if crc_code(code, 0xa488) != 0x35b9 or crc_code(code, len(code)) != u32(code, 0xcc):
        raise ValueError('Code CRC invalid')
    app = code[APP_START:]
    blocks = (len(app)+BLOCK-1)//BLOCK
    metadata = bytearray(REPORT)
    metadata[:4] = b'cxxx'
    marker = u32(code, APP_START+0xcc)
    # 24xxx compares both layout addresses in addition to the boot CRC:
    # 0x3886..0x389e, initialized from boot header 0xb0 and 0xd8 at
    # 0x4462..0x4496. Announce them without enabling const/config updates.
    for off, value in ((8,len(app)), (16,u32(code,0xb0)), (24,u32(code,APP_START+0xb8)),
                       (32,0xa488), (36,0x35b9), (44,u32(code,0xd8)),
                       (48,marker ^ (0xffffffff if force else 0))):
        struct.pack_into('<I', metadata, off, value)
    metadata[20] = code[0xff]
    metadata[52] = 2
    order = list(range(1, blocks)) + [0]
    plan = {'image':str(path),'sha256':sha,'image_kind':kind, 'application_bytes':len(app),
            'blocks':blocks, 'erase_start':hex(APP_START),'erase_end_exclusive':hex(APP_START+blocks*BLOCK),
            'bootloader_write':False, 'block_order':'1..N-1,0','force_marker':force,
            'metadata_first_56':metadata[:56].hex()}
    return app, bytes(metadata), order, plan

def command(name):
    result = bytearray(REPORT)
    result[:len(name)] = name
    if name == b'upinfo': result[8:10] = b'ok'
    return bytes(result)

def locations(boot=False, pid=0x1719):
    if pid not in (0x1719,0x171e): raise RuntimeError('Unexpected Ditoo USB profile')
    pattern = '^USB\\VID_0000&PID_2244\\' if boot else f'^USB\\VID_8888&PID_{pid:04X}\\'
    # The prefix is fixed, not user input; -like avoids regex escaping.
    prefix = pattern.removeprefix('^') + '*'
    script = "$x=@(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like '" + prefix + "' } | ForEach-Object { [pscustomobject]@{id=$_.InstanceId; locations=@((Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_LocationPaths -ErrorAction Stop).Data)} }); ConvertTo-Json -InputObject $x -Depth 4 -Compress"
    raw = subprocess.check_output(['pwsh.exe','-NoProfile','-NonInteractive','-Command',script], text=True, encoding='utf-8')
    rows = json.loads(raw)
    if len(rows) != 1 or EXPECTED_LOCATION not in rows[0]['locations']:
        raise RuntimeError('Device physical USB port mismatch: '+raw)
    return rows[0]

class ControlHid:
    def __init__(self,path):
        self.kernel = ctypes.WinDLL('kernel32',use_last_error=True)
        self.hid = ctypes.WinDLL('hid',use_last_error=True)
        self.kernel.CreateFileW.argtypes = [wintypes.LPCWSTR,wintypes.DWORD,wintypes.DWORD,ctypes.c_void_p,wintypes.DWORD,wintypes.DWORD,wintypes.HANDLE]
        self.kernel.CreateFileW.restype = wintypes.HANDLE
        self.kernel.CloseHandle.argtypes = [wintypes.HANDLE]
        for name in ('HidD_SetOutputReport','HidD_GetInputReport'):
            fn = getattr(self.hid,name)
            fn.argtypes = [wintypes.HANDLE,ctypes.c_void_p,wintypes.ULONG]
            fn.restype = ctypes.c_ubyte
        self.handle = self.kernel.CreateFileW(path.decode(),0xc0000000,3,None,3,0,None)
        if self.handle == ctypes.c_void_p(-1).value:
            raise ctypes.WinError(ctypes.get_last_error())
    def write(self, data):
        if len(data) != REPORT: raise ValueError('Expected 256 payload bytes')
        buf = ctypes.create_string_buffer(b'\0'+data,257)
        if not self.hid.HidD_SetOutputReport(self.handle,buf,257):
            raise ctypes.WinError(ctypes.get_last_error())
    def read(self):
        buf = ctypes.create_string_buffer(257)
        if not self.hid.HidD_GetInputReport(self.handle,buf,257):
            raise ctypes.WinError(ctypes.get_last_error())
        if buf.raw[0] != 0: raise RuntimeError('Unexpected report ID')
        return buf.raw[1:]
    def close(self):
        self.kernel.CloseHandle(self.handle)

class Log:
    def __init__(self):
        directory=ROOT/'runs'
        directory.mkdir(exist_ok=True)
        self.path=directory/(datetime.datetime.now().strftime('%Y%m%d-%H%M%S')+'-flash.jsonl')
        self.file=self.path.open('x',encoding='utf-8')
    def note(self,event,console=True,**values):
        item={'at_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'event':event,**values}
        line=json.dumps(item,ensure_ascii=False)
        self.file.write(line+'\n')
        self.file.flush()
        if console: os.fsync(self.file.fileno())
        if console: print(line,flush=True)

def run(args):
    app, metadata, order, plan = prepare(args.image,args.force or bool(args.recover_path),args.stock)
    if not args.write:
        print(json.dumps(plan,indent=2));return
    if not EXPECTED_SERIAL or not EXPECTED_LOCATION:
        raise RuntimeError('Set DITOO_USB_SERIAL and DITOO_USB_LOCATION for your own speaker')
    import hid
    log=Log();log.note('plan',**plan,log=str(log.path))
    erased=False;control=None;finished=False
    def apps():
        return [i for i in hid.enumerate(0x8888,0)
                if (i['product_id'],i['interface_number']) in ((0x1719,4),(0x171e,0))
                and i['manufacturer_string']=='Divoom' and i['usage_page']==0xff00]
    def boots(): return [i for i in hid.enumerate(0,0x2244) if i['vendor_id']==0]
    def descriptor(info,expected):
        dev=hid.device()
        try:
            dev.open_path(info['path'])
            if bytes(dev.get_report_descriptor()).hex()!=expected:raise RuntimeError('Unexpected HID descriptor')
        finally:dev.close()
    try:
        if args.recover_path:
            candidates=boots()
            if apps() or len(candidates)!=1 or candidates[0]['path'].decode()!=args.recover_path:
                raise RuntimeError('Recovery device mismatch')
            boot=candidates[0]
        else:
            original=apps()
            if len(original)!=1 or boots() or original[0]['serial_number']!=EXPECTED_SERIAL:
                raise RuntimeError('Need one expected Divoom application and no bootloader')
            info=original[0];descriptor(info,APP_DESCRIPTOR)
            if info['product_id']!=0x1719:
                raise RuntimeError('Select USB Audio for firmware entry on this 24020 unit')
            log.note('application_validated',path=info['path'].decode(),physical=locations(pid=info['product_id']))
            dev=hid.device();dev.open_path(info['path'])
            try:
                if dev.send_feature_report(b'\0\xaa'+bytes(7))!=9:raise RuntimeError('Short feature write')
                log.note('upgrade_armed')
                try:log.note('upgrade_reply',hex=bytes(dev.get_feature_report(0,9)).hex())
                except OSError as exc:log.note('upgrade_read_disconnected',error=str(exc))
            finally:dev.close()
            deadline=time.monotonic()+20;boot=None
            while time.monotonic()<deadline:
                found=boots()
                if len(found)==1:boot=found[0];break
                if len(found)>1:raise RuntimeError('Multiple bootloaders')
                time.sleep(.2)
            if boot is None:raise RuntimeError('Bootloader did not enumerate')
        if boot['usage_page']!=0xff00 or boot['usage']!=0xaa55:raise RuntimeError('Bootloader usage mismatch')
        descriptor(boot,BOOT_DESCRIPTOR)
        log.note('bootloader_validated',path=boot['path'].decode(),physical=locations(True))
        control=ControlHid(boot['path'])
        control.write(metadata)
        reply=control.read()
        log.note('metadata_reply',hex=reply.hex())
        if reply[:4]!=b'cxxx' or reply[8:12]!=b'\x55\xff\xff\xff':
            raise RuntimeError('Bootloader did not authorize application-only write; no erase sent')
        log.note('application_erase_start')
        erased=True
        started=time.monotonic()
        control.write(command(b'codedata'))
        # Windows synchronous HID control requests have short bus timeouts.
        # Allow initial erase to advance before the first queued report.
        time.sleep(1.0)
        for n,index in enumerate(order,1):
            block=app[index*BLOCK:(index+1)*BLOCK].ljust(BLOCK,b'\xff')
            for offset in range(0,BLOCK,REPORT):control.write(block[offset:offset+REPORT])
            ack=control.read()
            if ack[8]!=0x55:raise RuntimeError(f'Flash read-back rejected block {index}: {ack.hex()}')
            log.note('block_verified',console=(n==1 or n%50==0 or n==len(order)),ordinal=n,index=index,
                     offset=hex(APP_START+index*BLOCK),total=len(order),ack=ack[:12].hex())
        log.note('all_blocks_verified',seconds=round(time.monotonic()-started,3),blocks=len(order))
        control.write(command(b'upinfo'));finished=True
        log.note('finish_sent')
        control.close();control=None
        deadline=time.monotonic()+30
        while time.monotonic()<deadline:
            found=apps()
            if len(found)==1 and found[0]['serial_number']==EXPECTED_SERIAL:
                descriptor(found[0],APP_DESCRIPTOR)
                log.note('usb_complete',physical=locations(pid=found[0]['product_id']),sha256=plan['sha256'],blocks_verified=len(order),hardware_diagnostic_verified=False)
                return
            time.sleep(.3)
        raise RuntimeError('Normal application did not re-enumerate')
    except Exception as exc:
        log.note('error',error=repr(exc),erase_command_may_have_executed=erased,finish_sent=finished)
        if control and not erased:
            try:control.write(command(b'upinfo'));log.note('no_erase_exit_sent')
            except Exception as exit_exc:log.note('no_erase_exit_error',error=repr(exit_exc))
        raise
    finally:
        if control:control.close()
        log.file.close()

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image',type=Path)
    parser.add_argument('--stock',type=Path,default=BASE)
    parser.add_argument('--write',action='store_true')
    parser.add_argument('--force',action='store_true')
    parser.add_argument('--recover-path')
    run(parser.parse_args())
