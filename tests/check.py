"""Black-box checks. Python 3.12 and websockets 15 are test-only dependencies."""
import http.cookiejar
import os
import pathlib
import re
import secrets
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

from websockets.sync.client import connect
from websockets.exceptions import ConnectionClosed, InvalidStatus

root = pathlib.Path(__file__).resolve().parents[1]
exe = root / 'dist' / 'Priblizit.exe'
base = sys.argv[1] if len(sys.argv)>1 else 'http://127.0.0.1:18087'
port = urllib.parse.urlsplit(base).port
cookie = http.cookiejar.CookieJar()
opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(cookie))

def request(url, expected=200, **data):
    try:
        with opener.open(base+url, urllib.parse.urlencode(data).encode() if data else None, timeout=10) as r:
            assert r.status==expected
            return r.read()
    except urllib.error.HTTPError as e:
        if e.code!=expected:
            raise

def ws(key):
    return connect(base.replace('http','ws',1)+'/call', additional_headers={'Authorization':'Bearer '+key},
                   open_timeout=6, close_timeout=1, proxy=None)

def rejected(key, code):
    try:
        ws(key).close()
    except InvalidStatus as e:
        assert e.response.status_code==code, e
    else:
        raise AssertionError('key accepted')

def keys(html):
    return set(re.findall(r'<code>([0-9a-f]{32})</code>',html.decode()))

def check():
    landing=request('/')
    assert b'Download for Windows' in landing and b'class=btn href=/PriblizitSetup.exe' in landing
    installer=exe.with_name('PriblizitSetup.exe')
    if installer.exists() or base.startswith('https://'):
        assert request('/PriblizitSetup.exe')==installer.read_bytes()
    assert b'/superadmin' not in landing and b'/admin' not in landing
    assert b'Choose your name' in request('/admin')
    assert b'Sign in' in request('/superadmin')
    assert request('/Priblizit.exe')==exe.read_bytes()
    request('/superadmin/login',403,password='wrong')
    request('/superadmin/create',403,title='no')
    home=request('/superadmin/login',password=os.environ['PRIBLIZIT_ADMIN'])
    csrf=re.search(r'name=csrf value=(\w+)',home.decode()).group(1)
    request('/superadmin/create',403,csrf='bad',title='no')
    request('/superadmin/create',400,csrf=csrf,title='<b>')
    before=keys(home)
    names=['Test '+secrets.token_hex(4) for _ in range(2)]
    def create(name):
        return keys(request('/superadmin/create',csrf=csrf,title=name))
    first=create(names[0])
    k,=first-before
    k2,=create(names[1])-first
    def manage(key,act):
        return request('/superadmin/manage',key=key,csrf=csrf,act=act)
    try:
        rejected('0'*32,403)
        with ws(k) as a, ws(k) as b, ws(k2) as other:
            for c in [a,b,other]:
                c.send(b'NTest')
                assert c.recv(3)[:1]==b'W'
            assert a.recv(3)==b'N\1Test'
            assert b.recv(3)==b'N\0Test'
            a.send([b'V\xff\xd8',b'0'*65534])
            assert b.recv(3)==b'V\0\xff\xd8'+b'0'*65534
            b.send(b'A'+bytes(1280))
            assert a.recv(3)==b'A\1'+bytes(1280)
            other.send(b'H')
            assert other.recv(3)==b'H\0'
            with ws(k),ws(k):
                rejected(k,409)
            new,=keys(manage(k,'rotate'))-before-{k2}
            try:
                a.recv(3)
                raise AssertionError('session not disconnected')
            except ConnectionClosed:
                pass
            rejected(k,403)
            k=new
        print('Admin, room isolation, media framing, capacity and rotation passed', flush=True)
        args=[str(exe),'--probe']+([str(port)] if port else [])
        count=int(os.environ.get('PRIBLIZIT_PROBES','2'))
        assert 2 <= count <= 4
        probes=[subprocess.Popen(args,env=dict(os.environ,PRIBLIZIT_KEY=k)) for _ in range(count)]
        try:
            results=[p.wait(timeout=25) for p in probes]
            assert results==[0]*count, results
            print(f'{count} native Windows probes exchanged and decoded video and audio', flush=True)
        finally:
            for p in probes:
                if p.poll() is None: p.kill()
    finally:
        for key in keys(request('/superadmin'))-before:
            if key in (k,k2): manage(key,'end')
        rejected(k,403)
        request('/superadmin/logout',csrf=csrf)
        assert b'Sign in' in request('/superadmin')

if __name__=='__main__':
    if len(sys.argv)>1:
        check()
    else:
        os.environ['PRIBLIZIT_ADMIN']=secrets.token_hex(24)
        proc=subprocess.Popen([exe,'--server',str(port)],cwd=exe.parent)
        try:
            time.sleep(.5)
            assert proc.poll() is None, proc.returncode
            check()
        finally:
            proc.terminate()
            proc.wait()
