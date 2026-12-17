"""Local browser and native join/leave test. Camera and mic remain disabled."""
import os
import ctypes
ctypes.windll.user32.SetProcessDPIAware()
import pathlib
import secrets
import subprocess
import time

import win32con as wc
import win32gui as gui
import win32process
from playwright.sync_api import sync_playwright

exe = pathlib.Path(__file__).resolve().parents[1] / 'dist' / 'Priblizit.exe'
def snapshot(w, name):
    if not os.getenv('PRIBLIZIT_SNAPSHOTS'):
        return
    import ctypes
    from PIL import Image
    import win32ui
    _,_,width,height = gui.GetClientRect(w)
    raw = gui.GetDC(w)
    dc = win32ui.CreateDCFromHandle(raw)
    mem = dc.CreateCompatibleDC()
    bitmap = win32ui.CreateBitmap()
    bitmap.CreateCompatibleBitmap(dc,width,height)
    mem.SelectObject(bitmap)
    gui.SetWindowPos(w,0,-5000,-5000,0,0,wc.SWP_NOACTIVATE | wc.SWP_NOSIZE | wc.SWP_NOZORDER)
    gui.ShowWindow(w,wc.SW_SHOWNOACTIVATE)
    time.sleep(.15)
    assert ctypes.windll.user32.PrintWindow(w,mem.GetSafeHdc(),3)
    gui.ShowWindow(w,wc.SW_HIDE)
    img=Image.frombuffer('RGB',(width,height),bitmap.GetBitmapBits(True),'raw','BGRX',0,1)
    img.save(exe.parent / (name+'.png'))
    gui.DeleteObject(bitmap.GetHandle())
    mem.DeleteDC()
    dc.DeleteDC()
    gui.ReleaseDC(w,raw)

password = secrets.token_hex(24)
server = subprocess.Popen([exe,'--server'],cwd=exe.parent,env=dict(os.environ,PRIBLIZIT_ADMIN=password))
start = subprocess.STARTUPINFO()
start.dwFlags |= subprocess.STARTF_USESHOWWINDOW
start.wShowWindow = wc.SW_HIDE
client = subprocess.Popen([exe,'--local'],startupinfo=start)
try:
    with sync_playwright() as pw:
        browser = pw.chromium.launch(channel='chrome',headless=True)
        page = browser.new_page()
        page.set_default_timeout(4000)
        assert server.poll() is None
        page.goto('http://127.0.0.1:8080/')
        assert not page.locator("a[href*='admin']").count()
        page.goto('http://127.0.0.1:8080/superadmin')
        page.get_by_placeholder('Admin password').fill(password)
        page.get_by_text('Sign in').click()
        page.get_by_placeholder('Room name').fill('Тест')
        page.get_by_text('Create room').click()
        key = page.locator('code').inner_text()
        assert 'Тест' in page.locator('article').inner_text()
        windows=[]
        def collect(h, _):
            if gui.GetClassName(h)=='Priblizit' and win32process.GetWindowThreadProcessId(h)[1]==client.pid:
                windows.append(h)
            return True
        gui.EnumWindows(collect,None)
        w,=windows
        controls = [gui.GetDlgItem(w,i) for i in range(1,10)]
        snapshot(w,'lobby')
        gui.SendMessage(controls[0],wc.WM_SETTEXT,0,'Tester')
        gui.SendMessage(controls[1],wc.WM_SETTEXT,0,key)
        for rep in range(2):
            for button,number in [(2,1),(6,0)]:
                gui.SendMessage(controls[button],wc.BM_CLICK,0,0)
                for _ in range(20):
                    time.sleep(.15)
                    page.reload()
                    if f'{number} / 4' in page.locator('article').inner_text():
                        break
                else:
                    raise RuntimeError(f'expected {number} participants')
                if number == 1:
                    if os.getenv('PRIBLIZIT_SNAPSHOTS'):
                        from websockets.sync.client import connect
                        from PIL import Image
                        import io
                        with connect("ws://127.0.0.1:8080/call", additional_headers={"Authorization":"Bearer "+key},proxy=None) as peer:
                            peer.send(b"NGuest")
                            assert peer.recv(2).startswith(b'W')
                            data=io.BytesIO()
                            img=Image.new("RGB",(480,360))
                            img.putdata([(x//2,y//2,120) for y in range(360) for x in range(480)])
                            img.save(data,format="JPEG")
                            peer.send(b"V"+data.getvalue())
                            time.sleep(.15)
                            snapshot(w,'call')
                    gui.SendMessage(controls[7],wc.BM_CLICK,0,0)
                    time.sleep(.12)
                    assert gui.GetWindowText(controls[7]) == ('Fill' if rep == 0 else 'Fit')
                    for label in ('Restore','Full screen'):
                        gui.SendMessage(controls[8],wc.BM_CLICK,0,0)
                        time.sleep(.12)
                        assert gui.GetWindowText(controls[8]) == label
        page.get_by_text('End room',exact=True).click()
        assert not page.locator('code').count()
        page.get_by_text('Sign out').click()
        browser.close()
        print('Browser admin and repeated Win32 join/leave passed')
finally:
    for proc in (client,server):
        proc.terminate()
        proc.wait()
