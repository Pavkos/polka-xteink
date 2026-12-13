from pathlib import Path
from tempfile import TemporaryDirectory
from subprocess import run
from hashlib import sha256
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives import hashes,serialization
from struct import pack
import re,sys
base=Path(__file__).resolve().parent
def check(folder,board,flag,chip,real=None):
 key=ec.generate_private_key(ec.SECP256R1())
 pub=key.public_key().public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo).decode()
 with TemporaryDirectory() as tmp:
  t=Path(tmp)
  root=Path(folder).resolve()/'src/network'
  for file in ['FirmwareBoardTag.cpp','FirmwareBoardTag.h','PolkaRelease.h','OtaUpdater.h','OtaUpdater.cpp','PolkaTrust.h']:
   data=(root/file).read_text()
   if file=='OtaUpdater.cpp':
    data=data[:data.index('// clang-format off')]+'#include "stubs.h"\n'+data[data.index('#include "FirmwareBoardTag.h"'):]
    data=re.sub('#include "(FirmwareFlasher|WifiPowerSaveGuard).h"','',data)
   if file=='PolkaTrust.h' and not real:data=re.sub('-----BEGIN PUBLIC KEY-----.*?-----END PUBLIC KEY-----\n',pub,data,flags=re.S)
   (t/file).write_text(data)
  (t/'BoardConfig.h').touch()
  ssl=Path('/opt/homebrew/opt/openssl@3')
  run(['clang++','-std=c++20','-fsanitize=address,undefined','-Wno-deprecated-declarations',f'-I{ssl}/include',f'-I{base}','-I.',f'-DFREEINK_DEVICE_{flag}=1',f'-DCHIP={chip}','-DCROSSPOINT_VERSION="2.1.0-polka.3"' if not real else '-DCROSSPOINT_VERSION="2.1.0-polka.2"',str(base/'main.cpp'),'FirmwareBoardTag.cpp',str(ssl/'lib/libcrypto.a'),'-o','check'],cwd=t,check=True)
  def exercise(case,meta,b):
   (t/'m').write_bytes(meta);(t/'i').write_bytes(b)
   run(['./check',case,'m','i'],cwd=t,check=True)
  if real:
   exercise('valid',Path(real+'.manifest').read_bytes(),Path(real+'.bin').read_bytes())
   print('PASS production update via host',board);return
  tag=b'CROSSPOINT-BOARD-V1:'+board.encode()+b';'
  b=bytearray(70000);b[0]=233;b[12]=chip;b[50:50+len(tag)]=tag
  def signed(raw=b,name=board,ver='2.1.0-polka.4',length=None):
   head=pack('<8s20s24sI32s',b'PLK-OTA1',name.encode(),ver.encode(),len(raw) if length==None else length,sha256(raw).digest())
   sig=key.sign(head,ec.ECDSA(hashes.SHA256()))
   return head+bytes([len(sig)])+sig.ljust(72,b'\0')
  m=signed()
  for case in ['valid','stale','timeout','redirect','slot','small','begin','write','drop','end','switch','unknown']:exercise(case,m,b)
  for case,v in [('same','2.1.0-polka.3'),('older','2.1.0-polka.2'),('valid','2.1.0-polka.10'),('valid','2.2.0-polka.1'),('invalid','2.1.0-polka.04'),('invalid','2.1.0-rc')]:exercise(case,signed(ver=v),b)
  for meta in [m[:-1],m+b'1',m[:90]+bytes([m[90]^1])+m[91:],signed(name='x4pro'),signed(length=0),signed(length=6553601),m[:56]+bytes(32)+m[88:]]:exercise('invalid',meta,b)
  for bad in [b[:-1],b+b'x',b[:-1]+b'3']:exercise('bad',m,bad)
  for bad in [b.replace(tag,b''),b.replace(tag,b'CROSSPOINT-BOARD-V1:x4pro;'),b'0'+b[1:],b[:12]+b'\x01'+b[13:]]:
   exercise('bad',signed(bad),bad)
  print('PASS 32 OTA cases',board)
if __name__=='__main__':
 if len(sys.argv)>1:check(sys.argv[1],sys.argv[2],sys.argv[3],int(sys.argv[4]),sys.argv[5])
 else:
  for args in [('c3','x4','X4',5),('c3','metalio_eink4','METALIO_EINK4',9),('plus','metalio_eink4_plus','METALIO_EINK4_PLUS',32)]:check(*args)
