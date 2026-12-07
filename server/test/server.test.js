// SPDX-License-Identifier: GPL-3.0-or-later
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';
import { mkdtemp, readdir, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { after, before, describe, test } from 'node:test';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import WebSocket from 'ws';
import { createTideDropServer } from '../src/app.js';
import * as td from '../../web/crypto.js';

const here = path.dirname(fileURLToPath(import.meta.url));
// The package's ESM build imports a file it doesn't ship, so load the CommonJS one.
const sodium = createRequire(import.meta.url)('libsodium-wrappers');
const REG = 'registration-secret';

let app, base, dataDir;

before(async () => {
    await sodium.ready;
    dataDir = await mkdtemp(path.join(tmpdir(), 'tidedrop-test-'));
    app = createTideDropServer({
        dataDir,
        webDir: path.resolve(here, '../../web'),
        registrationToken: REG,
        maxFileSize: 20 * 1024 * 1024,
        maxGroupStorage: 40 * 1024 * 1024,
        sweepIntervalMs: 3600e3,
        log: () => {},
    });
    const { port } = await app.start(0, '127.0.0.1');
    base = `http://127.0.0.1:${port}`;
});

after(async () => {
    await app.close();
    await rm(dataDir, { recursive: true, force: true });
});

// A test device: keys, credentials, HTTP helpers and a WebSocket inbox.
class Device {
    constructor(K, name) {
        this.setKey(K);
        this.id = td.randomId(sodium);
        this.name = name;
        this.keys = td.newDeviceKeys(sodium);
        this.inbox = [];
        this.waiters = [];
    }
    setKey(K) {
        this.K = K;
        Object.assign(this, td.deriveGroup(sodium, K));
    }
    headers(extra = {}) {
        return {
            Authorization: `Bearer ${this.token}`,
            'X-TideDrop-Group': this.groupId,
            'X-TideDrop-Device': this.id,
            ...extra,
        };
    }
    async req(method, p, body, extra) {
        const isJson = body !== undefined && !(body instanceof Uint8Array);
        const res = await fetch(base + p, {
            method,
            headers: this.headers(isJson ? { 'Content-Type': 'application/json', ...extra } : extra),
            body: isJson ? JSON.stringify(body) : body,
        });
        const type = res.headers.get('content-type') ?? '';
        const data = type.includes('json') ? await res.json() : new Uint8Array(await res.arrayBuffer());
        return { status: res.status, data };
    }
    async createGroup() {
        const res = await fetch(`${base}/api/groups`, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json', 'X-TideDrop-Registration': REG },
            body: JSON.stringify({ groupId: this.groupId, token: this.token }),
        });
        assert.equal(res.status, 201);
    }
    async register() {
        const r = await this.req('POST', '/api/devices', {
            deviceId: this.id, publicKey: this.keys.publicKey,
            name: td.sealName(sodium, this.nameKey, this.id, this.name),
        });
        assert.equal(r.status, 200, JSON.stringify(r.data));
    }
    connect() {
        return new Promise((resolve, reject) => {
            this.ws = new WebSocket(`${base.replace('http', 'ws')}/api/ws`);
            this.ws.on('open', () => this.ws.send(JSON.stringify({
                type: 'auth', group: this.groupId, device: this.id, token: this.token,
            })));
            this.ws.on('message', (d) => {
                const msg = JSON.parse(d.toString());
                if (msg.type === 'ready') return resolve();
                this.inbox.push(msg);
                this.waiters = this.waiters.filter((w) => !w(msg));
            });
            this.ws.on('close', (code) => { this.closeCode = code; reject(new Error(`closed ${code}`)); });
        });
    }
    // Resolves with the next message (already received or future) matching pred.
    next(pred, ms = 3000) {
        const found = this.inbox.findIndex(pred);
        if (found >= 0) return Promise.resolve(this.inbox.splice(found, 1)[0]);
        return new Promise((resolve, reject) => {
            const t = setTimeout(() => reject(new Error('timed out waiting for a message')), ms);
            this.waiters.push((msg) => {
                if (!pred(msg)) return false;
                clearTimeout(t);
                this.inbox.splice(this.inbox.indexOf(msg), 1);
                resolve(msg);
                return true;
            });
        });
    }
    disconnect() {
        this.ws?.removeAllListeners('close');
        this.ws?.close();
        this.ws = null;
    }
    async sendText(text, kind = 'clip') {
        const id = td.randomId(sodium);
        const meta = td.sealMeta(sodium, this.itemKey, this.groupId, id, this.id,
                                 { type: 'text', text, created: Date.now() });
        const r = await this.req('POST', '/api/items', { id, kind, meta, chunks: 0, size: 0 });
        assert.equal(r.status, 201, JSON.stringify(r.data));
        return id;
    }
    async sendFile(bytes, name) {
        const id = td.randomId(sodium);
        const blob = td.encryptBlob(sodium, bytes);
        const meta = td.sealMeta(sodium, this.itemKey, this.groupId, id, this.id, {
            type: 'file', name, mime: 'application/octet-stream', size: bytes.length,
            fileKey: blob.fileKey, header: blob.header, created: Date.now(),
        });
        const size = blob.chunks.reduce((n, c) => n + c.length, 0);
        const r = await this.req('POST', '/api/items', { id, kind: 'file', meta, chunks: blob.chunks.length, size });
        assert.equal(r.status, 201, JSON.stringify(r.data));
        return { id, blob };
    }
    open(item) {
        return td.openMeta(sodium, this.itemKey, this.groupId, item.id, item.from, item.meta);
    }
}

// libsodium.js makes big random buffers slowly; test data doesn't need it.
const bytesOf = (n) => new Uint8Array(randomBytes(n));
const isItem = (msg) => msg.type === 'item';
const blobDirs = async () => (await readdir(path.join(dataDir, 'blobs'))).sort();
const itemCount = () => app.db.prepare('SELECT COUNT(*) AS n FROM items').get().n;

async function newGroup(...names) {
    const K = td.newGroupKey(sodium);
    const devices = names.map((n) => new Device(K, n));
    await devices[0].createGroup();
    for (const d of devices) await d.register();
    return devices;
}

describe('groups and devices', () => {
    test('health and static files', async () => {
        assert.deepEqual(await (await fetch(`${base}/api/health`)).json(), { ok: true });
        const res = await fetch(`${base}/../../package.json`);
        assert.equal(res.status, 404);
    });

    test('creating a group needs the registration token', async () => {
        const d = new Device(td.newGroupKey(sodium), 'x');
        const bad = await fetch(`${base}/api/groups`, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json', 'X-TideDrop-Registration': 'nope' },
            body: JSON.stringify({ groupId: d.groupId, token: d.token }),
        });
        assert.equal(bad.status, 403);
        await d.createGroup();
        const again = await fetch(`${base}/api/groups`, {
            method: 'POST',
            headers: { 'Content-Type': 'application/json', 'X-TideDrop-Registration': REG },
            body: JSON.stringify({ groupId: d.groupId, token: d.token }),
        });
        assert.equal(again.status, 409);
    });

    test('devices register and list with encrypted names', async () => {
        const [a, b] = await newGroup('Desktop', 'iPhone');
        const r = await a.req('GET', '/api/devices');
        assert.equal(r.status, 200);
        const names = r.data.map((d) => td.openName(sodium, a.nameKey, d.deviceId, d.name)).sort();
        assert.deepEqual(names, ['Desktop', 'iPhone']);
        assert.ok(!JSON.stringify(r.data).includes('iPhone'));
        assert.ok(r.data.find((d) => d.deviceId === b.id).publicKey);
    });

    test('wrong token and unregistered devices are refused', async () => {
        const [a] = await newGroup('A');
        const stranger = new Device(td.newGroupKey(sodium), 'S');
        stranger.groupId = a.groupId;
        assert.equal((await stranger.req('GET', '/api/devices')).status, 401);
        const unregistered = new Device(a.K, 'U');
        assert.equal((await unregistered.req('GET', '/api/devices')).status, 403);
    });

    test('a WebSocket with bad credentials is closed', async () => {
        const [a] = await newGroup('A');
        const bad = new Device(td.newGroupKey(sodium), 'bad');
        bad.groupId = a.groupId;
        await assert.rejects(bad.connect());
        assert.equal(bad.closeCode, 4401);
    });
});

describe('items', () => {
    test('text reaches the other device and is deleted after its ack', async () => {
        const [a, b] = await newGroup('A', 'B');
        await b.connect();
        const id = await a.sendText('hello from A');
        const { item } = await b.next(isItem);
        assert.equal(item.id, id);
        assert.equal(item.from, a.id);
        assert.deepEqual(b.open(item).text, 'hello from A');
        assert.ok(!item.meta.includes('hello'));
        assert.equal(itemCount(), 1);
        assert.equal((await b.req('POST', `/api/items/${id}/ack`)).status, 200);
        assert.equal(itemCount(), 0);
        b.disconnect();
    });

    test('deleted only after every recipient acked', async () => {
        const [a, b, c] = await newGroup('A', 'B', 'C');
        const id = await a.sendText('for two');
        assert.equal((await b.req('GET', '/api/items')).data.length, 1);
        await b.req('POST', `/api/items/${id}/ack`);
        assert.equal(itemCount(), 1);
        assert.equal((await b.req('GET', '/api/items')).data.length, 0);
        const waiting = (await c.req('GET', '/api/items')).data;
        assert.equal(waiting.length, 1);
        await c.req('POST', `/api/items/${id}/ack`);
        assert.equal(itemCount(), 0);
    });

    test('a sender with no other devices stores nothing', async () => {
        const [a] = await newGroup('alone');
        await a.sendText('nobody');
        assert.equal(itemCount(), 0);
    });

    test('a newer clip replaces the sender\'s older waiting one', async () => {
        const [a, b] = await newGroup('A', 'B');
        await a.sendText('first');
        await a.sendText('second');
        const waiting = (await b.req('GET', '/api/items')).data;
        assert.equal(waiting.length, 1);
        assert.equal(b.open(waiting[0]).text, 'second');
        await b.req('POST', `/api/items/${waiting[0].id}/ack`);
        assert.equal(itemCount(), 0);
    });

    test('files arrive after the last chunk and leave nothing behind', async () => {
        const [a, b] = await newGroup('A', 'B');
        await b.connect();
        const bytes = bytesOf(9 * 1024 * 1024 + 123);
        const { id, blob } = await a.sendFile(bytes, 'big.bin');
        assert.equal(blob.chunks.length, 3);
        for (let n = 0; n < 3; n++) {
            assert.equal(b.inbox.filter(isItem).length, 0);
            const r = await a.req('PUT', `/api/blobs/${id}/${n}`, blob.chunks[n]);
            assert.equal(r.status, 200, JSON.stringify(r.data));
        }
        const { item } = await b.next(isItem);
        const meta = b.open(item);
        assert.equal(meta.name, 'big.bin');
        const dec = td.blobDecryptor(sodium, meta.fileKey, meta.header);
        const out = [];
        for (let n = 0; n < item.chunks; n++) {
            const r = await b.req('GET', `/api/blobs/${id}/${n}`);
            assert.equal(r.status, 200);
            out.push(dec.push(r.data));
        }
        assert.ok(dec.finished);
        assert.deepEqual(Buffer.concat(out), Buffer.from(bytes));
        assert.deepEqual(await blobDirs(), [id]);
        await b.req('POST', `/api/items/${id}/ack`);
        assert.deepEqual(await blobDirs(), []);
        b.disconnect();
    });

    test('chunks must come in order, fit, and only from the sender', async () => {
        const [a, b] = await newGroup('A', 'B');
        const { id, blob } = await a.sendFile(bytesOf(5 * 1024 * 1024), 'f');
        assert.equal((await a.req('PUT', `/api/blobs/${id}/1`, blob.chunks[1])).status, 409);
        assert.equal((await b.req('PUT', `/api/blobs/${id}/0`, blob.chunks[0])).status, 404);
        const tooBig = new Uint8Array(4 * 1024 * 1024 + 18);
        assert.equal((await a.req('PUT', `/api/blobs/${id}/0`, tooBig)).status, 413);
        assert.equal((await b.req('GET', `/api/blobs/${id}/0`)).status, 404); // not ready yet
        assert.equal((await a.req('PUT', `/api/blobs/${id}/0`, blob.chunks[0])).status, 200);
        assert.equal((await a.req('PUT', `/api/blobs/${id}/1`, blob.chunks[1])).status, 200);
        assert.equal((await a.req('PUT', `/api/blobs/${id}/2`, blob.chunks[1])).status, 409);
        const [item] = (await b.req('GET', '/api/items')).data;
        await b.req('POST', `/api/items/${item.id}/ack`);
    });

    test('size limits', async () => {
        const [a] = await newGroup('A', 'B');
        const meta = td.sealMeta(sodium, a.itemKey, a.groupId, 'x', a.id, {});
        const big = 25 * 1024 * 1024;
        const r = await a.req('POST', '/api/items', {
            id: td.randomId(sodium), kind: 'file', meta, chunks: 7, size: big,
        });
        assert.equal(r.status, 413);
        const wrong = await a.req('POST', '/api/items', {
            id: td.randomId(sodium), kind: 'file', meta, chunks: 1, size: 9 * 1024 * 1024,
        });
        assert.equal(wrong.status, 400);
    });

    test('items expire after the TTL, and waiting devices are told', async () => {
        const [a, b] = await newGroup('A', 'B');
        const { id, blob } = await a.sendFile(bytesOf(100), 'small');
        await a.req('PUT', `/api/blobs/${id}/0`, blob.chunks[0]);
        await b.connect();
        app.db.prepare('UPDATE items SET created = created - ? WHERE id = ?').run(25 * 3600e3, id);
        await app.sweep();
        assert.deepEqual(await b.next((m) => m.type === 'deleted'), { type: 'deleted', id });
        assert.equal(itemCount(), 0);
        assert.deepEqual(await blobDirs(), []);
        b.disconnect();
    });

    test('unfinished uploads are swept after an hour', async () => {
        const [a] = await newGroup('A', 'B');
        const { id, blob } = await a.sendFile(bytesOf(5 * 1024 * 1024), 'half');
        await a.req('PUT', `/api/blobs/${id}/0`, blob.chunks[0]);
        app.db.prepare('UPDATE items SET created = created - ? WHERE id = ?').run(2 * 3600e3, id);
        await app.sweep();
        assert.equal(itemCount(), 0);
        assert.deepEqual(await blobDirs(), []);
    });
});

describe('leaving and removing devices', () => {
    test('a device can leave; its waiting items go with it', async () => {
        const [a, b] = await newGroup('A', 'B');
        await a.sendText('to B');
        await a.req('DELETE', `/api/devices/${a.id}`);
        assert.equal(itemCount(), 0);
        assert.equal((await a.req('GET', '/api/devices')).status, 403);
        const list = (await b.req('GET', '/api/devices')).data;
        assert.deepEqual(list.map((d) => d.deviceId), [b.id]);
        assert.equal((await a.req('DELETE', `/api/devices/${b.id}`)).status, 403);
    });

    test('removing a device rotates the key; offline devices pick up the new one', async () => {
        const [a, b, c] = await newGroup('A', 'B', 'C');
        await c.connect();
        await a.sendText('old secret');

        const K2 = td.newGroupKey(sodium);
        const g2 = td.deriveGroup(sodium, K2);
        const devices = {};
        for (const d of [a, b]) {
            devices[d.id] = {
                sealedKey: td.sealKeyFor(sodium, K2, d.keys.publicKey),
                name: td.sealName(sodium, g2.nameKey, d.id, d.name),
            };
        }
        const closed = new Promise((resolve) => c.ws.once('close', resolve));
        const r = await a.req('POST', '/api/rotate', {
            groupId: g2.groupId, token: g2.token, remove: [c.id], devices,
        });
        assert.equal(r.status, 200, JSON.stringify(r.data));
        assert.equal(await closed, 4403);
        assert.equal(itemCount(), 0);

        // B was offline: the old credentials now only lead to its sealed key.
        assert.equal((await b.req('GET', '/api/devices')).status, 410);
        const rot = await b.req('GET', '/api/rotation');
        assert.equal(rot.status, 200);
        assert.equal(rot.data.groupId, g2.groupId);
        const opened = td.openSealedKey(sodium, rot.data.sealedKey, b.keys.publicKey, b.keys.privateKey);
        b.setKey(opened);
        assert.equal(b.groupId, g2.groupId);
        const list = (await b.req('GET', '/api/devices')).data;
        assert.deepEqual(list.map((d) => td.openName(sodium, b.nameKey, d.deviceId, d.name)).sort(), ['A', 'B']);

        // C gets nothing, and can't come back even with the new key.
        assert.equal((await c.req('GET', '/api/rotation')).status, 403);
        c.setKey(K2);
        assert.equal((await c.req('POST', '/api/devices', {
            deviceId: c.id, publicKey: c.keys.publicKey, name: 'x',
        })).status, 403);

        // The new group works.
        a.setKey(K2);
        await b.connect();
        await a.sendText('new');
        const { item } = await b.next(isItem);
        assert.equal(b.open(item).text, 'new');
        b.disconnect();
    });

    test('a rotation must account for every device', async () => {
        const [a, b] = await newGroup('A', 'B', 'C');
        const K2 = td.newGroupKey(sodium);
        const g2 = td.deriveGroup(sodium, K2);
        const r = await a.req('POST', '/api/rotate', {
            groupId: g2.groupId, token: g2.token, remove: [], devices: {
                [a.id]: { sealedKey: 'x', name: 'x' }, [b.id]: { sealedKey: 'x', name: 'x' },
            },
        });
        assert.equal(r.status, 409);
    });
});

describe('joining from a computer', () => {
    test('a phone answers the computer\'s code; only the computer can open it', async () => {
        const [phone] = await newGroup('iPhone');
        const pc = td.newDeviceKeys(sodium);
        const link = td.joinLink(base, pc.publicKey);
        const parsed = td.parseJoinLink(sodium, link);
        assert.deepEqual(parsed, { origin: base, publicKey: pc.publicKey });
        assert.equal(td.parseJoinLink(sodium, `${base}/#join=short`), null);

        const waiting = await fetch(`${base}/api/join/${pc.publicKey}`);
        assert.equal(waiting.status, 404);

        const pin = td.newPin(sodium);
        assert.match(pin, /^\d{6}$/);
        const sealed = td.sealJoinAnswer(sodium, phone.K, pin, pc.publicKey);
        assert.equal((await phone.req('POST', `/api/join/${pc.publicKey}`, { sealed })).status, 201);
        // One answer per code: someone else who saw it can't replace it.
        assert.equal((await phone.req('POST', `/api/join/${pc.publicKey}`, { sealed })).status, 409);

        const got = await (await fetch(`${base}/api/join/${pc.publicKey}`)).json();
        const answer = td.openJoinAnswer(sodium, got.sealed, pc.publicKey, pc.privateKey);
        assert.equal(answer.pin, pin);
        assert.deepEqual([...answer.K], [...phone.K]);
        const other = td.newDeviceKeys(sodium);
        assert.equal(td.openJoinAnswer(sodium, got.sealed, other.publicKey, other.privateKey), null);

        // The computer joins with the key like any device.
        const joined = new Device(answer.K, 'PC');
        await joined.register();
    });

    test('only a device in a group can answer, and answers expire', async () => {
        const pc = td.newDeviceKeys(sodium);
        const stranger = new Device(td.newGroupKey(sodium), 'S');
        const sealed = td.sealJoinAnswer(sodium, stranger.K, '000000', pc.publicKey);
        assert.equal((await stranger.req('POST', `/api/join/${pc.publicKey}`, { sealed })).status, 401);

        const [phone] = await newGroup('iPhone');
        assert.equal((await phone.req('POST', '/api/join/nope', { sealed })).status, 400);
        assert.equal((await phone.req('POST', `/api/join/${pc.publicKey}`, { sealed })).status, 201);
        const realNow = Date.now;
        Date.now = () => realNow() + 11 * 60e3;
        try {
            assert.equal((await fetch(`${base}/api/join/${pc.publicKey}`)).status, 404);
        } finally {
            Date.now = realNow;
        }
    });
});
