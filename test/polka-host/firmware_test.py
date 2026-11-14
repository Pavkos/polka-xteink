#!/usr/bin/env python3
"""Verify an actual release package with the MCU header parser and the public release key."""
import hashlib, subprocess, sys, tempfile
from pathlib import Path
pkg=Path(sys.argv[1]).read_bytes()
src=Path(__file__).resolve().parents[2]
version=pkg[8:24].split(b'\0',1)[0].decode('ascii')
prior=sys.argv[2] if len(sys.argv)>2 else '0.0.0'
with tempfile.TemporaryDirectory() as temp:
 d=Path(temp); check=d/'check'
 cpp='#include "polka/FirmwarePackage.h"\n#include <cstdio>\nint main(int n,char** v){unsigned char b[133];FILE* f=fopen(v[1],"rb");if(!f)return 1;size_t got=fread(b,1,sizeof(b),f);fseek(f,0,SEEK_END);auto size=ftell(f);fclose(f);uint32_t len=0;return got==sizeof(b)&&polka::firmware::decode(b,size,0x7e0000,len)&&polka::firmware::newer((const char*)b+8,v[2])?0:1;}'
 subprocess.run(['c++','-std=c++17','-x','c++','-','-I'+str(src/'src'),'-o',str(check)],input=cpp.encode(),check=True)
 def accepted(blob,current):
  path=d/'candidate';path.write_bytes(blob)
  if subprocess.run([str(check),str(path),current]).returncode:return False
  h=blob[:60]; sig=blob[61:61+blob[60]]; (d/'sig').write_bytes(sig)
  rv=subprocess.run(['openssl','dgst','-sha256','-verify',str(src/'src/polka/release-x4pro.pem'),'-signature',str(d/'sig')],input=h,capture_output=True)
  return rv.returncode==0 and hashlib.sha256(blob[133:]).digest()==blob[28:60]
 def flip(blob,at):return blob[:at]+bytes([blob[at]^1])+blob[at+1:]
 tests=[('valid signature, digest, model and newer version',pkg,prior,True),
        ('same version',pkg,version,False),('downgrade',pkg,'999.999.999',False),
        ('another board',flip(pkg,6),prior,False),('renamed raw ESP application',pkg[133:],prior,False),
        ('wrong payload digest',flip(pkg,len(pkg)-2),prior,False),
        ('signature from wrong header',flip(pkg,65),prior,False),
        ('truncated data',pkg[:-40],prior,False),('extra trailing data',pkg+b'!',prior,False),
        ('incomplete version',pkg[:8]+b'v'+pkg[9:],prior,False)]
 for name,data,cur,want in tests:
  assert accepted(data,cur)==want,name
  print('PASS',name)
