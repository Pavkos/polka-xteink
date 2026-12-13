from http.server import HTTPServer,BaseHTTPRequestHandler
from pathlib import Path
from threading import Thread
from tempfile import TemporaryDirectory
from subprocess import check_output
import os,json,sys,time
BIN=Path(sys.argv[1] if len(sys.argv)>1 else 'out/polka-host').resolve()
events=[]
now=int(time.time())-7200
ok=200
mode=''
class Server(BaseHTTPRequestHandler):
 def do_POST(self):
  body=json.loads(self.rfile.read(int(self.headers.get('Content-Length','0'))) or b'{}')
  events.append((self.path,len(body.get('sessions',[])),len(body.get('positions',[])),len(body.get('books',{}).get('list',[]))))
  reply={'ok':ok==200,'time':now,'positions':[],'inbox':[]}
  if mode=='append':
   with journal.open('a') as stream: stream.write(make(5))
  if mode in ['repeated','pages','interrupt']:
   if 'positions_after' not in body or mode=='repeated': reply['positions_next']='page2'
   elif mode=='interrupt': return self.respond({},503)
  self.respond(reply,ok)
 def do_GET(self):
  events.append((self.path,0,0,0))
  self.respond({'ok': True,'time':now,'card':20,'reading':{'today_seconds':180,'latest_reading_at':now},'inbox':[],'quotes':[]},200)
 def respond(self,d,status):
  b=json.dumps(d).encode()
  self.send_response(status);self.send_header('Content-Length',str(len(b)));self.end_headers();self.wfile.write(b)
 def log_message(self,*args):pass
srv=HTTPServer(('127.0.0.1',0),Server)
Thread(target=srv.serve_forever,daemon=True).start()
def host(*cmd):
 env=dict(os.environ,POLKA_SD=str(sd),POLKA_SERVER='http://127.0.0.1:'+str(srv.server_port),POLKA_NOW=str(now),POLKA_WIFI='off' if cmd[0]=='sleep-sync' else 'on')
 return json.loads(check_output([BIN,*cmd],env=env))
def report(label,cmd='sleep-sync'):
 events.clear(); res=host(cmd)
 print(label, res.get('synced',res.get('result')),len(events),events[:6], 'retained',journal.stat().st_size if journal.exists() else 0,'wifi', res.get('wifi_after'))
 return res
def read():
 book=sd/'Books/Test.epub';book.parent.mkdir(exist_ok=True)
 if not book.exists():book.write_bytes(bytes(range(256))*30)
 return host('read','/Books/Test.epub','Test','Author','90','41','42','7','600','1000')
with TemporaryDirectory() as tmp:
 sd=Path(tmp)
 d=sd/'.system/polka';d.mkdir(parents=True)
 cfg=d/'config.json';journal=d/'journal.jsonl'
 cfg.write_text(json.dumps({'token':'local-test','card':20,'auto':True,'sleep_quote':False}))
 read();result=report('first auto')
 assert result['wifi_after']=='off' and events[0][1]==1 and len(events)==2
 now+=100
 read();report('second boot +100s');assert not events and journal.exists()
 now+=720
 read();report('third boot +720s');assert len(events)==2 and events[0][1]==2
 now+=700
 read();ok=503;before=journal.read_bytes();report('offline 503');assert journal.read_bytes()==before
 now+=130
 read();report('another boot +130s, 503');assert not events
 ok=200
 report('manual immediate','sync');assert events[0][1]==2
 row={'b':'a'*32,'s':now-1000000,'e':now-999960,'p':1,'sec':40,'fp':15,'lp':20,'tp':1000}
 def make(i):
  return json.dumps(dict(row,s=row['s']+60*i,e=row['e']+60*i),separators=(',',':'))+'\n'
 raw=''.join(make(i) for i in range(9500))
 assert len(raw)>1048576
 journal.write_text(raw)
 sent=0
 while sent<9500:
  n=min(800,9500-sent)
  assert report('large journal','sync')['result']=='ok' and events[0][1]==n
  sent+=n
  assert (journal.read_text() if journal.exists() else '')==''.join(make(i) for i in range(sent,9500))
 damaged='{"unreadable":bad}\n'
 journal.write_text(make(0)+damaged+make(1))
 report('damaged row','sync')
 assert events[0][1]==2 and (d/'journal-recovery.jsonl').read_text()==damaged
 oversized='x'*5000+'\n'
 journal.write_text(oversized)
 assert report('oversized row','sync')['result']!='ok' and not events and journal.read_text()==oversized
 journal.write_text(make(0))
 mode='append'
 report('concurrent append','sync')
 assert journal.read_text()==make(5)
 checkpoint=json.loads(cfg.read_text())['positions_since']
 now+=30
 for mode in ('repeated','interrupt'):
  assert report(mode,'sync')['result']!='ok'
  assert len(events)==2 and journal.read_text()==make(5)
  assert json.loads(cfg.read_text())['positions_since']==checkpoint
 mode='pages'
 journal.rename(d/'journal.previous')
 cfg.rename(d/'config.json.prev')
 assert report('recover, then fetch both pages','sync')['result']=='ok'
 assert events[0][1]==1 and events[1][0]=='/api/device/sync' and not journal.exists()
 assert json.loads(cfg.read_text())['positions_since']==now-1
srv.shutdown()
print('Journal, power and cursor checks passed')
