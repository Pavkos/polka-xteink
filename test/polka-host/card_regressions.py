#!/usr/bin/env python3
"""Card ownership, offline dates and legacy position-echo regressions. Run after build.sh."""
import os,time,tempfile,json,subprocess
from pathlib import Path
here=Path(__file__).resolve().parent; exe=here/'out/polka-host'
with tempfile.TemporaryDirectory() as tmp:
 sd=Path(tmp); d=sd/'.system/polka';d.mkdir(parents=True); f=sd/'Books/Test.epub';f.parent.mkdir();f.write_bytes(bytes(range(256))*32);t=int(time.time());env=dict(os.environ,POLKA_SD=str(sd),POLKA_WIFI='off',POLKA_NOW=str(t))
 def run(*args):return json.loads(subprocess.check_output([str(exe),*args],env=env))
 def put(n,obj):(d/(n+'.json')).write_text(json.dumps(obj))
 def ok(name,val):assert val,name;print('PASS',name)
 put('config',{'token':'TEST','card':19});book='/Books/Test.epub';key=run('id',book)['id']
 echo={'p':book,'ra':t,'t':t,'st':t-800,'recent_at':t-800,'from':'xteink','pc':0.000687,'sp':2,'fr':0,'recent_pc':0.517257}
 put('books',{key:echo});out=run('open',book,'preview');ok('legacy discarded beginning recovers last card position',out['taken'] and out['spine']==5)
 put('books',{key:{k:v for k,v in echo.items() if k!='from'}});out=run('open',book,'preview');ok('new intentional local rewind is not overridden',not out['taken'])
 put('books',{key:{'p':book,'pp':.517257,'ps':5,'pf':.65,'t':t,'pc':.000687,'st':t-800}});out=run('open',book);v=json.loads((d/'books.json').read_bytes())[key]
 ok('consuming remote checkpoint does not enqueue a false rewind',out['taken'] and v['pc']>.51 and v['st']==v['t'] and v['sp']==5)
 put('books',{key:{'p':book,'t':t-120,'pc':.000687,'recent_at':t,'recent_pc':.517257}});out=run('open',book);v=json.loads((d/'books.json').read_bytes())[key]
 ok('catalog-only anchor replaces primary and does not echo',out['taken'] and v['pc']>.51 and v['st']==t)
 tz=480
 def snapshot(card,stamp,off,week):return {'ok':True,'time':stamp,'timezone_minutes':off,'card':card,'reading':{'today_seconds':0,'week_seconds':week,'streak':0}}
 # Match the host's setting (mock timezone defaults to zero).
 import re
 hdr=(here/'stubs/state/SystemSetting.h').read_text()
 m=re.search(r'getTimeZoneOffsetMinutes\(\) const \{ return (-?\d+);',hdr)
 if m:tz=int(m.group(1))
 for label,card,stamp,off,expect in [('current account',19,t,tz,True),('wrong card',7,t,tz,False),('yesterday',19,t-24*3600,tz,False),('different timezone',19,t,tz+60,False)]:
  put('reading',snapshot(card,stamp,off,453)); r=run('reading');ok(label, r['ok']==expect)
