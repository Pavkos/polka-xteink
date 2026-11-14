#!/usr/bin/env python3
"""First installation for an Xteink X4 Pro; --install explicitly enables USB writes."""
import argparse, hashlib, shutil, re, struct, subprocess, sys, tempfile, zlib
from datetime import datetime
from pathlib import Path

def payload(package, key):
    b = package.read_bytes()
    if len(b) < 389: raise ValueError("truncated package")
    magic, ver, size, digest = struct.unpack("<8s16sI32s", b[:60])
    version = ver.split(b"\0")[0].decode("ascii")
    if magic != b"POLKAX4P" or not re.fullmatch(r"(0|[1-9]\d{0,2})(\.(0|[1-9]\d{0,2})){2}", version):
        raise ValueError("not a Polka X4 Pro package")
    if b[60] not in range(8,73) or size != len(b)-133 or not 256<=size<=0x7e0000:
        raise ValueError("invalid package size")
    with tempfile.TemporaryDirectory() as temp:
        sig=Path(temp)/"signature"; sig.write_bytes(b[61:61+b[60]])
        subprocess.run(["openssl","dgst","-sha256","-verify",str(key),"-signature",str(sig)],input=b[:60],capture_output=True,check=True)
    app=b[133:]
    if hashlib.sha256(app).digest()!=digest or app[:1]!=b"\xe9" or app[12:14]!=b"\x09\x00" or app[32:36]!=bytes.fromhex("3254cdab"):
        raise ValueError("invalid ESP32-S3 application image")
    return version, app

def active_slot(table, ota):
    entries={name.partition(b"\0")[0]:(kind,sub,addr,size) for magic,kind,sub,addr,size,name,_ in struct.iter_unpack("<HBBII16sI",table) if magic==0x50aa}
    if len(ota)!=8192 or entries.get(b'otadata')!=(1,0,0xe000,0x2000) or entries.get(b'app0')!=(0,16,0x10000,0x7e0000) or entries.get(b'app1')!=(0,17,0x7f0000,0x7e0000):
        raise ValueError("unrecognized partition layout; nothing written")
    valid=[]
    for off in (0,4096):
        seq=struct.unpack_from("<I",ota,off)[0]; state,crc=struct.unpack_from("<II",ota,off+24)
        if seq not in (0,0xffffffff) and state not in (3,4):
            if state not in (0,1,2,0xffffffff) or zlib.crc32(ota[off:off+4],0xffffffff)&0xffffffff!=crc:
                raise ValueError("unrecognized OTA selection; nothing written")
            valid.append(seq)
    if not valid and ota[:32]!=b"\xff"*32 and ota[4096:4128]!=b"\xff"*32:
        raise ValueError("no bootable app selection")
    return (0x10000,0x7f0000)[(max(valid)-1)%2] if valid else 0x10000

def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("package",type=Path)
    ap.add_argument("--port",help="explicit ESP32-S3 USB JTAG port for the X4 Pro")
    ap.add_argument("--install",action="store_true",help="back up flash, write and verify the active app")
    ap.add_argument("--backup-dir",type=Path,default=Path.home()/"Polka-backups")
    a=ap.parse_args()
    key=Path(__file__).resolve().with_name("release-x4pro.pem")
    if not key.is_file(): key=Path(__file__).resolve().parents[1]/"src/polka/release-x4pro.pem"
    version,app=payload(a.package,key)
    print("Проверен пакет Полки",version,"для X4 Pro.",flush=True)
    if not a.port:
        if a.install: ap.error("--install требует явного --port")
        return
    from serial.tools import list_ports
    ports=[p for p in list_ports.comports() if p.device==a.port and p.vid==0x303a and p.pid==0x1001]
    if len(ports)!=1: raise ValueError("Указанный порт не является USB Serial/JTAG ESP32-S3. Извлеките том и выйдите из режима USB.")
    def tool(action,*args,after="no-reset"):
        subprocess.run([sys.executable,"-m","esptool","--chip","esp32s3","--port",a.port,"--before","usb-reset","--after",after,"-b","921600",action,*map(str,args)],check=True)
    with tempfile.TemporaryDirectory() as temp:
        temp=Path(temp); table=temp/"layout"; ota=temp/"ota"; image=temp/"app.bin"; image.write_bytes(app)
        try:
            tool("read-flash","0x8000","0x1000",table)
            tool("read-flash","0xe000","0x2000",ota)
            slot=active_slot(table.read_bytes(),ota.read_bytes())
            print("Активный раздел:",hex(slot),flush=True)
            if not a.install: return
            a.backup_dir.mkdir(mode=0o700,parents=True,exist_ok=True)
            if shutil.disk_usage(a.backup_dir).free<32*1024**2: raise ValueError("Для резервной копии требуется 32 МБ.")
            backup=a.backup_dir/("X4-Pro-"+datetime.now().strftime("%Y%m%d-%H%M%S-%f")+".bin")
            with backup.open("xb"): pass
            backup.chmod(0o600)
            tool("read-flash","0","0x1000000",backup)
            raw=backup.read_bytes()
            if len(raw)!=0x1000000 or raw[0x8000:0x9000]!=table.read_bytes() or raw[0xe000:0x10000]!=ota.read_bytes():
                raise ValueError("Резервная копия не прошла проверку. Записи не было.")
            side=backup.with_suffix(".sha256"); side.write_text(hashlib.sha256(raw).hexdigest()+"  "+backup.name+"\n")
            print("Резервная копия:",backup,flush=True)
            tool("write-flash",hex(slot),image)
            tool("verify-flash",hex(slot),image)
        finally:
            tool("read-mac",after="hard-reset")

if __name__=="__main__": main()
