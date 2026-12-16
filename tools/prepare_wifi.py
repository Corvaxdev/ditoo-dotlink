"""Create the first Wi-Fi profile for an EMPTY 16 MiB S3 only. No USB access."""
import getpass
import io
import struct
import sys
import warnings
from pathlib import Path

from esp_idf_nvs_partition_gen import nvs_partition_gen as nvs


def build(ssid, password):
    if not 1 <= len(ssid) <= 32 or b'\x00' in ssid:
        raise ValueError('SSID must contain 1 to 32 bytes and no NUL')
    if not 8 <= len(password) <= 63 or b'\x00' in password:
        raise ValueError('Use a WPA2 passphrase of 8 to 63 bytes without NUL')
    # Matches struct Profile and the net0 fallback in DitooLive/main/Station.cpp.
    profile = struct.pack('<BB33s65s', 1, 0, ssid, password)
    capacity, _ = nvs.check_size('0x17000')
    buf = io.BytesIO()
    handle = nvs.nvs_open(buf, capacity, nvs.Page.VERSION2)
    nvs.write_entry(handle, 'wifi2', 'namespace', '', '')
    nvs.write_entry(handle, 'net0', 'data', 'hex2bin', profile.hex())
    nvs.nvs_close(handle)
    image = buf.getvalue()
    if len(image) != 0x17000 or profile not in image:
        raise RuntimeError('Unexpected NVS layout')
    return image


def main():
    if not sys.stdin.isatty():
        raise SystemExit('Use an interactive console for Wi-Fi setup')
    warnings.simplefilter('error', getpass.GetPassWarning)
    dest = Path(__file__).resolve().parents[1] / 'local' / 'wifi-nvs.bin'
    if dest.exists():
        raise SystemExit('A local Wi-Fi image already exists. Refusing to overwrite it.')
    print('Empty S3 only. Never write this image over an existing NVS partition.')
    image = build(input('2.4 GHz SSID: ').encode(), getpass.getpass('WPA2 passphrase: ').encode())
    dest.parent.mkdir(exist_ok=True)
    with dest.open('xb') as output:
        output.write(image)
    print('Created local/wifi-nvs.bin. Private, unencrypted. Never share this file.')


if __name__ == '__main__':
    main()
