# TideDrop

Copy on one device, paste on another. Send files between your PCs and your phone. Everything
goes through a small relay on your own server, end-to-end encrypted: the server only ever holds
ciphertext, and deletes it as soon as every device has it.

- **Text and images** you copy sync to your other devices automatically. Copies from password
  managers (1Password, KeePassXC, Bitwarden and others mark them as secret) never leave the PC.
- **Files** are sent on purpose: *Send to TideDrop* in Dolphin's and Scouter's context menus,
  dropping them on the TideDrop icon in the Liquid Shell top bar, or *Send Files…* in its menu.
- **Linux PCs** run `tidedropd`, with a tray icon (or the icon in the Liquid Shell top bar) and
  a page in Liquid Settings.
- **Windows PCs** run the same `tidedropd`, with an icon in the notification area and *TideDrop*
  in Explorer's *Send to* menu.
- **iPhone** (or any phone) uses the web app: open the pairing link, add it to the Home Screen.

The parts:

| Folder | What |
|---|---|
| `server/` | The relay (Node). Serves the API, the WebSocket and the web app. |
| `web/` | The phone web app (plain HTML and JavaScript, libsodium.js). |
| `desktop/` | `tidedropd`, the desktop daemon (C++, Qt 6; KDE Frameworks 6 on Linux). |
| `servicemenu/` | *Send to TideDrop* for Dolphin and Scouter. |
| `deploy/` | Docker Compose, nginx site and `app.env` example for the server. |
| `PROTOCOL.md` | The protocol and its crypto; `test-vectors.json` checks every client against it. |

## How it's encrypted

Your devices share one random 256-bit **group key**. It never reaches the server: a new device
gets it from a pairing link (`https://your.server/#pair=…`, shown as a QR code), and the part
after `#` isn't sent to servers by browsers. A computer can also join from your phone without typing anything:
its setup shows a QR code (*Pair with Phone*), the phone's *Add a Computer* scans it and sends
the key sealed to that computer alone, and both show the same PIN, which you check before you
click *Pair* on the computer. Everything is libsodium:

- Item details (the text itself, file names, types, sizes) are encrypted with XChaCha20-Poly1305;
  images and files with `crypto_secretstream` under a key of their own, in 4 MiB chunks.
- Devices prove they're in the group with a token derived from the key; the server stores only
  its hash.
- **Removing a device** switches the group to a new key. Each remaining device gets the new key
  sealed to its own public key, and the removed device is refused from then on.

What the server does see: how many devices you have, when they're online, when something is sent
and roughly how big it is, and IP addresses.

**About the web app:** its JavaScript comes from your server, so whoever controls the server
could serve a page that steals the key. The desktop daemon doesn't have this problem. If you
use the phone web app, keep the server as safe as the key.

## Server

The relay is one Docker container behind nginx. These steps are for a VPS like the one this was
made for (Docker, nginx with certbot, Jenkins); adjust the domain to yours.

1. **DNS:** an `A` (and `AAAA`) record for `tidedrop.marakusa.me` pointing at the VPS.
2. **Secrets:** create `/opt/tidedrop/app.env` from `deploy/app.env.example`:

   ```bash
   sudo install -d -m 750 -o root -g jenkins /opt/tidedrop
   echo "REGISTRATION_TOKEN=$(openssl rand -base64 32)" | sudo tee /opt/tidedrop/app.env >/dev/null
   sudo chown root:jenkins /opt/tidedrop/app.env && sudo chmod 640 /opt/tidedrop/app.env
   ```

   Docker Compose reads this file as the user that runs it, so the `jenkins` group needs to be
   able to read it (use your own user's group instead if you deploy by hand).

   The registration token is needed once, to create your group from the first device, so
   strangers can't use your server. Keep a copy somewhere safe (a password manager).
3. **Certificate:** nginx needs it before it accepts the HTTPS part of the site. Serve the
   ACME challenge first with just the port-80 part, then get the certificate:

   ```bash
   awk '/^server \{/{n++} n==1' deploy/nginx/tidedrop.marakusa.me.conf | sudo tee /etc/nginx/sites-available/tidedrop.marakusa.me.conf >/dev/null
   sudo ln -s ../sites-available/tidedrop.marakusa.me.conf /etc/nginx/sites-enabled/
   sudo nginx -t && sudo systemctl reload nginx
   sudo certbot certonly --webroot -w /var/www/certbot -d tidedrop.marakusa.me
   ```

4. **nginx site:** now install the whole file and reload:

   ```bash
   sudo cp deploy/nginx/tidedrop.marakusa.me.conf /etc/nginx/sites-available/
   sudo nginx -t && sudo systemctl reload nginx
   ```

   It forwards to `127.0.0.1:4890`, allows 5 MB request bodies for file chunks and upgrades
   `/api/ws` to a WebSocket.
5. **Jenkins:** a Multibranch Pipeline job for this repository. The `Jenkinsfile` runs the
   server tests and builds the image on every branch, and on `prod` deploys it with
   `docker compose -p tidedrop -f deploy/docker-compose.yml up -d` (rolling back if the new
   container doesn't become healthy). Without Jenkins, on the VPS:

   ```bash
   docker build -t marakusa/tidedrop:latest . && docker compose -p tidedrop -f deploy/docker-compose.yml up -d
   ```

6. Check it: `curl https://tidedrop.marakusa.me/api/health` answers `{"ok":true}`.

The container publishes its port on `127.0.0.1` only (Docker bypasses ufw). Its data volume
holds only ciphertext waiting for offline devices: anything not picked up within
`ITEM_TTL_HOURS` (24 by default) is deleted anyway. Limits are in `deploy/app.env.example`.

To run the relay locally for development: `cd server && npm install && REGISTRATION_TOKEN=dev
npm start` (it listens on `127.0.0.1:8787`), and `npm test` runs its tests.

## Desktop

LiquidDE's installer builds and installs it (`bash install.sh --only tidedrop`). By hand, on
Arch:

```bash
sudo pacman -S --needed base-devel cmake ninja extra-cmake-modules libsodium qtkeychain-qt6 qt6-websockets kcoreaddons kconfig ki18n kguiaddons knotifications kstatusnotifieritem prison wayland wl-clipboard
```

```bash
cmake -S . -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr && cmake --build build && sudo cmake --install build
```

That installs `tidedropd`, starts it at login, registers it with D-Bus (`org.kde.tidedrop`, so
the Liquid Shell top bar and Liquid Settings can start it) and adds the *Send to TideDrop*
service menu. It runs as the systemd user service `tidedrop.service`, which starts it again if
it crashes or the compositor restarts (not after *Quit TideDrop*): `systemctl --user status
tidedrop`. Run `tidedropd` from anywhere and it starts that service; `tidedropd --service` runs
the daemon in place, for debugging.

It watches the clipboard through KDE's `KSystemClipboard`, which needs the compositor's
data-control protocol (KWin, wlroots compositors). Where that's missing it uses
[wl-clipboard](https://github.com/bugaevc/wl-clipboard) (`wl-paste`, `wl-copy`) if installed.
`TIDEDROP_CLIPBOARD=wl-clipboard` (or `kde`) picks one.

**Setting up:** in Liquid Settings → TideDrop, the TideDrop icon in the top bar, or the tray
icon's menu:

- **First device:** enter the server address and the registration token. That creates your
  group.
- **More devices:** on a device that's already set up, choose *Add Device…*. Scan its QR code
  with the phone, or copy the link and paste it into *Join* on another PC.

The group key and this device's private key are stored in KWallet (via QtKeychain); settings in
`~/.config/tidedroprc`. Received files go to `~/Downloads` (configurable).

From the command line:

```bash
tidedropd --send file1 file2     # send files (hands them to the running daemon)
tidedropd --join 'https://tidedrop.marakusa.me/#pair=…'
```

## Windows

The Windows build of `tidedropd` uses only Qt, libsodium and libqrencode: no KDE Frameworks and
no D-Bus. Ready-made builds come from GitHub Actions (see *Automatic builds* below). To build
it yourself, install [MSYS2](https://www.msys2.org), open its **UCRT64** shell (*MSYS2 UCRT64* in
the Start menu, not the plain MSYS2 one), and install the tools and libraries:

```bash
pacman -S --needed git zip mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,pkgconf,qt6-base,qt6-websockets,qt6-svg,libsodium,nsis}
```

Then get the code and build it (your Windows folders are under `/c/Users/…` in that shell):

```bash
git clone https://github.com/liquid-de/tidedrop.git && cd tidedrop
```

```bash
bash desktop/windows/package.sh
```

That builds libqrencode (MSYS2 has no UCRT64 package of it), builds and tests `tidedropd`, and
makes two things in `build-windows/`:

- `TideDrop-Setup-<version>.exe`, the **installer**: one file to download and run. It installs
  for you only, without administrator rights, into `%LOCALAPPDATA%\Programs\TideDrop`. It
  adds TideDrop to the Start menu, Explorer's *Send to* menu and starting at sign-in, and puts
  an uninstaller in *Settings → Apps*. Running a newer one updates it in place.
- `TideDrop-windows-x64-<version>.zip`, the same files without an installer. Unzip the folder somewhere
  it can stay and run `tidedropd.exe`. Each time it starts it adds itself to the Start menu,
  *Send to* and starting at sign-in.

Starting at sign-in can be turned off in *Settings…*. The first time it starts, TideDrop opens
the setup window: join with a link from *Add Device…* on another device, or create your group
with the server address and registration token.

Its icon is in the notification area (under the ^ if Windows hides it): click it for the menu
with *Send Files…*, recent items, your devices, *Add Device…* and *Settings…*. Starting
`tidedropd.exe` again while it runs shows where it is.

- The group key and this device's private key are in the Credential Manager (*Windows
  Credentials*, as `TideDrop/…`); settings in `%LOCALAPPDATA%\TideDrop\tidedroprc`. Received
  files go to `Downloads`.
- Copies that password managers mark as secret (`ExcludeClipboardContentFromMonitorProcessing`,
  or kept out of Windows' clipboard history) aren't shared. The *Add Device* link it copies is
  marked the same way.
- From a terminal: `tidedropd.exe file1 file2` sends files, `tidedropd.exe --join "<link>"` joins.
- **Uninstalling:** choose *Leave…* in the menu first if the key should be forgotten (otherwise
  it stays in the Credential Manager, and a reinstall is still in your group). Then uninstall
  TideDrop in *Settings → Apps*. For the zip: quit TideDrop, run `tidedropd.exe --uninstall`
  (removes the Start menu entry, *Send to* and starting at sign-in), and delete the folder.

## Automatic builds

`.github/workflows/build.yml` runs on GitHub Actions for pull requests and pushes to branches
other than `main` and `prod` that change the desktop side, for version tags, and when started by
hand (*Actions → Build → Run workflow*). Pushes to `main` and `prod` don't start it (`prod` only
deploys the relay, through Jenkins).

- **Windows:** builds and tests in MSYS2 and keeps the installer `TideDrop-Setup-<version>.exe`
  and `TideDrop-windows-x64-<version>.zip`.
- **Linux:** builds and tests on Arch, both the KDE build and the one without KDE (the Windows
  code, checked quickly), and keeps the KDE build as `tidedrop-<version>-linux-x86_64-arch.tar.gz`: the
  installed files under `usr/` and `etc/`, for Arch-based systems with the packages from
  *Desktop* above. The LiquidDE installer is still the usual way to install on Linux.

Each run's builds are under *Actions →* the run *→ Artifacts*.

**Making a release:** push a tag named `v` and the version, like `v0.2.0`, on a commit that's
already on GitHub:

```bash
git tag v0.2.0 && git push origin v0.2.0
```

The builds then take their version from the tag: tidedropd's `--version` and About, the Windows
file properties and installer, and the file names. Nothing in the code needs changing first. A
release with the installer, the Windows zip and the Linux archive appears under *Releases* once
both builds pass. A tag that isn't `v` and three numbers fails the build, and nothing is
published.

Builds without a tag (branches, pull requests, building it yourself) use the default version in
`CMakeLists.txt` (`TIDEDROP_VERSION`), or `-DTIDEDROP_VERSION=1.2.3` when configuring. In
`package.sh` that's the environment variable `TIDEDROP_VERSION`.

## iPhone

1. Open your server's address (`https://tidedrop.marakusa.me`) in Safari, then Share → *Add to
   Home Screen*.
2. Open TideDrop from the Home Screen. On a PC, *Add Device…*; on the iPhone, *Scan QR Code*
   and point the camera at the code. Allow the camera when asked. The app joins and keeps the
   key in its own storage.

Scan inside the app, not with the Camera app: the Camera app opens the link in Safari, and
Safari's storage is separate from the Home Screen app's, so only Safari would be set up. If the
camera can't be used, *Paste the link instead* takes the link from *Copy Link* under *Add
Device…*. The scanner only accepts pairing links for the server the app came from, and never
opens what it scans. Where the browser has no built-in QR reader (iOS Safari), it uses
[jsQR](https://github.com/cozmo/jsQR) (Apache-2.0), which the relay serves from its own
`node_modules` like libsodium.js, never from a CDN.

In the app: *Paste & Send* sends what's on the phone's clipboard; *Send Photos or Files* up to
200 MB; *Type something* for a quick note. Received text has a *Copy* button (iOS only lets a
page write the clipboard when you tap something), images and files have *Save*.

**Sending from the share sheet:** make a Shortcut in the Shortcuts app:

1. New Shortcut, named *Send to TideDrop*. In its details, turn on *Show in Share Sheet* and let
   it receive Text and URLs.
2. Add *URL Encode* with the Shortcut Input.
3. Add *Text*: `https://tidedrop.marakusa.me/#send=` followed by the *URL Encoded Text* variable.
4. Add *Open URLs* with that Text.

A Shortcut opens links in Safari, and Safari's storage is separate from the Home Screen app's.
So pair Safari too: scan the *Add Device…* code once with the Camera app, which opens it in
Safari (it shows up as one more device). The text is in the part after `#`, so it doesn't reach the server unencrypted.

## Removing a device

On a PC: *Remove…* next to it in the device list (top bar, Liquid Settings or the tray menu;
on Windows, the menu of the icon in the notification area).
The other devices switch to a new key; one that was offline picks it up when it comes back,
within 30 days. A device can also leave by itself: *Leave…* on a PC, *Remove This iPhone…* in
the web app.

## Licence

GPL-3.0-or-later.
