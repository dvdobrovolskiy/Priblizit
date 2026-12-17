"""Opt-in local webcam benchmark. No microphone, external connections or media files."""
import argparse
import ctypes
import os
import re
from pathlib import Path
import secrets
import statistics
import subprocess
import tempfile
import time
import urllib.request

import win32con as wc
import win32gui as gui
import win32process
from websockets.sync.client import connect

ctypes.windll.user32.SetProcessDPIAware()
root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser()
parser.add_argument('--exe', type=Path, default=root / 'dist/Priblizit.exe')
parser.add_argument('--mixed', action='store_true', help='Add moving patterns on the other clients')
parser.add_argument('--seconds', type=int, default=13)
parser.add_argument('--camera', action='store_true', required=True, help='Enable local webcam')
args = parser.parse_args()
exe = args.exe.resolve()
start = subprocess.STARTUPINFO()
start.dwFlags |= subprocess.STARTF_USESHOWWINDOW
start.wShowWindow = wc.SW_HIDE
processes = []
windows = []


def participant(i, key):
    cmd = [exe, '--local']
    if args.mixed and i:
        cmd.append('--pattern')
    proc = subprocess.Popen(cmd, startupinfo=start, cwd=folder, env=dict(os.environ, LOCALAPPDATA=folder))
    processes.append(proc)
    def collect(h, _):
        if gui.GetClassName(h) == 'Priblizit' and win32process.GetWindowThreadProcessId(h)[1] == proc.pid:
            windows.append(h)
        return True
    for _ in range(50):
        time.sleep(.05)
        gui.EnumWindows(collect, None)
        if len(windows) > i:
            break
    w = windows[i]
    time.sleep(.2)
    gui.SetWindowPos(w, 0, -5000, -5000, 1280, 800, wc.SWP_NOACTIVATE | wc.SWP_NOZORDER)
    gui.ShowWindow(w, wc.SW_SHOWNOACTIVATE)
    assert gui.IsWindowVisible(w)
    gui.SendMessage(gui.GetDlgItem(w, 1), wc.WM_SETTEXT, 0, 'Camera test ' + str(i))
    gui.SendMessage(gui.GetDlgItem(w, 2), wc.WM_SETTEXT, 0, key)
    gui.SendMessage(gui.GetDlgItem(w, 3), wc.BM_CLICK, 0, 0)
    for _ in range(60):
        time.sleep(.05)
        if gui.IsWindowEnabled(gui.GetDlgItem(w, 5)):
            return
    raise RuntimeError('Client did not connect')


def run():
    proc = subprocess.Popen([exe, '--server'], cwd=folder, startupinfo=start,
                            env=dict(os.environ, PRIBLIZIT_ADMIN=secrets.token_hex(20),
                                     PRIBLIZIT_REGISTRATIONS=str(Path(folder)/'db')))
    processes.append(proc)
    time.sleep(.45)
    assert proc.poll() is None, 'Port 8080 in use'
    request = urllib.request.Request('http://127.0.0.1:8080/api/rooms', data=b'',
                                     headers={'X-Priblizit-Create': '1'})
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(request, timeout=4) as r:
        key = r.read().decode()
        room = int(r.headers['X-Priblizit-Room'])
    for i in range(3):
        participant(i, key)
    with connect('ws://127.0.0.1:8080/call', proxy=None, close_timeout=1,
                 additional_headers={'Authorization': 'Bearer ' + key}) as observer:
        observer.send(b'NObserver')
        assert observer.recv(2) == b'W\x03Room #' + str(room).encode()
        assert all(observer.recv(2)[0] == ord('N') for _ in range(3))
        senders = 3 if args.mixed else 1
        for w in windows[:senders]:
            gui.SendMessage(gui.GetDlgItem(w, 5), wc.BM_CLICK, 0, 0)
        times = [[] for _ in range(senders)]
        sizes = [0] * senders
        begin = time.perf_counter()
        while time.perf_counter() - begin < args.seconds:
            try:
                packet = observer.recv(1)
            except TimeoutError:
                continue
            now = time.perf_counter()
            if packet[:1] == b'V' and now - begin > 3:
                assert packet[2:4] == b'\xff\xd8'
                times[packet[1]].append(now)
                sizes[packet[1]] += len(packet)
        for i, stamps in enumerate(times):
            assert len(stamps) > 5, f'No sustained webcam stream from client {i+1}'
            gaps = [(b-a)*1000 for a,b in zip(stamps, stamps[1:])]
            elapsed = stamps[-1] - stamps[0]
            print(f'Stream {i+1}, 4 seats, {(len(stamps)-1)/elapsed:.2f} fps, '
                  f'p95 gap {statistics.quantiles(gaps,n=20)[18]:.1f} ms, '
                  f'max gap {max(gaps):.1f} ms, {sizes[i]*8/elapsed/1e6:.2f} Mbps')

    if args.mixed:
        time.sleep(.25)
        participant(3, key)
        gui.SendMessage(gui.GetDlgItem(windows[3], 5), wc.BM_CLICK, 0, 0)
        # Allow an entire report interval after the switch from relay to direct.
        time.sleep(15.5)
        text = (Path(folder)/'db.video.log').read_text()
        assert key not in text and 'Camera test' not in text
        ids = set()
        for seat in range(4):
            rows = [r for r in text.splitlines() if f'room={room} seat={seat} ' in r]
            assert len(rows) >= 2, (seat, len(rows))
            metrics = dict(re.findall(r'(\w+)=([\w.,]+)', rows[-1]))
            ids.add(metrics['client'])
            assert metrics['decode_errors'] == metrics['camera_errors'] == '0'
            assert float(metrics['paint_fps']) > 10 and int(metrics['decoded']) > 100, metrics
            if not os.getenv('PRIBLIZIT_RELAY_ONLY'):
                assert metrics['direct_peers'] == '3' and metrics['relay_tx'] == '0', metrics
                assert int(metrics['direct_tx']) and int(metrics['direct_rx'])
            assert sum(int(x) > 5 for x in metrics['rx_frames'].split(',')) == 3
            print(re.sub('client=\\w+ ', '', rows[-1]))
        assert len(ids) == 4
        logs = list((Path(folder)/'Priblizit').glob('test-*.log'))
        assert len(logs) == 4
        for log in logs:
            assert any(cid in log.read_text() for cid in ids)
        print('Four native clients, three incoming streams per seat, local and server logs passed')


with tempfile.TemporaryDirectory() as folder:
    try:
        run()
    finally:
        for window in windows:
            if gui.IsWindow(window):
                gui.PostMessage(window, wc.WM_COMMAND, 7, 0)
        time.sleep(.5)
        for proc in reversed(processes):
            if proc.poll() is None:
                proc.terminate()
            proc.wait()
