"""Build the ESP32 WebRTC peer alongside Arduino 3.3.12 without changing its HTTPS ABI."""
import os,subprocess,re,shutil,hashlib,concurrent.futures as cf
from pathlib import Path
w=Path(os.environ['SCRATCH'])
libs=Path(os.environ['LIBS'])
tool=Path(os.environ['ESPTOOLS'])
mbed=Path(os.environ['MBED'])
srtp=w/'esp_libsrtp'
peer=w/'esp_peer'
out=w/'rtcobj'
out.mkdir(exist_ok=True)
def exe(name): return str(tool/('xtensa-esp32-elf-'+name+'.exe'))
def invoke(args):
 p=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,encoding='utf-8',errors='replace')
 if p.returncode:raise RuntimeError(p.stdout[:2300])
 return p.stdout
# The two SSL configurations share libmbedcrypto and libmbedx509 only.
# Keep the Arduino HTTPS client and its 16K buffers untouched.
flags=[f'-ffile-prefix-map={w}=work',f'-ffile-prefix-map={libs}=libs','@'+str(libs/'flags'/'c_flags'),'@'+str(libs/'flags'/'defines'),'-iprefix',(libs/'include').as_posix()+'/',
       '@'+str(libs/'flags'/'includes'),'-I'+str(libs/'dio_qspi'/'include'),'-Os','-ffunction-sections','-fdata-sections',
       '-I'+str(peer/'include'),'-I'+str(peer/'src'),'-I'+str(srtp/'esp-port'),'-I'+str(srtp/'libsrtp'/'include'),
       '-I'+str(srtp/'libsrtp'/'crypto'/'include'),'-DHAVE_CONFIG_H','-I'+str(mbed/'library')]
dtls=['-DCONFIG_MBEDTLS_SSL_DTLS_SRTP=1','-DCONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN=1',
      '-DCONFIG_MBEDTLS_SSL_IN_CONTENT_LEN=4096','-DCONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN=2048']
# Build a project-local overlay, preserving the upstream registry files.
# Require the peer certificate to exactly match the fingerprint received over HTTPS.
h=(peer/'src/dtls_common.h').read_text()
needle='int dtls_srtp_handshake(dtls_srtp_t *dtls_srtp)'
assert h.count(needle)==1
pos=h.index('    if (ret == 0) {',h.index(needle))
extra="""    if (ret == 0) {
        const mbedtls_x509_crt* peer_cert = mbedtls_ssl_get_peer_cert(&dtls_srtp->ssl);
        extern int ditoo_verify_peer(const unsigned char*, size_t);
        if (!peer_cert || !ditoo_verify_peer(peer_cert->raw.p, peer_cert->raw.len))
            return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    }
"""
# Single-use, audio-only peer. Generate fresh credentials per boot, do not
# allocate the 4 KiB process-wide PEM cache. Advertise the actual SRTP policy.
h=h[:pos]+extra+h[pos:]
assert h.count('#define DTLS_SIGN_ONCE')==1
h=h.replace('#define DTLS_SIGN_ONCE','#undef DTLS_SIGN_ONCE')
h,n=re.subn(r'static const mbedtls_ssl_srtp_profile default_profiles\[\] = \{[^}]*\};',
    'static const mbedtls_ssl_srtp_profile default_profiles[] = { MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80, MBEDTLS_TLS_SRTP_UNSET };',h)
assert n==1
# No SCTP, no renegotiation. After peer validation and key export the RTP
# flows own independent authenticated SRTP contexts. Reclaim handshake RAM
# for Bluetooth. A new call always creates a fresh peer.
pos=h.index('    return ret;',h.index('mbedtls_ssl_get_dtls_srtp_negotiation_result(',h.index(needle)))
h=h[:pos]+"""    if (ret == 0) {
        if (!dtls_srtp->srtp_in || !dtls_srtp->srtp_out ||
            dtls_srtp_negotiation_result.MBEDTLS_PRIVATE(chosen_dtls_srtp_profile)
               != MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80)
            return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
        mbedtls_ssl_free(&dtls_srtp->ssl);
        mbedtls_ssl_init(&dtls_srtp->ssl);
        mbedtls_ssl_config_free(&dtls_srtp->conf);
        mbedtls_ssl_config_init(&dtls_srtp->conf);
        mbedtls_x509_crt_free(&dtls_srtp->cert);
        mbedtls_x509_crt_init(&dtls_srtp->cert);
        mbedtls_pk_free(&dtls_srtp->pkey);
        mbedtls_pk_init(&dtls_srtp->pkey);
    }
"""+h[pos:]
for fun in ('dtls_srtp_write','dtls_srtp_read','dtls_srtp_handshake'):
    pos=h.index('{',h.index('int '+fun+'('))+1
    h=h[:pos]+'\n    if(dtls_srtp->state==DTLS_SRTP_STATE_CONNECTED)return '+('0' if fun=='dtls_srtp_read' else 'MBEDTLS_ERR_SSL_BAD_INPUT_DATA')+';\n'+h[pos:]
(out/'dtls_common.h').write_text(h)
c=(peer/'src/dtls_srtp.c').read_text()
# The local loopback peer also requests a client certificate. Both roles
# require the exact SHA-256 pin checked above before accepting any media.
assert c.count('if (dtls_srtp->role == DTLS_SRTP_ROLE_CLIENT) {')==1
c=c.replace('if (dtls_srtp->role == DTLS_SRTP_ROLE_CLIENT) {','{')
c=c.replace('MBEDTLS_SSL_ANTI_REPLAY_DISABLED','MBEDTLS_SSL_ANTI_REPLAY_ENABLED')
(out/'dtls_srtp.c').write_text(c)
srtpfiles=[srtp/f for f in re.findall(r'(?m)^\s*(libsrtp/[\w./]+\.c)\s*$',(srtp/'CMakeLists.txt').read_text())]
assert len(srtpfiles)>12
corefiles=list((mbed/'library').glob('ssl*.c'))+[mbed/'library/debug.c']
allfiles=[(f,'core') for f in corefiles]+[(out/'dtls_srtp.c','dtls')]
allfiles+=[(f,'rtp') for f in srtpfiles]+[(f,'peer') for f in (peer/'src').rglob('*.c') if not f.name.startswith('dtls_srtp')]
def obj(f,kind):return out/(kind+'_'+f.stem+'.o')
def compile_one(item):
 f,kind=item
 o=obj(f,kind)
 opt=flags+(dtls if kind in ('core','dtls') else [])
 invoke([exe('gcc'),*opt,'-c',str(f),'-o',str(o)])
with cf.ThreadPoolExecutor(8) as pool:list(pool.map(compile_one,allfiles))
single=[str(obj(f,k)) for f,k in allfiles if k=='core']
names=set()
for line in invoke([exe('nm'),'-g','--defined-only',*single]).splitlines():
 m=re.match(r'^[0-9a-fA-F]+\s+[A-Z]\s+(\w+)$',line)
 if m:names.add(m[1])
assert 'mbedtls_ssl_conf_dtls_srtp_protection_profiles' in names
remap=out/'map.txt'
remap.write_text(''.join(n+' dotrtc_'+n+'\n' for n in sorted(names)))
objects=[]
for f,k in allfiles:
 o=obj(f,k)
 if k in ('core','dtls'):
  invoke([exe('objcopy'),'--redefine-syms='+str(remap),str(o)])
 objects.append(str(o))
invoke([exe('ar'),'rcs',str(w/'libdotrtc.a'),*objects])
print('RTC objects',len(objects),'separate DTLS symbols',len(names))
