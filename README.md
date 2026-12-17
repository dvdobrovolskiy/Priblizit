# Priblizit

[Download Windows setup](https://priblizit.dobrovolskiy.com/PriblizitSetup.exe) · [Portable executable](https://priblizit.dobrovolskiy.com/Priblizit.exe) · [Releases](https://github.com/dvdobrovolskiy/Priblizit/releases)

Priblizit is a small C11 video conferencing app for Windows 11 x64. One portable executable runs the desktop client or a local test server. A Linux build of the same relay serves [the website](https://priblizit.dobrovolskiy.com), [room admin](https://priblizit.dobrovolskiy.com/admin), the Windows download and WebSocket calls.

## Host a call

1. Select **Host a room** in the Windows app or [register on the website](https://priblizit.dobrovolskiy.com/register). Choose a display name and select **Continue** to open **My rooms**. There is no email, password or confirmation step for hosts.
2. Enter a room name, then select **Create room**. Click the 32-character key to select it and copy it. Send only the room key to the participants.
3. Each participant installs Priblizit or runs the portable executable, enters a name and the same key, then selects **Join room**. The download is unsigned. Windows may display a SmartScreen warning.
4. Choose **Start video** and **Unmute** when ready. The app uses the first available webcam and the default audio devices. Use a headset to avoid feedback. Enable camera and microphone access for desktop apps in Windows privacy settings.
5. Refresh the dashboard to see occupancy. **Replace key** disconnects all participants and invalidates their key. **End room** closes the room.

There are 16 rooms with four seats each. Each room uses one shared, randomly generated 128-bit key. Anyone with the key can join and choose a display name. Rooms and admin sessions expire after eight hours. Restarting or updating the server clears them immediately. Key rotation preserves the original room deadline.

## Host registration and superadmin access

The browser remembers a host for 30 days using a random session cookie. Display names are unverified and can repeat. Each registration has its own room permissions. Signing out, clearing cookies or changing browsers means registering again. Entering the same name cannot restore access to an earlier registration. Guests with a session key can still join without registering.

The password-protected [superadmin dashboard](https://priblizit.dobrovolskiy.com/admin) manages all rooms. Its [Registrations](https://priblizit.dobrovolskiy.com/admin/registrations) link shows registration numbers, names and UTC timestamps, newest first. Signing in replaces the previous superadmin session.

Registration attempts, including invalid names, are limited to 5 per minute and 30 per hour per IPv4 address or IPv6 /64. The service also allows 60 attempts per minute across all addresses. Throttled requests receive HTTP 429 and a Retry-After header. Counters stay in memory and reset on restart. The limits apply to registration only.

The relay stores names, timestamps and hashed session credentials in `registrations.dat`. Override the path with `PRIBLIZIT_REGISTRATIONS`. Docker Compose keeps the file in the private `registrations` volume across restarts. Keep the database outside public files and restrict access to backups. Only use `--proxy` behind a trusted reverse proxy that sets the final X-Forwarded-For address. The bundled Compose configuration leaves the relay port unpublished.

## Call controls

Video fills the window by default. **Fit** displays the entire frame with margins. **Fill** crops the edges to cover the window while retaining the camera aspect ratio. Your preview sits in the lower right during two- and three-person calls. Four people share an adaptive grid.

| Shortcut | Action |
| --- | --- |
| Ctrl+D | Toggle microphone |
| Ctrl+E | Toggle camera |
| F11 | Toggle full screen |
| Esc | Exit full screen |

The toolbar, meeting timer and name labels are drawn over the video. The Windows interface uses native controls and buffered GDI drawing, inspired by the rd desktop client.

## Design and limits

- The Windows executable uses Win32, GDI, Media Foundation, Windows Imaging Component, WinMM, WinHTTP and BCrypt. It has no bundled third-party runtime. Windows N editions require the media components.
- Video uses independent 480 × 360 JPEG frames at up to 12.5 fps. Voice uses 16 kHz mono PCM in 40 ms blocks. A single latest-frame slot and bounded queues limit buffering. The network thread attempts to reconnect after interruptions.
- The server forwards media without transcoding or recording. Caddy terminates TLS. The proxy and relay can access media in transit. Calls have no end-to-end encryption. The relay uses a private Docker network with no published port.
- Bandwidth depends on image complexity. Each participant receives a separate stream from every other sender. This phase has no acoustic echo cancellation, adaptive bitrate, device selection, recording, screen sharing or browser calling.
- The Linux server links OpenSSL libcrypto for OS-backed randomness and the WebSocket handshake. The desktop UI, devices and client transport currently require Windows. Linux and macOS desktop clients are future work. The portable protocol definitions live in `src/protocol.h`.
- The adaptive grid in `src/grid.c` comes from Dmitriy Dobrovolskiy's Slava project, reused with the owner's direction. Slava's bounded audio queues and reconnect logic also informed the design.

## Build and test

In PowerShell with CMake, Ninja and MSYS2 UCRT64 GCC installed, run the following from the project folder.

```powershell
.\build.ps1
python -m pip install websockets==15.0.1 playwright pywin32
python tests/check.py
python tests/ui.py
python tests/registration.py
```

Run `make_installer.bat` with Inno Setup 6 installed to build `dist/PriblizitSetup.exe`. The client and installer both read the release number in `version.txt`. Setup installs per user, creates Start menu entries and offers an optional desktop shortcut. On a clean profile, run `tests/installer.ps1` with PowerShell 7.4 or newer to exercise install, launch and uninstall.

The registration test runs on port 18089 with a temporary database. To check the throttle windows without waiting, run these commands from a UCRT64 shell.

```sh
gcc -D_WIN32_WINNT=0x0A00 -O2 tests/throttle.c src/registration.c -lbcrypt -o build/throttle.exe
./build/throttle.exe
```

The Python packages are test dependencies only. The UI test uses installed Chrome. The checks launch temporary local services on loopback ports 18087 and 8080. The native probes exchange generated video and audio without opening capture devices. These checks do not cover webcam driver compatibility, real sound or echo.

To host locally, start the server from the directory containing the Windows executable, then run one or more local clients.

```powershell
$env:PRIBLIZIT_ADMIN = [guid]::NewGuid().ToString('N')
$env:PRIBLIZIT_ADMIN | Set-Clipboard
Start-Process -FilePath "$PWD\dist\Priblizit.exe" -WorkingDirectory "$PWD\dist" -ArgumentList '--server' -WindowStyle Hidden -PassThru
.\dist\Priblizit.exe --local
```

Open [local admin](http://127.0.0.1:8080/admin) and paste the password. Stop the process with the ID printed by Start-Process when finished. Local traffic stays on loopback and uses plain HTTP.

For a Linux server build with OpenSSL development headers, run `cmake -S . -B build && cmake --build build`. Set `PRIBLIZIT_ADMIN` and run `./build/Priblizit 8080` from the directory containing both Windows downloads. The additional `--proxy` argument enables the external interface and Secure cookies for use behind a TLS proxy.

## Deployment

The example deployment uses Docker Compose, a shared Caddy reverse proxy on the external network `infra_net` and an SSH target supplied with `-Target`. Adapt the domain in `src/protocol.h`, the Caddy site and the deployment scripts before self-hosting. The scripts assume Docker access on the destination.

For the initial deployment, run `make_installer.bat` followed by `deploy/deploy.ps1 -Target <ssh-alias> -Provision`. Provisioning creates an admin password in a restricted local user folder, installs the server configuration and adds a dedicated Caddy site. Keep credentials outside the repository. The public website uses the same HTML as the C relay. Caddy serves the exported page and both Windows downloads directly.

For a desktop-only update, rebuild the installer and publish the static files. This keeps the room server running.

```powershell
.\make_installer.bat
.\deploy\downloads.ps1 -Target <ssh-alias>
```

For server updates use `deploy/deploy.ps1 -Target <ssh-alias>`. Replacing the relay closes all calls and invalidates every active key.

The optional live test takes the HTTPS origin as its first argument. It requires the administrator password in `PRIBLIZIT_ADMIN` and a matching local installer and client. Set `PRIBLIZIT_PROBES` to 2, 3 or 4. The test signs in, verifies the downloads, exercises temporary rooms, removes them and signs out. This replaces any existing admin login.
