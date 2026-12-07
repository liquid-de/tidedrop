// SPDX-License-Identifier: GPL-3.0-or-later
// TideDrop's encryption, as described in PROTOCOL.md. Shared by the web app, the server's tests
// and scripts/make-vectors.js. Every function takes an initialised libsodium-wrappers instance.

export const CHUNK_SIZE = 4 * 1024 * 1024;
export const MAX_TEXT = 1024 * 1024;

const enc = new TextEncoder();
const dec = new TextDecoder();

export function b64(sodium, bytes) {
    return sodium.to_base64(bytes, sodium.base64_variants.URLSAFE_NO_PADDING);
}

export function unb64(sodium, text) {
    return sodium.from_base64(text, sodium.base64_variants.URLSAFE_NO_PADDING);
}

export function randomId(sodium) {
    return b64(sodium, sodium.randombytes_buf(16));
}

export function newGroupKey(sodium) {
    return sodium.randombytes_buf(32);
}

// The values every device derives from the group key K.
export function deriveGroup(sodium, K) {
    const kdf = (id, ctx) => sodium.crypto_kdf_derive_from_key(32, id, ctx, K);
    return {
        groupId: b64(sodium, kdf(1, 'tdgroup_').subarray(0, 16)),
        token: b64(sodium, kdf(2, 'tdauth__')),
        itemKey: kdf(3, 'tditem__'),
        nameKey: kdf(4, 'tdname__'),
    };
}

function seal(sodium, key, plaintext, ad) {
    const nonce = sodium.randombytes_buf(24);
    const ct = sodium.crypto_aead_xchacha20poly1305_ietf_encrypt(plaintext, ad, null, nonce, key);
    const out = new Uint8Array(24 + ct.length);
    out.set(nonce);
    out.set(ct, 24);
    return b64(sodium, out);
}

function open(sodium, key, sealed, ad) {
    const bytes = unb64(sodium, sealed);
    if (bytes.length < 24 + 16) throw new Error('ciphertext too short');
    return sodium.crypto_aead_xchacha20poly1305_ietf_decrypt(
        null, bytes.subarray(24), ad, bytes.subarray(0, 24), key);
}

export function sealName(sodium, nameKey, deviceId, name) {
    return seal(sodium, nameKey, enc.encode(name), enc.encode(`tidedrop:name:${deviceId}`));
}

export function openName(sodium, nameKey, deviceId, sealed) {
    return dec.decode(open(sodium, nameKey, sealed, enc.encode(`tidedrop:name:${deviceId}`)));
}

const metaAd = (groupId, itemId, sender) => enc.encode(`tidedrop:item:${groupId}:${itemId}:${sender}`);

export function sealMeta(sodium, itemKey, groupId, itemId, sender, meta) {
    return seal(sodium, itemKey, enc.encode(JSON.stringify(meta)), metaAd(groupId, itemId, sender));
}

export function openMeta(sodium, itemKey, groupId, itemId, sender, sealed) {
    return JSON.parse(dec.decode(open(sodium, itemKey, sealed, metaAd(groupId, itemId, sender))));
}

// Encrypts a whole blob in memory: returns the key and header for the metadata and the chunks
// to upload. (The desktop daemon streams instead; the format is the same.)
export function encryptBlob(sodium, bytes) {
    const fileKey = sodium.crypto_secretstream_xchacha20poly1305_keygen();
    const { state, header } = sodium.crypto_secretstream_xchacha20poly1305_init_push(fileKey);
    const chunks = [];
    const count = Math.max(1, Math.ceil(bytes.length / CHUNK_SIZE));
    for (let i = 0; i < count; i++) {
        const last = i === count - 1;
        const tag = last ? sodium.crypto_secretstream_xchacha20poly1305_TAG_FINAL
                         : sodium.crypto_secretstream_xchacha20poly1305_TAG_MESSAGE;
        const part = bytes.subarray(i * CHUNK_SIZE, Math.min(bytes.length, (i + 1) * CHUNK_SIZE));
        chunks.push(sodium.crypto_secretstream_xchacha20poly1305_push(state, part, null, tag));
    }
    return { fileKey: b64(sodium, fileKey), header: b64(sodium, header), chunks };
}

// Decrypts chunks one at a time. push(chunk) returns the plaintext; finished tells whether
// the FINAL chunk was seen (a stream without it was cut short).
export function blobDecryptor(sodium, fileKey, header) {
    const state = sodium.crypto_secretstream_xchacha20poly1305_init_pull(
        unb64(sodium, header), unb64(sodium, fileKey));
    const d = {
        finished: false,
        push(chunk) {
            if (d.finished) throw new Error('data after the final chunk');
            const r = sodium.crypto_secretstream_xchacha20poly1305_pull(state, chunk, null);
            if (!r) throw new Error('a chunk failed to decrypt');
            if (r.tag === sodium.crypto_secretstream_xchacha20poly1305_TAG_FINAL) d.finished = true;
            return r.message;
        },
    };
    return d;
}

// A device's own keypair, for receiving a new group key when another device is removed.
export function newDeviceKeys(sodium) {
    const kp = sodium.crypto_box_keypair();
    return { publicKey: b64(sodium, kp.publicKey), privateKey: b64(sodium, kp.privateKey) };
}

export function sealKeyFor(sodium, K, publicKey) {
    return b64(sodium, sodium.crypto_box_seal(K, unb64(sodium, publicKey)));
}

export function openSealedKey(sodium, sealed, publicKey, privateKey) {
    return sodium.crypto_box_seal_open(unb64(sodium, sealed), unb64(sodium, publicKey),
                                       unb64(sodium, privateKey));
}

export function pairingLink(sodium, origin, K) {
    return `${origin.replace(/\/+$/, '')}/#pair=${b64(sodium, K)}`;
}

// Returns {origin, K} or null.
export function parsePairingLink(sodium, link) {
    try {
        const url = new URL(link.trim());
        const m = /(?:^#|&)pair=([A-Za-z0-9_-]+)/.exec(url.hash);
        if (!m) return null;
        const K = unb64(sodium, m[1]);
        if (K.length !== 32) return null;
        return { origin: url.origin, K };
    } catch {
        return null;
    }
}

// ---------------------------------------------------------------- joining from a computer
// A computer that isn't set up shows <origin>/#join=<b64 one-time public key>. A device in the
// group answers with {key, pin} sealed to that key; the computer asks for the PIN, which the
// answering device shows, before it uses the key.

export const PIN_DIGITS = 6;

export function joinLink(origin, publicKey) {
    return `${origin.replace(/\/+$/, '')}/#join=${publicKey}`;
}

// Returns {origin, publicKey} (publicKey as b64) or null.
export function parseJoinLink(sodium, link) {
    try {
        const url = new URL(link.trim());
        const m = /(?:^#|&)join=([A-Za-z0-9_-]{43})(?:&|$)/.exec(url.hash);
        if (!m || unb64(sodium, m[1]).length !== 32) return null;
        return { origin: url.origin, publicKey: m[1] };
    } catch {
        return null;
    }
}

export function newPin(sodium) {
    return String(sodium.randombytes_uniform(10 ** PIN_DIGITS)).padStart(PIN_DIGITS, '0');
}

export function sealJoinAnswer(sodium, K, pin, publicKey) {
    const answer = enc.encode(JSON.stringify({ key: b64(sodium, K), pin }));
    return b64(sodium, sodium.crypto_box_seal(answer, unb64(sodium, publicKey)));
}

// Returns {K, pin} or null.
export function openJoinAnswer(sodium, sealed, publicKey, privateKey) {
    try {
        const a = JSON.parse(dec.decode(sodium.crypto_box_seal_open(
            unb64(sodium, sealed), unb64(sodium, publicKey), unb64(sodium, privateKey))));
        const K = unb64(sodium, a.key);
        if (K.length !== 32 || typeof a.pin !== 'string' || !/^\d+$/.test(a.pin)) return null;
        return { K, pin: a.pin };
    } catch {
        return null;
    }
}
