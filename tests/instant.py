"""Concurrent anonymous room creation, restart, key isolation and throttling."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import re
import struct
import tempfile
import urllib.error
import urllib.request

from registration import Browser, base, csrf, password, start
from websockets.sync.client import connect


def create():
    request = urllib.request.Request(base + '/api/rooms', data=b'',
                                     headers={'X-Priblizit-Create': '1'})
    with urllib.request.urlopen(request, timeout=5) as response:
        assert response.status == 201
        assert 'Set-Cookie' not in response.headers
        key = response.read().decode()
        assert re.fullmatch('[a-f0-9]{32}', key)
        return int(response.headers['X-Priblizit-Room']), key


def join(key):
    return connect(base.replace('http:', 'ws:') + '/call', proxy=None,
                   additional_headers={'Authorization': 'Bearer ' + key}, close_timeout=1)


def check(db):
    process = start(db)
    try:
        Browser().request('/api/rooms', 400, invalid='yes')
        with ThreadPoolExecutor(max_workers=5) as pool:
            rooms = list(pool.map(lambda _: create(), range(5)))
        assert len(set(i for i, _ in rooms)) == len(set(k for _, k in rooms)) == 5
        try:
            create()
        except urllib.error.HTTPError as error:
            assert error.code == 429 and 0 < int(error.headers['Retry-After']) <= 60
        else:
            raise AssertionError('Instant room rate limit did not apply')
        room_id, key = rooms[0]
        with join(key) as host, join(key) as guest:
            for peer in (host, guest):
                peer.send(b'NGuest')
                welcome = peer.recv(3)
                assert welcome[:1] == b'W'
                assert welcome[2:] == f'Room #{room_id}'.encode()
            assert guest.recv(3)[:1] == b'N'
            assert int(host.response.headers['X-Priblizit-Stats-V1']) == room_id
            identifier = bytes(range(16))
            sample = b'D\x01' + identifier + struct.pack('<24I',5000,100,95,*([0]*21))
            for report in [b'Dmalformed',sample,sample]:
                host.send(report)
            host.send(b'A' + bytes(1280))
            assert guest.recv(3)[:1] == b'A'
        admin = Browser()
        home = admin.request('/superadmin/login', password=password)
        assert 'Registrations (0)' in home
        assert '/superadmin/diagnostics' in home
        login = Browser().request('/superadmin/diagnostics')
        assert 'Sign in to view video diagnostics' in login
        assert identifier.hex() not in login and 'send_fps=' not in login
        diagnostics = admin.request('/superadmin/diagnostics')
        assert diagnostics.count('client=') == 1
        assert f'room={room_id} seat=0 client={identifier.hex()}' in diagnostics
        assert 'send_fps=19.0' in diagnostics
        assert 'Guest' not in diagnostics and key not in diagnostics
        assert all(key in home for _, key in rooms)
        home = admin.request('/superadmin/manage', csrf=csrf(home), key=key, act='end')
        home = admin.request('/superadmin/create', csrf=csrf(home), title='Web')
        ids = {int(i) for i in re.findall(r'Room #(\d+)', home)}
        assert room_id not in ids and len(ids) == 5 and max(ids) > max(i for i, _ in rooms)
        process.terminate()
        process.wait()
        process = start(db)
        assert create()[0] > max(ids)
        print('5 concurrent unique IDs, separate keys, guest media, rate limit, zero registrations, web IDs and restart passed')
    finally:
        process.terminate()
        process.wait()


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        check(Path(directory) / 'registrations.dat')
