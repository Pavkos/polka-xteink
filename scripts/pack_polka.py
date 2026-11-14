#!/usr/bin/env python3
"""Package a Polka X4 Pro OTA application. Input must be the app image, not merged flash."""
import argparse, hashlib, pathlib, re, struct, subprocess
p=argparse.ArgumentParser()
for n in ('version','image','key','out'): p.add_argument('--'+n,required=True)
a=p.parse_args(); root=pathlib.Path(__file__).resolve().parents[1]
if not re.fullmatch(r'(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2})){2}',a.version): p.error('invalid version')
if f'kVersion = "{a.version}"' not in (root/'src/polka/Polka.h').read_text(): p.error('image release must match source version')
image=pathlib.Path(a.image).read_bytes()
if len(image)<256 or len(image)>0x7e0000 or image[0]!=0xe9 or int.from_bytes(image[12:14],'little')!=9 or image[32:36]!=bytes.fromhex('3254cdab'): p.error('expected an ESP32-S3 application image')
pub=subprocess.check_output(['openssl','pkey','-in',a.key,'-pubout'])
if pub!=(root/'src/polka/release-x4pro.pem').read_bytes(): p.error('not the release key')
h=struct.pack('<8s16sI32s',b'POLKAX4P',a.version.encode(),len(image),hashlib.sha256(image).digest())
sig=subprocess.run(['openssl','dgst','-sha256','-sign',a.key],input=h,stdout=subprocess.PIPE,check=True).stdout
assert 8<=len(sig)<=72
pathlib.Path(a.out).write_bytes(h+struct.pack('B72s',len(sig),sig)+image)
