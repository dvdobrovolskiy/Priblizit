# Priblizit

[Download Windows setup](https://priblizit.dobrovolskiy.com/PriblizitSetup.exe) · [Portable executable](https://priblizit.dobrovolskiy.com/Priblizit.exe) · [Releases](https://github.com/dvdobrovolskiy/Priblizit/releases)

Priblizit is a small C11 video conferencing app for Windows 11 x64. One portable executable runs the desktop client or a local test server. A Linux build of the same relay serves [the website](https://priblizit.dobrovolskiy.com), host registration, the Windows download and call signalling. The Windows app sends audio and video directly between peers when possible.

## Host a call

1. Open Priblizit and select **Create room**. You can enter a display name first or leave it blank to appear as **Host**. No registration is needed.
2. Select **Copy key** and share the 32-character session key privately. The room number identifies the call. Joining requires the key.
3. Guests enter a name and the key, then select **Join room**. The Windows download is unsigned. Windows may display a SmartScreen warning.
4. Choose **Start video** and **Unmute** when ready. The app uses the first available webcam and the default audio devices. Use a headset to avoid feedback. Enable camera and microphone access for desktop apps in Windows privacy settings.

The server assigns a unique numeric ID to each room and generates a random 128-bit key. Anyone with the key can join and choose a display name. Instant rooms close after two minutes empty. All rooms and admin sessions expire after eight hours or when the server restarts. The relay supports 16 rooms of four people each. Instant creation leaves the last two available slots for website hosts.

For a named room with management controls, [register on the website](https://priblizit.dobrovolskiy.com/register) with just a display name. In **My rooms**, enter a room name and select **Create room**. Click the key to select it for copying. Refresh to see occupancy. **Replace key** disconnects participants and changes the key while keeping the room ID and deadline. **End room** closes the room. Older clients that open `/admin` are redirected to the host registration page.

## Host registration and superadmin access

The browser remembers a host for 30 days using a random session cookie. Display names are unverified and can repeat. Each registration has its own room permissions. Signing out, clearing cookies or changing browsers means registering again. Entering the same name cannot restore access to an earlier registration. Guests with a session key can still join without registering.

The password-protected superadmin dashboard manages all rooms. Its **Registrations** link shows registration numbers, names and UTC timestamps, newest first. Signing in replaces the previous superadmin session.

Registration attempts, including invalid names, are limited to 5 per minute and 30 per hour per IPv4 address or IPv6 /64. The service also allows 60 attempts per minute across all addresses. Throttled requests receive HTTP 429 and a Retry-After header. Counters stay in memory and reset on restart. Instant room creation has the same limits with independent counters.

The relay stores names, timestamps and hashed session credentials in `registrations.dat`. Override the path with `PRIBLIZIT_REGISTRATIONS`. The adjacent `registrations.dat.rooms` file tracks the last issued room number across restarts. Keep it with the database and preserve its latest contents to prevent ID reuse. Docker Compose stores both files in the private `registrations` volume. Keep the database outside public files and restrict access to backups. Only use `--proxy` behind a trusted reverse proxy that sets the final X-Forwarded-For address. The bundled Compose configuration leaves the HTTP port unpublished and exposes UDP 43879 for peer introductions.

## Call controls

**Close** (X or Alt+F4) hides Priblizit in the Windows system tray. You stay in the call and can hear others. Your microphone and camera turn off and stay off until you enable them again. **Minimize** also hides the window but keeps both devices in their current state.

Click the tray icon or launch Priblizit again to restore the window. Hover over the icon for call and device status. Right-click for **Show Priblizit**, **Leave call** during a meeting, or **Quit** to exit.

Video fills the window by default. **Fit** displays the entire frame with margins. **Fill** crops the edges to cover the window while retaining the camera aspect ratio. Your preview sits in the lower right during two- and three-person calls. Four people share an adaptive grid.

| Shortcut | Action |
| --- | --- |
| Ctrl+D | Toggle microphone |
| Ctrl+E | Toggle camera |
| F11 | Toggle full screen |
| Esc | Exit full screen |

The toolbar, meeting timer and name labels are drawn over the video. The Windows interface uses native controls and buffered GDI drawing, inspired by the rd desktop client.

## Direct connections

The meeting status shows the outgoing route. **P2P** means every other seat has a working direct path. **Mixed** means some seats still use the server. **Relay** means all outgoing media uses the server. The first frames can use the relay while the clients establish a path. Each direct peer needs a separate upload. A four-person call can require three copies of your stream.

The Windows client uses Winsock and BCrypt without WebRTC. The server verifies each participant's reachable UDP endpoint with a challenge, then introduces clients in the same room over the existing WebSocket connection. Each pair gets a fresh AES-256-GCM key. Peers exchange authenticated probes, split media into datagrams of at most 1,180 bytes and discard incomplete older frames. The client falls back per peer after missed probes or high loss and keeps testing for recovery. The server handles membership, camera state, diagnostics and the relay path throughout the call. A working connection to the server is required.

**Privacy.** Other direct-capable participants receive your public IPv4 address and UDP port. Peers sharing a public address can also receive a local address for a LAN connection. Set `PRIBLIZIT_RELAY_ONLY=1` before launching to disable peer introductions and direct media. The server distributes the keys and can access relayed media. This design does not provide end-to-end encryption against the service. Only share a room key with people you trust.

**Network requirements.** Allow inbound UDP 43879 on the Docker host. This port handles introductions only. Peers use dynamically assigned UDP ports, and clients behind restrictive NATs or firewalls can continue calling through HTTPS and secure WebSockets. The current direct transport is IPv4 only. For local tests, the TCP and UDP listeners share the loopback port.

## Video diagnostics

Every five seconds during a call, the app sends a fixed-size performance report on the existing call connection. The relay attaches the authenticated room number, seat and UTC receipt time. The Windows app generates a random 128-bit client ID per Windows user under `HKCU\Software\Priblizit`. This ID is self-reported and cannot prove identity. Local test instances use separate temporary IDs. No names, IP addresses, session keys, camera images, audio or arbitrary log text are included in these reports.

Open **Video diagnostics** from the superadmin dashboard to see the last 128 KiB of reports. Search for `room=` or `client=` to follow a call. The private Docker volume holds up to 8 MiB in `registrations.dat.video.log`. Windows stores up to 1 MiB in `%LOCALAPPDATA%\Priblizit\video.log`. Each file starts over at its size limit. Set the environment variable `PRIBLIZIT_NO_DIAGNOSTICS=1` before launching the app to disable local reports and uploads.

- `capture_fps`, `send_fps` and `paint_fps` show local throughput. `receive_fps` is the sum of incoming streams. `rx_frames` counts frames from each of the four seats in order.
- `replaced`, `rx_replaced` and `relay_drops` count stale frames skipped during sending, decoding and relay delivery. The relay supplies its own drop count in the server log. The decoder pauses in the tray.
- `direct_peers` counts active direct routes. `direct_tx`, `direct_rx` and `relay_tx` measure media bytes per interval. Direct transmission counts each copy. `up_kbps` measures one encoded video stream before fan-out.
- `rtt_ms` is the most recent server heartbeat round trip. `max_gap_ms` measures the longest gap between frames from one seat. The report includes video bandwidth and camera, encoding and decoding errors.
- Timing values ending in `_us` are per-frame averages in microseconds. Divide `cpu_ms` by `ms` to estimate the number of logical CPU cores used by the process during that sample.

## Design and limits

- The Windows executable uses Win32, GDI, Media Foundation, Windows Imaging Component, WinMM, WinHTTP and BCrypt. It has no bundled third-party runtime. Windows N editions require the media components.
- Video uses independent 480 × 360 JPEG frames at up to 30 fps. The actual frame rate depends on the camera and network. Voice uses 16 kHz mono PCM in 40 ms blocks. The GUI, capture and encoding, WebSocket receive, outgoing media and video decoding run on separate threads. Each seat gets one pending JPEG. The decoder rotates between seats and hands off reusable buffers to the renderer. Client log writes use the Windows thread pool. The Linux relay uses a separate writer and a bounded nonblocking pipe. The network thread attempts to reconnect after interruptions.
- Caddy terminates TLS and forwards the WebSocket connection to the server. The fallback relay forwards media without recording or transcoding.
- Bandwidth depends on image complexity. Each participant receives a separate stream from every other sender. This phase has no acoustic echo cancellation, adaptive bitrate, device selection, recording, screen sharing or browser calling.
- The Linux server links OpenSSL libcrypto for OS-backed randomness and the WebSocket handshake. The desktop UI, devices and client transport currently require Windows. Linux and macOS desktop clients are future work. The portable protocol definitions live in `src/protocol.h`.
- The adaptive grid in `src/grid.c` comes from Dmitriy Dobrovolskiy's Slava project, reused with the owner's direction. Slava's bounded audio queues and reconnect logic also informed the design.

## Build and test

In PowerShell with CMake, Ninja and MSYS2 UCRT64 GCC installed, run the following from the project folder.

```powershell
.\build.ps1
python -m pip install websockets==15.0.1 playwright pywin32 cryptography
python tests/check.py
python tests/ui.py
python tests/registration.py
python tests/instant.py
python tests/direct.py
```

Run `make_installer.bat` with Inno Setup 6 installed to build `dist/PriblizitSetup.exe`. The client and installer both read the release number in `version.txt`. Setup installs per user, creates Start menu entries and offers an optional desktop shortcut. On a clean profile, run `tests/installer.ps1` with PowerShell 7.4 or newer to exercise install, launch and uninstall.

The registration test runs on port 18089 with a temporary database. To check the throttle windows without waiting, run these commands from a UCRT64 shell.

```sh
gcc -D_WIN32_WINNT=0x0A00 -O2 tests/throttle.c src/registration.c -lbcrypt -o build/throttle.exe
./build/throttle.exe
```

The Python packages are test dependencies only. The direct transport test verifies four native peers, relay-only calls, mixed clients, rejection of corrupted probe replies and recovery after UDP loss. The UI test uses installed Chrome. The checks launch temporary local services on loopback ports 18087 and 8080. The native probes exchange generated video and audio without opening capture devices. These checks do not cover real sound or echo.

For an opt-in webcam benchmark run `python tests/camera.py --camera --mixed`. The test uses loopback only. Three native clients and an observer measure received frames and frame gaps. A fourth native client then replaces the observer. One source uses the real camera and three use generated moving patterns. The test verifies decoding, painting, client IDs, room IDs and periodic local and server logs. The microphone stays off and the test saves no media. Omit `--mixed` for one camera with three receivers.

To host locally, start the server from the directory containing the Windows executable, then run one or more local clients.

```powershell
$env:PRIBLIZIT_ADMIN = [guid]::NewGuid().ToString('N')
$env:PRIBLIZIT_ADMIN | Set-Clipboard
Start-Process -FilePath "$PWD\dist\Priblizit.exe" -WorkingDirectory "$PWD\dist" -ArgumentList '--server' -WindowStyle Hidden -PassThru
.\dist\Priblizit.exe --local
```

Open the local superadmin address directly and paste the password. Stop the process with the ID printed by Start-Process when finished. Local traffic stays on loopback and uses plain HTTP.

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
