"""Read D24R diagnostics via BLE. Never flashes, changes charge or writes GPIO.
Install dependency: python -m pip install bleak
Usage: python collect.py --address <own-BLE-address> --output report.json
       python collect.py --address ... --probe  (stock version only)
"""
import argparse,asyncio,datetime,json,pathlib,struct,sys
# Optional task-local dependencies; ordinary installations also work.
deps=pathlib.Path(__file__).resolve().parents[1]/'deps'
if deps.is_dir():sys.path.insert(0,str(deps))
WRITE='49535343-8841-43f4-a8d4-ecbe34729bb3'
NOTIFY='49535343-1e4d-4bd9-ba61-23c647249616'
MAGIC=0x52343244
class CollectionError(RuntimeError):
    def __init__(self,message,report):super().__init__(message);self.report=report
def envelope(payload,sequence):
    wire=b'\xfe\xef\xaa\x55'+struct.pack('<H',len(payload)+7)+struct.pack('>H',sequence)+b'\0\0\0'+payload
    return wire+struct.pack('<H',sum(wire[4:])&0xffff)
def parse_frame(frame):
    if len(frame)<9 or frame[0]!=1 or frame[-1]!=2:raise ValueError('Invalid frame')
    if struct.unpack_from('<H',frame,1)[0]+4!=len(frame):raise ValueError('Invalid frame length')
    if sum(frame[1:-3])&0xffff!=struct.unpack_from('<H',frame,len(frame)-3)[0]:raise ValueError('Invalid checksum')
    if frame[3]!=4:return None
    return frame[4],frame[5]==0x55,frame[6:-3]
def decode_report(data):
    if len(data)<24 or len(data)%4:raise ValueError('Invalid D24R length')
    w=struct.unpack('<'+'I'*(len(data)//4),data)
    if w[0]!=MAGIC or w[1]!=1 or w[4]!=24020:raise ValueError('Unknown D24R identity/schema')
    op,status=w[2:4]
    if status:raise ValueError('Diagnostic returned status '+str(status))
    sizes={0:56,1:80,2:48,3:56}
    if op not in sizes or len(data)!=sizes[op]:raise ValueError('Unexpected response size/opcode')
    if op==0:
        return 'info',{'diagnostic_build':w[6],'base_version':w[4],'silicon_revision':hex(w[7]),'global_pointer':hex(w[8]),
          'free_heap_bytes':w[9],'base_code_bytes':w[10],'boot_used_bytes':w[11],
          'chip_uid':None,'flash_identity':None,'charger_identity':None}
    if op==1:
        names=['input','output','input_enable','output_enable','analog_enable','pull_up','pull_down']
        return 'gpio',{port:dict(zip(names,[hex(v) for v in w[6+j*7:13+j*7]])) for j,port in enumerate(['A','B'])}
    if op==2:return 'pin_mux_raw',{hex(0x400100e8+i*4):hex(v) for i,v in enumerate(w[6:])}
    return 'power',{'native_level':w[6],'native_max_level':w[13], 'external_power_raw':w[7],
       'charge_input_raw':w[8],'battery_estimate_raw':w[9],'previous_estimate_raw':w[10],
       'charge_request_raw':w[11],'temperature_charge_request_raw':w[12],
       'note':'Cached, non-atomic snapshot. Raw estimates are not calibrated voltage/current.'}
async def collect(args):
    from bleak import BleakClient,BleakScanner
    report={'timestamp_utc':datetime.datetime.now(datetime.timezone.utc).isoformat(),'address':args.address,'flash_writes':False,'responses':[]}
    queue=asyncio.Queue();buffer=bytearray()
    def notification(_,raw):
        buffer.extend(raw)
        while len(buffer)>=3:
            if buffer[0]!=1:buffer.clear();return
            n=struct.unpack_from('<H',buffer,1)[0]+4
            if n<9 or n>1024:buffer.clear();return
            if len(buffer)<n:return
            frame=bytes(buffer[:n]);del buffer[:n]
            try:
                parsed=parse_frame(frame)
                if parsed is not None:queue.put_nowait(parsed)
            except ValueError:pass
    device=await BleakScanner.find_device_by_address(args.address,timeout=8)
    if device is None:raise RuntimeError('Device is not advertising BLE; close the Divoom app if it holds the connection.')
    async with BleakClient(device,timeout=12) as client:
        await client.start_notify(NOTIFY,notification)
        seq=0x500
        async def query(payload,diagnostic=False):
            nonlocal seq
            while not queue.empty():queue.get_nowait()
            seq+=1;wire=envelope(payload,seq)
            for i in range(0,len(wire),20):
                await client.write_gatt_char(WRITE,wire[i:i+20],response=True)
                await asyncio.sleep(.05)
            deadline=asyncio.get_running_loop().time()+5
            while asyncio.get_running_loop().time()<deadline:
                try:opcode,ack,data=await asyncio.wait_for(queue.get(),deadline-asyncio.get_running_loop().time())
                except TimeoutError:break
                report['responses'].append({'opcode':opcode,'ack':ack,'data_hex':data.hex()})
                if opcode!=payload[0] or not ack:continue
                if diagnostic:
                    if not data.startswith(b'D24R'):continue # stock ACK is not a diagnostic result
                    if len(data)<12 or struct.unpack_from('<I',data,8)[0]!=payload[6]:continue
                elif len(data)!=4:continue
                return data
            raise CollectionError('No valid diagnostic response' if diagnostic else 'No version response',report)
        version=await query(b'\x97\0')
        report['stock_version_reply']={'file_type':version[0],'version_u24':int.from_bytes(version[1:],'little')}
        if not args.probe:
            for op in range(4):
                key,value=decode_report(await query(b'\x37D24R\x01'+bytes([op,0]),True));report[key]=value
        await client.stop_notify(NOTIFY)
    return report
def main():
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('--address',required=True);p.add_argument('--output',type=pathlib.Path);p.add_argument('--probe',action='store_true');args=p.parse_args()
    try:report=asyncio.run(collect(args))
    except Exception as e:
        failure={'error':str(e),'flash_writes':False}
        if isinstance(e,CollectionError):failure['partial_report']=e.report
        if args.output:
            if args.output.exists():raise FileExistsError('Refusing to overwrite '+str(args.output))
            args.output.write_text(json.dumps(failure,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
        print(json.dumps(failure,ensure_ascii=False));return 1
    text=json.dumps(report,ensure_ascii=False,indent=2)
    if args.output:
        if args.output.exists():raise FileExistsError('Refusing to overwrite '+str(args.output))
        args.output.write_text(text+'\n',encoding='utf-8')
    print(text);return 0
if __name__=='__main__':raise SystemExit(main())
