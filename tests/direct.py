"""Exercise native UDP, an older relay client, lost probes and back-to-relay routing."""
from pathlib import Path
import os
import socket
import struct
import subprocess
import tempfile
import time

from cryptography.hazmat.primitives.ciphers.aead import AESGCM
from websockets.sync.client import connect

from registration import base, exe, start
from instant import create, join

port = int(base.rsplit(':', 1)[1])


def native(key, **settings):
    env = dict(os.environ, PRIBLIZIT_KEY=key)
    for name in ('PRIBLIZIT_RELAY_ONLY', 'PRIBLIZIT_REQUIRE_DIRECT'):
        env.pop(name, None)
    env.update(settings)
    return subprocess.Popen([exe, '--probe', str(port)], env=env)


def group(key, count, **settings):
    clients = [native(key, **settings) for _ in range(count)]
    try:
        results = [p.wait(timeout=12) for p in clients]
        assert results == [0] * count, results
    finally:
        for p in clients:
            if p.poll() is None:
                p.terminate()
            p.wait()


def register(peer, udp):
    token = peer.response.headers['X-Priblizit-P2P'].encode()
    udp.bind(('127.0.0.1', 0))
    udp.settimeout(2)
    addr = ('127.0.0.1', port)
    request = b'PZ01' + token + bytes(6)
    udp.sendto(request + bytes(16), addr)
    response, source = udp.recvfrom(128)
    assert source == addr and response.startswith(b'PZ02') and len(response) == 20
    udp.sendto(request + response[4:], addr)


def mixed(key):
    headers = {'Authorization': 'Bearer ' + key, 'X-Priblizit-P2P': '1'}
    with connect(base.replace('http:', 'ws:') + '/call', proxy=None,
                 additional_headers=headers, close_timeout=1) as peer, \
            socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp, join(key) as old:
        assert 'X-Priblizit-P2P' not in old.response.headers
        peer.send(b'NDirect')
        assert peer.recv(2)[:2] == b'W\x00'
        old.send(b'NLegacy')
        assert old.recv(2)[:2] == b'W\x01'
        assert old.recv(2) == b'N\x00Direct'
        assert peer.recv(2) == b'N\x01Legacy'
        register(peer, udp)
        proc = native(key)
        try:
            assert peer.recv(2)[:2] == b'N\x02'
            while True:
                offer = peer.recv(2)
                if offer[:2] == b'P\x02':
                    break
            assert len(offer) == 46
            cipher = AESGCM(offer[14:])
            target = socket.inet_ntoa(offer[2:6]), int.from_bytes(offer[6:8], 'big')
            # Confirm a real path exactly once. Subsequent probe replies are
            # corrupted, so they must not keep an unusable path alive.
            began = time.monotonic()
            confirmed = 0
            direct = set()
            observed = set()
            resumed = set()
            udp.setblocking(False)
            while time.monotonic() - (confirmed or began) < 2.25:
                try:
                    data, addr = udp.recvfrom(1500)
                except BlockingIOError:
                    data = None
                if data:
                    assert addr == target and len(data) <= 1180
                    plain = cipher.decrypt(data[:12], data[12:], None)
                    if data[1] == ord('Q'):
                        head = struct.pack('<BBBBII', 0, ord('R'), 0, 1,
                                           int.from_bytes(data[4:8], 'little'), 8)
                        ack = head + cipher.encrypt(head, plain + bytes(4), None)
                        if confirmed:
                            ack = ack[:-1] + bytes([ack[-1] ^ 1])
                        else:
                            confirmed = time.monotonic()
                        udp.sendto(ack, target)
                    elif data[1] in b'AV':
                        direct.add(data[1])
                for ws in (peer, old):
                    try:
                        frame = ws.recv(0 if data else .002)
                    except TimeoutError:
                        continue
                    if not confirmed or frame[0] not in b'AV' or frame[1] != 2:
                        continue
                    delta = time.monotonic() - confirmed
                    if .2 < delta < 1.4:
                        assert ws is old, 'direct media duplicated on the relay'
                        observed.add(frame[0])
                    elif delta > 1.8 and ws is peer:
                        resumed.add(frame[0])
            assert direct == observed == resumed == set(b'AV'), (direct, observed, resumed)
        finally:
            if proc.poll() is None:
                proc.terminate()
            proc.wait()


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as folder:
        server = start(Path(folder)/'registrations.dat')
        try:
            group(create()[1], 4, PRIBLIZIT_REQUIRE_DIRECT='1')
            print('Four native clients decoded audio and video over UDP')
            group(create()[1], 2, PRIBLIZIT_RELAY_ONLY='1')
            print('Relay-only audio and video passed')
            mixed(create()[1])
            print('Mixed routing, authenticated packets and automatic relay recovery passed')
        finally:
            server.terminate()
            server.wait()
