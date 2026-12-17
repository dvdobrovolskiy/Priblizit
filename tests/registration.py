"""Local-only user and superadmin isolation, throttle and persistence tests."""
import http.cookiejar
import os
from pathlib import Path
import re
import secrets
import subprocess
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

from playwright.sync_api import sync_playwright

exe = Path(__file__).resolve().parents[1] / 'dist' / 'Priblizit.exe'
base = 'http://127.0.0.1:18089'
password = secrets.token_hex(24)


def start(db):
    process = subprocess.Popen([exe, '--server', '18089'], cwd=exe.parent,
                               env=dict(os.environ, PRIBLIZIT_ADMIN=password,
                                        PRIBLIZIT_REGISTRATIONS=str(db)))
    time.sleep(.45)
    assert process.poll() is None, process.returncode
    return process


class Browser:
    def __init__(self):
        self.jar = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.jar))

    def request(self, path, status=200, headers=None, **data):
        body = urllib.parse.urlencode(data).encode() if data else None
        req = urllib.request.Request(base + path, body, headers or {})
        try:
            with self.opener.open(req, timeout=4) as response:
                assert status == response.status, (path, response.status, status)
                return response.read().decode()
        except urllib.error.HTTPError as error:
            assert error.code == status, (path, error.code, status)
            if status == 429:
                assert 1 <= int(error.headers['Retry-After']) <= 60
            return error.read().decode()


def csrf(page):
    return re.search(r'name=csrf value=([a-f0-9]+)', page).group(1)


def check(db):
    process = start(db)
    try:
        admin, host, stranger = Browser(), Browser(), Browser()
        listing = '/superadmin/registrations'
        host.request(listing, 403)
        diagnostics = '/superadmin/diagnostics'
        assert 'Sign in to view video diagnostics' in host.request(diagnostics)
        assert 'Sign in' in host.request(diagnostics + '/')
        host.request('/superadmin/login', 403, password='wrong', next='diagnostics')
        for path in ('/', '/register', '/rooms'):
            public = host.request(path)
            assert '/superadmin' not in public and '/admin' not in public
        for path in ('/admin', '/admin/'):
            assert 'Choose your name' in host.request(path)
        for path in ('/admin/registrations', '/login'):
            host.request(path, 404)
        host.request('/login', 404, password='wrong')
        assert 'Sign in' in host.request('/superadmin/')
        assert 'Choose your name' in host.request('/rooms')
        home = host.request('/register', name='  Юлия <b>&  ')
        assert 'My rooms' in host.request('/admin')
        assert 'Юлия &lt;b&gt;&amp;' in home
        assert 'My rooms' in host.request('/register', name='Duplicate post')
        host.request(listing, 403)
        assert 'Sign in to view video diagnostics' in host.request(diagnostics)
        host.request('/superadmin/create', 403, csrf=csrf(home), title='Forbidden')
        host.request('/rooms/create', 403, csrf='x', title='Forbidden')
        rooms = host.request('/rooms/create', csrf=csrf(home), title='Project meeting')
        key = re.search('<code>([0-9a-f]{32})</code>', rooms).group(1)
        other = stranger.request('/register', name='Юлия <b>&')
        assert key not in other and 'Project meeting' not in other
        for action in ('rotate', 'end'):
            stranger.request('/rooms/manage', 400, csrf=csrf(other), key=key, act=action)
        assert key in host.request('/rooms')
        admin_home = admin.request('/superadmin/login', password=password)
        assert key in admin_home and 'Registrations (2)' in admin_home
        assert admin.request(listing).count('Юлия &lt;b&gt;&amp;') == 2
        for i, bad in enumerate(('   ', '\u200b', 'X' * 65)):
            Browser().request('/register', 400, name=bad,
                              headers={'X-Forwarded-For': f'192.0.2.{i}'})
        Browser().request('/register', 429, name='Blocked',
                          headers={'X-Forwarded-For': '203.0.113.99'})
        assert 'Blocked' not in admin.request(listing)
        assert 'Project meeting' in host.request('/rooms')
        assert key not in host.request('/rooms/manage', csrf=csrf(home), key=key, act='end')
        old_cookie = next(iter(stranger.jar))
        stranger.request('/rooms/logout', csrf=csrf(other))
        assert 'Choose your name' in Browser().request('/rooms', headers={
            'Cookie': f'{old_cookie.name}={old_cookie.value}'})
        token = next(iter(host.jar)).value.split('.')[1]
        assert token.encode() not in db.read_bytes()
        process.terminate()
        process.wait()
        process = start(db)
        assert 'My rooms' in host.request('/rooms')
        admin.request(listing, 403)
        assert 'Sign in' in admin.request(diagnostics)
        assert 'Registrations (2)' in admin.request('/superadmin/login', password=password,
                                                    next='https://example.invalid/')
        admin.request('/superadmin/logout', csrf=csrf(admin.request('/superadmin')))
        admin.request(listing, 403)
        assert 'Sign in' in admin.request(diagnostics)
        print('Host isolation, superadmin permissions, throttle, logout and restart passed')
        with sync_playwright() as pw:
            browser = pw.chromium.launch(channel='chrome', headless=True)
            page = browser.new_page(viewport={'width': 390, 'height': 850})
            page.set_default_timeout(4500)
            page.goto(base)
            page.get_by_role('link', name='Register').click()
            assert page.locator('input').count() == 1
            page.get_by_label('Display name').fill('Browser test')
            if os.environ.get('PRIBLIZIT_SNAPSHOTS'):
                page.screenshot(path=exe.parent / 'register.png')
            page.get_by_role('button', name='Continue').click()
            page.get_by_role('heading', name='My rooms').wait_for()
            page.get_by_label('Room name').fill('First room')
            page.get_by_role('button', name='Create room').click()
            page.locator('code').wait_for()
            assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
            assert not page.locator("a[href*='admin']").count()
            page.goto(base + diagnostics)
            page.get_by_label('Admin password').fill(password)
            page.get_by_role('button', name='Sign in').click()
            page.get_by_text('No video diagnostics yet.').wait_for()
            assert page.url == base + diagnostics
            page.goto(base + '/superadmin')
            page.get_by_text('Registrations (3)').click()
            assert page.locator('article').count() == 3
            assert 'Browser test' in page.locator('article').first.inner_text()
            assert page.evaluate('document.documentElement.scrollWidth <= innerWidth')
            browser.close()
        print('Mobile registration, room creation and private registration list passed')
    finally:
        process.terminate()
        process.wait()


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as folder:
        check(Path(folder) / 'registrations.dat')
