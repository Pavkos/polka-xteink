"""Offline release helper. Only use on verified, matching application images."""
import argparse,base64,hashlib,json,re,struct,subprocess
from pathlib import Path
from cryptography.hazmat.primitives import hashes,serialization
from cryptography.hazmat.primitives.asymmetric import ec

def make_header(board, version, image, signer):
    tag = re.findall(b'CROSSPOINT-BOARD-V1:([a-z0-9_]+);', image)
    if not (65536 <= len(image) <= 0x640000 and image[0]==233 and set(tag)=={board.encode()}
            and struct.unpack_from('<H',image,12)[0]=={'x4':5,'metalio_eink4':9,'metalio_eink4_plus':32}[board]
            and version.encode()+b'\0' in image and image[23] == 1
            and hashlib.sha256(image[:-32]).digest()==image[-32:]):
        raise ValueError('Check the version, chip, board, image size and ESP hash trailer')
    if signer.stat().st_mode & 0o077: raise ValueError('Key permissions must be private')
    header=struct.pack('<8s20s24sI32s',b'PLK-OTA1',board.encode(),version.encode(),len(image),hashlib.sha256(image).digest())
    sig=subprocess.run(['openssl','dgst','-sha256','-sign',str(signer)],input=header,stdout=subprocess.PIPE,check=True).stdout
    key=serialization.load_pem_public_key(Path(__file__).with_name('release-key.pem').read_bytes())
    key.verify(sig,header,ec.ECDSA(hashes.SHA256()))
    return base64.b64encode(header+bytes([len(sig)])+sig.ljust(72,b'\0')).decode()

if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('directory',type=Path)
    p.add_argument('version')
    p.add_argument('--key',type=Path,required=True)
    args=p.parse_args()
    v=args.version
    if len(v)>23 or not re.fullmatch(r'(?:0|[1-9]\d{0,3})(?:\.(?:0|[1-9]\d{0,3})){2}-polka\.(?:0|[1-9]\d{0,3})',v,re.ASCII):
        raise ValueError('Expected X.Y.Z-polka.N')
    release={}
    for board,name in [('x4','X3-X4'),('metalio_eink4_plus','Metalio-EInk4-Plus'),('metalio_eink4','Metalio-EInk4')]:
        file=f'Polka-{name}-{v}.bin'
        binary=(args.directory/file).read_bytes()
        release[board]=dict(version=v,tag='c3-v'+v,file=file,size=len(binary),
                            manifest=make_header(board,v,binary,args.key))
    print('// Signed board releases. Generated offline by crosspoint/sign-ota.py.')
    print('export const readerReleases = '+json.dumps(release,indent=2)+';')
