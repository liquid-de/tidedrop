# TideDrop protocol

TideDrop devices share one secret, the **group key**. The server relays and briefly stores what
they send, but only ever sees ciphertext, random ids and sizes. This file is the contract
between the server (`server/`), the desktop daemon (`desktop/`) and the web app (`web/`).
`test-vectors.json` holds values every client must reproduce.

All binary values in JSON, headers and links are **base64url without padding** ("b64").
All crypto is libsodium.

## Keys

| Name | How | Use |
|---|---|---|
| `K` | 32 random bytes | the group key; never leaves your devices |
| `groupId` | b64 of the first 16 bytes of `crypto_kdf_derive_from_key(32, 1, "tdgroup_", K)` | names the group on the server |
| `token` | `crypto_kdf_derive_from_key(32, 2, "tdauth__", K)` | proves membership; the server stores `sha256(token)` |
| `itemKey` | `crypto_kdf_derive_from_key(32, 3, "tditem__", K)` | encrypts item metadata |
| `nameKey` | `crypto_kdf_derive_from_key(32, 4, "tdname__", K)` | encrypts device names |

Each device also has its own `crypto_box` keypair (X25519). Its public key is registered with
the server so others can send it a new group key when a device is removed. A device id is 16
random bytes (b64).

## Linking a device

The link is `<server origin>/#pair=<b64 K>`. The key is in the fragment, which browsers don't
send. The server origin is the link's origin (scheme, host, port). Opening the link on an
iPhone opens the web app, which reads the fragment and removes it from the address bar.

## Joining from a computer

The other way round, for a computer that isn't set up when a phone (or any device) already is:

1. The computer makes a one-time `crypto_box` keypair `(E, e)` and shows
   `<server origin>/#join=<b64 E>` as a QR code. It asks the server for an answer,
   `GET /api/join/<b64 E>`, every 2 seconds (404 until there is one); after 10 minutes it
   replaces the code with a new one. (The desktop daemon offers the server it used last, or one
   set at build time with `-DTIDEDROP_DEFAULT_SERVER=…`.)
2. The device that's set up scans it (in the web app: *Add a Computer*), only accepts it for its
   own server, asks the user to confirm, and makes a random 6-digit `pin`
   (`randombytes_uniform(1000000)`, zero-padded). It sends
   `POST /api/join/<b64 E>` with its own credentials and body
   `{"sealed": "<b64 crypto_box_seal(answer, E)>"}`, where `answer` is the UTF-8 JSON
   `{"key": "<b64 K>", "pin": "<pin>"}`, and shows the PIN.
3. The computer opens the answer with `crypto_box_seal_open` and shows the PIN from it next to
   *Pair* and *It's Different*. It uses `K` (joins like a pairing link) only when the user has
   seen the same PIN on both screens and clicks *Pair*; otherwise it throws the answer away and
   shows a new code.

The server keeps one answer per `E`, in memory, for 10 minutes; a second answer is refused
(409), so someone who also saw the code can't replace the real one. Someone who answers first
with a key of their own gets refused from the user's device, which then shows no PIN, and their
random PIN almost never matches one the user's device shows; either way the user doesn't click
*Pair*.
Answering needs a group's credentials; reading needs none, since only the holder of `e` can
open it.

## Authentication

HTTP requests carry

    Authorization: Bearer <b64 token>
    X-TideDrop-Group: <groupId>
    X-TideDrop-Device: <deviceId>

The device must be registered (`POST /api/devices`) before anything else, except creating the
group. A WebSocket can't carry headers from a browser, so it authenticates with its first
message instead (below).

## Endpoints

| Method and path | Body / result |
|---|---|
| `POST /api/groups` | Header `X-TideDrop-Registration: <server's registration token>`. Body `{groupId, token}`. Creates the group. 409 if it exists. |
| `POST /api/devices` | Body `{deviceId, publicKey, name}` (`name` = sealed name, below). Registers or updates the calling device. A removed device id is refused (403). |
| `GET /api/devices` | `[{deviceId, publicKey, name, lastSeen, online}]` |
| `DELETE /api/devices/<own id>` | Leave the group. Only your own id; removing others is a rotation. |
| `GET /api/join/<b64 E>` | No credentials. `{sealed}`: the answer to a computer's join code, above. 404 until there is one. |
| `POST /api/join/<b64 E>` | Body `{sealed}`. Answers a computer's join code. 201; 409 if it was already answered. |
| `POST /api/rotate` | Remove devices and switch to a new group key, below. |
| `GET /api/rotation` | After a rotation, with the **old** group's credentials: `{groupId, sealedKey}` for the calling device. 404 when there is none for it (it was removed), 409 when the group wasn't rotated. |
| `POST /api/items` | Body: an item (below) without `ready`. 201. |
| `GET /api/items` | Items waiting for the calling device: `[item]`. |
| `PUT /api/blobs/<itemId>/<n>` | Raw bytes of chunk `n` (0-based, in order). The item is delivered after the last one. |
| `GET /api/blobs/<itemId>/<n>` | Raw bytes of chunk `n`. Only for recipients. |
| `POST /api/items/<itemId>/ack` | The calling device has the item. When every recipient has acked, the server deletes it. |
| `GET /api/health` | `{ok: true}` |

Errors are `{error: "<message>"}` with a 4xx/5xx status.

## Items

```json
{
  "id": "<b64 16 random bytes>",
  "kind": "clip" | "file",
  "meta": "<b64 nonce(24) || ciphertext>",
  "chunks": 0,
  "size": 0
}
```

`meta` is `crypto_aead_xchacha20poly1305_ietf_encrypt` of the metadata JSON with `itemKey`, a
random nonce and additional data `"tidedrop:item:" + groupId + ":" + id + ":" + senderDeviceId`
(ASCII). The server adds `from` (sender device id), `created` (ms) and `ready`.

Metadata JSON:

```json
{
  "type": "text" | "image" | "file",
  "text": "…",              // type text: the text itself (at most 1 MiB)
  "mime": "image/png",       // image/file
  "name": "photo.png",       // image/file
  "size": 12345,             // plaintext size, image/file
  "fileKey": "<b64 32>",     // image/file: secretstream key
  "header": "<b64 24>",      // image/file: secretstream header
  "created": 1733212800000
}
```

`chunks` and `size` are the number of chunks and the total ciphertext size of the blob (0 for
text). An image or file is encrypted with `crypto_secretstream_xchacha20poly1305` under its own
random `fileKey`; each chunk is one secretstream message of up to 4 MiB plaintext, the last one
tagged `FINAL`, the others `MESSAGE`. Each uploaded chunk is exactly one message's ciphertext
(plaintext + 17 bytes).

Rules on the server:

- Recipients are the group's devices other than the sender, when the item is created.
- An item with `chunks: 0` is delivered at once; otherwise after its last chunk arrives.
  Chunks must arrive in order; an upload that isn't finished within an hour is deleted.
- A new `clip` item deletes the same sender's earlier `clip` items that are still waiting:
  only the latest copy matters.
- An item is deleted when every recipient has acked it, or `ITEM_TTL` (default 24 h) after it
  was created, whichever comes first. Deleted means its record and chunks are removed from disk.
- `MAX_FILE_SIZE` (default 2 GiB) caps `size`; `MAX_GROUP_STORAGE` (default 4 GiB) caps what a
  group may have stored at once (413 when over).

## Device names

`name` = b64 of `nonce(24) || crypto_aead_xchacha20poly1305_ietf_encrypt(utf8 name, nameKey,
nonce, ad = "tidedrop:name:" + deviceId)`.

## WebSocket `/api/ws`

First message from the client:

```json
{"type": "auth", "group": "<groupId>", "device": "<deviceId>", "token": "<b64 token>"}
```

The server answers `{"type": "ready"}` or closes with code 4401. Then the server sends:

| Message | When |
|---|---|
| `{"type": "item", "item": {…}}` | An item for this device is ready |
| `{"type": "deleted", "id": "…"}` | A waiting item was replaced or expired |
| `{"type": "devices"}` | The device list changed (fetch it again) |
| `{"type": "rotated"}` | The group key changed; fetch `GET /api/rotation` with the old credentials |

The client may send `{"type": "ack", "id": "…"}` instead of the HTTP ack, and `{"type": "ping"}`
(answered with `{"type": "pong"}`). The server pings every 30 s and drops silent sockets.

## Removing a device (key rotation)

The removing device makes a new key `K'` and sends, with the current credentials:

```json
{
  "groupId": "<groupId of K'>",
  "token": "<b64 token of K'>",
  "remove": ["<deviceId>", …],
  "devices": {"<remaining deviceId>": {"sealedKey": "<b64 crypto_box_seal(K', its publicKey)>",
                                      "name": "<its name sealed with K''s nameKey>"}, …}
}
```

`devices` must list exactly the old group's devices minus `remove`. The server creates the new
group with those devices, marks the removed ids as refused, deletes the old group's items and
answers 200. The old group keeps only the sealed keys, for 30 days, so a remaining device that
was offline can pick its own up from `GET /api/rotation` with its old credentials and open it
with `crypto_box_seal_open`. Online devices get `{"type": "rotated"}`.

## Clipboard rules (clients)

- Desktop clients never send clipboard data that carries the MIME type
  `x-kde-passwordManagerHint` with the value `secret` (1Password, KeePassXC, Bitwarden and other
  password managers set it).
- A client remembers the id of each item it puts on the clipboard so it doesn't send it back.
