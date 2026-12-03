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
- **iPhone** (or any phone) uses the web app: open the pairing link, add it to the Home Screen.

The parts:

| Folder | What |
|---|---|
| `server/` | The relay (Node). Serves the API, the WebSocket and the web app. |
| `web/` | The phone web app (plain HTML and JavaScript, libsodium.js). |
| `desktop/` | `tidedropd`, the desktop daemon (C++, Qt 6, KDE Frameworks 6). |
| `servicemenu/` | *Send to TideDrop* for Dolphin and Scouter. |
| `deploy/` | Docker Compose, nginx site and `app.env` example for the server. |
| `PROTOCOL.md` | The protocol and its crypto; `test-vectors.json` checks every client against it. |

## How it's encrypted

Your devices share one random 256-bit **group key**. It never reaches the server: a new device
gets it from a pairing link (`https://your.server/#pair=…`, shown as a QR code), and the part
after `#` isn't sent to servers by browsers. Everything is libsodium:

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
sudo pacman -S --needed base-devel cmake ninja extra-cmake-modules libsodium qtkeychain-qt6 qt6-websockets kcoreaddons kconfig ki18n kguiaddons knotifications kstatusnotifieritem prison
```

```bash
cmake -S . -B build -G Ninja -DCMAKE_INSTALL_PREFIX=/usr && cmake --build build && sudo cmake --install build
```

That installs `tidedropd`, starts it at login, registers it with D-Bus (`org.kde.tidedrop`, so
the Liquid Shell top bar and Liquid Settings can start it) and adds the *Send to TideDrop*
service menu.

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

## iPhone

1. On a PC, *Add Device…*, and scan the QR code with the Camera app. The web app opens and
   joins.
2. Share → *Add to Home Screen*. The Home Screen app keeps the key in its own storage.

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
So pair Safari too: open the pairing link from a PC once in Safari as well (it shows up as one
more device). The text is in the part after `#`, so it doesn't reach the server unencrypted.

## Removing a device

On a PC: *Remove…* next to it in the device list (top bar, Liquid Settings or the tray menu).
The other devices switch to a new key; one that was offline picks it up when it comes back,
within 30 days. A device can also leave by itself: *Leave…* on a PC, *Remove This iPhone…* in
the web app.

## Licence

GPL-3.0-or-later.
