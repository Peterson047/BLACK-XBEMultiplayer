#!/usr/bin/env python3
"""Exercise the English TDM menu at 1280x720 with isolated native processes.

Uses explicit UI-test coordinates, temporary PKI and direct-IP metadata. General
LAN broadcast and playable input are outside this check. Review saved screenshots.
"""
import os
import sys
import json
import hashlib
import tempfile
import subprocess
import time
import selectors
import signal
import shutil
from pathlib import Path
from tdm_auth_check import ca, leaf, fingerprint

ROOT=Path(__file__).resolve().parent.parent

def run():
    os.chdir(ROOT)
    state={}
    try:
        root=Path.cwd();out=Path(tempfile.mkdtemp(prefix='menu-native-',dir=root/'out/tdm-validation'));pki=Path(tempfile.mkdtemp(prefix='tdm-ui-pki-'))
        state={'out':str(out),'pki':str(pki),'pids':[]};statepath=out/'processes.json'
        def save():statepath.write_text(json.dumps(state))
        save()
        authority=ca(pki,'authority');sk,sc=leaf(pki,'server',authority,'serverAuth');ck,cc=leaf(pki,'client',authority,'clientAuth')
        config=pki/'server.toml';config.write_text(f'''config_version=1
        [server]
        name="BLACK TDM LAN test"
        bind="0.0.0.0"
        port=1508
        mode="tdm"
        map=1
        capacity=8
        team_capacity=4
        [identity]
        certificate="{sc}"
        private_key="{sk}"
        client_ca="{authority[1]}"
        [admin]
        keys=[]
        ''')
        cconfig=pki/'client.toml';cconfig.write_text(f'''config_version=1
        [server]
        address="127.0.0.1"
        port=1508
        hostname="localhost"
        pin="{fingerprint(sc)}"
        [identity]
        certificate="{cc}"
        private_key="{ck}"
        ca="{authority[1]}"
        ''');state['client_config']=str(cconfig);save()
        def display(label):
         r,w=os.pipe();log=(out/(label+'-xvfb.log')).open('wb');process=subprocess.Popen(['Xvfb','-displayfd',str(w),'-screen','0','1280x720x24'],pass_fds=(w,),stdout=log,stderr=log,start_new_session=True);state['pids'].append(process.pid);save();os.close(w)
         with selectors.DefaultSelector() as selector:
          selector.register(r,selectors.EVENT_READ);assert selector.select(5)
         value=os.read(r,64).decode().strip();os.close(r);return ':'+value
        for role,args in [('server',['--tdm-session-server',str(config)]),('client',[])]:
         env={k:v for k,v in os.environ.items() if not k.startswith(('BLACK_COOP_','BLACK_PVP_','BLACK_TDM_'))};env['DISPLAY']=display(role)
         log=(out/(role+'.log')).open('wb');process=subprocess.Popen([str(root/'out/build/release/BLACK')]+args,cwd=root,env=env,stdout=log,stderr=log,start_new_session=True);state['pids'].append(process.pid);state[role+'_display']=env['DISPLAY'];save()
         if role=='server':
          for _ in range(180):
           if 'tdm_runtime: listening' in (out/'server.log').read_text(errors='replace'):break
           time.sleep(.2)
          else:raise RuntimeError('server not listening')
        time.sleep(12)
        subprocess.run(['import','-display',state['client_display'],'-window','root',str(out/'menu-initial.png')],check=True,timeout=10)
        
        
        s=state;out=Path(s['out']);env=dict(os.environ,DISPLAY=s['client_display'])
        def call(*args):return subprocess.run(['xdotool',*args],env=env,check=True,capture_output=True,text=True)
        def click(x,y):
         call('mousemove',str(x),str(y),'mousedown','1');time.sleep(.15);call('mouseup','1');time.sleep(.25)
        def capture(name):subprocess.run(['import','-display',s['client_display'],'-window','root',str(out/name)],check=True,timeout=10)
        wid=call('search','--name','BLACK').stdout.strip().splitlines()[-1];call('windowfocus',wid)
        favorites=Path.cwd()/'out/build/release/tdm-favorites.txt'
        if favorites.exists():
         (out/'favorites-original.txt').write_bytes(favorites.read_bytes());s['favorites_original']=str(out/'favorites-original.txt')
        else:s['favorites_original']=None
        s['favorites_path']=str(favorites);statepath.write_text(json.dumps(s))
        click(850,409);time.sleep(.6);capture('english-server-list.png')
        click(380,431)
        if not favorites.exists() or '127.0.0.1:1508' not in favorites.read_text():click(380,431)
        assert '127.0.0.1:1508' in favorites.read_text()
        click(470,455);call('type','--clearmodifiers','--delay','30',s['client_config']);time.sleep(.8);capture('english-identity.png')
        click(425,514)
        for _ in range(160):
         text=(out/'client.log').read_text(errors='replace')
         if 'tdm_client: assigned connection=' in text:break
         time.sleep(.2)
        else:raise RuntimeError('UI connection did not reach assignment')
        time.sleep(1);call('key','F10');time.sleep(.6);capture('english-connected.png')
        # F10 retains the identity configuration; reconnect creates a new channel.
        click(425,514)
        for _ in range(160):
         text=(out/'client.log').read_text(errors='replace')
         if text.count('tdm_client: assigned connection=')>=2:break
         time.sleep(.2)
        else:raise RuntimeError('UI reconnect did not reach a fresh assignment')
        time.sleep(.7);call('key','F10');time.sleep(.6);capture('english-reconnected.png')
        # Close F10, inspect the automatic spawn loadout, then exercise actual
        # keyboard chat controls and the permission-denied F8 presentation.
        click(880,624);time.sleep(.8);capture('spawn-loadout.png')
        call('key','Escape');time.sleep(.5)
        for key,message in [('y','UI global message'),('u','UI team message')]:
         call('key',key);time.sleep(.5);call('type','--clearmodifiers','--delay','100',message);call('key','Return')
         for _ in range(50):
          path=pki/'logs/social.jsonl'
          accepted=[json.loads(line) for line in path.read_text().splitlines()] if path.exists() else []
          if any(record.get('text')==message for record in accepted):break
          time.sleep(.2)
         else:
          capture('chat-timeout.png');raise AssertionError('keyboard chat did not reach server: '+message)
        capture('chat-attempt.png')
        chatlog=pki/'logs/social.jsonl'
        records=[json.loads(line) for line in chatlog.read_text().splitlines()] if chatlog.exists() else []
        assert [record['text'] for record in records if record['kind']=='chat']==['UI global message','UI team message'],records
        capture('chat-delivered.png')
        call('key','F8');time.sleep(.5);capture('admin-denied.png');call('key','Escape');time.sleep(.3)
        call('keydown','Tab');time.sleep(.4);capture('team-scoreboard.png');call('keyup','Tab')
        (out/'social.jsonl').write_text(chatlog.read_text())
        assert 'result=failed' not in text
        report={'passed':True,'scope':'English F10 UI, direct-IP server metadata, favorite save and authenticated connection/reconnection and keyboard global/team chat; does not homologate combat input or LAN broadcast',
        'assignments':[line for line in text.splitlines() if 'tdm_client: assigned connection=' in line],
        'favorite_saved':True,'keyboard_chat_logged':True,'binary_sha256':hashlib.sha256((Path.cwd()/'out/build/release/BLACK').read_bytes()).hexdigest()}
        (out/'report.json').write_text(json.dumps(report,indent=2)+'\n');print(json.dumps(report,indent=2))
    finally:
        for pid in reversed(state.get('pids',[])):
            try:os.killpg(pid,signal.SIGTERM)
            except ProcessLookupError:pass
        time.sleep(1)
        for pid in reversed(state.get('pids',[])):
            try:os.killpg(pid,signal.SIGKILL)
            except ProcessLookupError:pass
        if state.get('favorites_original'):
            shutil.copyfile(state['favorites_original'],state['favorites_path'])
        elif state.get('favorites_path'):
            Path(state['favorites_path']).unlink(missing_ok=True)
        if state.get('pki'):
            shutil.rmtree(state['pki'],ignore_errors=True)
        if state.get('out'):
            state['closed']=True
            (Path(state['out'])/'processes.json').write_text(json.dumps(state,indent=2)+'\n')
            print(state['out'])

if __name__=='__main__':
    run()
