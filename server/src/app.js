// SPDX-License-Identifier: GPL-3.0-or-later
// The TideDrop relay: HTTP API, WebSocket push and the web app's static files. See PROTOCOL.md.
import { createHash, timingSafeEqual } from 'node:crypto';
import { createReadStream, createWriteStream } from 'node:fs';
import { mkdir, readdir, rename, rm, stat } from 'node:fs/promises';
import http from 'node:http';
import path from 'node:path';
import { pipeline } from 'node:stream/promises';
import { WebSocketServer } from 'ws';
import { openDb, tx } from './db.js';

export const CHUNK_SIZE = 4 * 1024 * 1024;
const CHUNK_MAX = CHUNK_SIZE + 17;            // one secretstream message
const ID = /^[A-Za-z0-9_-]{22}$/;            // 16 bytes, b64
const KEY = /^[A-Za-z0-9_-]{43}$/;           // 32 bytes, b64
const SEALED = /^[A-Za-z0-9_-]{1,2048}$/;
const META = /^[A-Za-z0-9_-]+$/;

class HttpError extends Error {
    constructor(status, message) {
        super(message);
        this.status = status;
    }
}

const sha256 = (s) => createHash('sha256').update(s).digest();

export function createTideDropServer(options) {
    const config = {
        itemTtlMs: 24 * 3600e3,
        uploadTimeoutMs: 3600e3,
        rotationKeepMs: 30 * 24 * 3600e3,
        joinTtlMs: 10 * 60e3,
        maxJoins: 10000,
        maxFileSize: 2 * 1024 ** 3,
        maxGroupStorage: 4 * 1024 ** 3,
        sweepIntervalMs: 60e3,
        log: (...a) => console.log(...a),
        ...options,
    };
    const blobRoot = path.join(config.dataDir, 'blobs');
    const db = openDb(path.join(config.dataDir, 'tidedrop.db'));

    const q = {
        group: db.prepare('SELECT * FROM groups WHERE id = ?'),
        insertGroup: db.prepare('INSERT INTO groups (id, token_hash, created) VALUES (?, ?, ?)'),
        device: db.prepare('SELECT * FROM devices WHERE group_id = ? AND device_id = ?'),
        devices: db.prepare('SELECT * FROM devices WHERE group_id = ? ORDER BY device_id'),
        upsertDevice: db.prepare(`INSERT INTO devices (group_id, device_id, public_key, name, last_seen)
            VALUES (?, ?, ?, ?, ?) ON CONFLICT (group_id, device_id)
            DO UPDATE SET public_key = excluded.public_key, name = excluded.name, last_seen = excluded.last_seen`),
        touchDevice: db.prepare('UPDATE devices SET last_seen = ? WHERE group_id = ? AND device_id = ?'),
        deleteDevice: db.prepare('DELETE FROM devices WHERE group_id = ? AND device_id = ?'),
        isRemoved: db.prepare('SELECT 1 FROM removed WHERE group_id = ? AND device_id = ?'),
        insertRemoved: db.prepare('INSERT OR IGNORE INTO removed (group_id, device_id) VALUES (?, ?)'),
        removedOf: db.prepare('SELECT device_id FROM removed WHERE group_id = ?'),
        sealedKey: db.prepare('SELECT sealed_key FROM sealed_keys WHERE group_id = ? AND device_id = ?'),
        insertSealed: db.prepare('INSERT INTO sealed_keys (group_id, device_id, sealed_key) VALUES (?, ?, ?)'),
        markRotated: db.prepare('UPDATE groups SET rotated_to = ?, rotated_at = ? WHERE id = ?'),
        deleteGroup: db.prepare('DELETE FROM groups WHERE id = ?'),
        oldRotated: db.prepare('SELECT id FROM groups WHERE rotated_at IS NOT NULL AND rotated_at < ?'),
        item: db.prepare('SELECT * FROM items WHERE id = ?'),
        insertItem: db.prepare(`INSERT INTO items (id, group_id, sender, kind, meta, chunks, size, created, ready)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)`),
        insertRecipient: db.prepare('INSERT INTO recipients (item_id, device_id) VALUES (?, ?)'),
        recipients: db.prepare('SELECT * FROM recipients WHERE item_id = ?'),
        recipient: db.prepare('SELECT * FROM recipients WHERE item_id = ? AND device_id = ?'),
        ack: db.prepare('UPDATE recipients SET acked = 1 WHERE item_id = ? AND device_id = ?'),
        unacked: db.prepare('SELECT COUNT(*) AS n FROM recipients WHERE item_id = ? AND acked = 0'),
        dropRecipient: db.prepare('DELETE FROM recipients WHERE device_id = ? AND item_id IN (SELECT id FROM items WHERE group_id = ?)'),
        groupItems: db.prepare('SELECT id FROM items WHERE group_id = ?'),
        groupStorage: db.prepare('SELECT COALESCE(SUM(size), 0) AS n FROM items WHERE group_id = ?'),
        senderClips: db.prepare("SELECT id FROM items WHERE group_id = ? AND sender = ? AND kind = 'clip'"),
        waiting: db.prepare(`SELECT items.* FROM items JOIN recipients ON recipients.item_id = items.id
            WHERE items.group_id = ? AND recipients.device_id = ? AND recipients.acked = 0 AND items.ready = 1
            ORDER BY items.created`),
        markReceived: db.prepare('UPDATE items SET received = received + 1 WHERE id = ?'),
        markReady: db.prepare('UPDATE items SET ready = 1 WHERE id = ?'),
        expired: db.prepare('SELECT id FROM items WHERE created < ? OR (ready = 0 AND created < ?)'),
        allItems: db.prepare('SELECT id FROM items'),
    };

    // ------------------------------------------------------------------ sockets

    // groupId → deviceId → Set<WebSocket>
    const sockets = new Map();
    const socketsOf = (groupId, deviceId) => sockets.get(groupId)?.get(deviceId) ?? new Set();
    const online = (groupId, deviceId) => socketsOf(groupId, deviceId).size > 0;

    function send(groupId, deviceId, message) {
        const data = JSON.stringify(message);
        for (const ws of socketsOf(groupId, deviceId)) if (ws.readyState === ws.OPEN) ws.send(data);
    }
    function sendGroup(groupId, message, except) {
        for (const deviceId of sockets.get(groupId)?.keys() ?? []) {
            if (deviceId !== except) send(groupId, deviceId, message);
        }
    }
    function closeDevice(groupId, deviceId, code, reason) {
        for (const ws of socketsOf(groupId, deviceId)) ws.close(code, reason);
    }

    // ------------------------------------------------------------------ joining from a computer

    // A computer that wants to join shows its one-time public key; a device in the group answers
    // with the group key sealed to it. The answers live only in memory, briefly.
    // publicKey → {sealed, expires}
    const joins = new Map();
    function sweepJoins(now = Date.now()) {
        for (const [k, v] of joins) if (v.expires <= now) joins.delete(k);
    }

    // ------------------------------------------------------------------ items

    const publicItem = (row) => ({
        id: row.id, kind: row.kind, meta: row.meta, chunks: row.chunks, size: row.size,
        from: row.sender, created: row.created, ready: !!row.ready,
    });

    async function deleteItem(id, notify = true) {
        const row = q.item.get(id);
        if (!row) return;
        const waitingFor = q.recipients.all(id).filter((r) => !r.acked).map((r) => r.device_id);
        db.prepare('DELETE FROM items WHERE id = ?').run(id);
        await rm(path.join(blobRoot, id), { recursive: true, force: true });
        if (notify && row.ready) {
            for (const deviceId of waitingFor) send(row.group_id, deviceId, { type: 'deleted', id });
        }
    }

    function deliver(row) {
        const item = publicItem({ ...row, ready: 1 });
        for (const r of q.recipients.all(row.id)) {
            if (!r.acked) send(row.group_id, r.device_id, { type: 'item', item });
        }
    }

    async function ack(groupId, deviceId, id) {
        const row = q.item.get(id);
        if (!row || row.group_id !== groupId) throw new HttpError(404, 'no such item');
        if (!q.recipient.get(id, deviceId)) throw new HttpError(403, 'not a recipient');
        q.ack.run(id, deviceId);
        if (q.unacked.get(id).n === 0) await deleteItem(id, false);
    }

    async function sweep() {
        const now = Date.now();
        for (const { id } of q.expired.all(now - config.itemTtlMs, now - config.uploadTimeoutMs)) {
            await deleteItem(id);
        }
        for (const { id } of q.oldRotated.all(now - config.rotationKeepMs)) q.deleteGroup.run(id);
        sweepJoins(now);
    }

    // ------------------------------------------------------------------ auth

    function checkToken(group, token) {
        if (typeof token !== 'string' || !KEY.test(token)) return false;
        return timingSafeEqual(sha256(token), Buffer.from(group.token_hash, 'hex'));
    }

    // Returns {group, deviceId}. Device must be registered unless opts.register; the group must
    // not be rotated unless opts.rotated.
    function authenticate({ groupId, deviceId, token }, opts = {}) {
        if (!ID.test(groupId ?? '') || !ID.test(deviceId ?? '')) throw new HttpError(401, 'missing credentials');
        const group = q.group.get(groupId);
        if (!group || !checkToken(group, token)) throw new HttpError(401, 'bad credentials');
        if (group.rotated_to && !opts.rotated) throw new HttpError(410, 'the group key was changed');
        if (!group.rotated_to && opts.rotated) throw new HttpError(409, 'the group key was not changed');
        if (q.isRemoved.get(groupId, deviceId)) throw new HttpError(403, 'this device was removed');
        if (!opts.register && !opts.rotated) {
            if (!q.device.get(groupId, deviceId)) throw new HttpError(403, 'device not registered');
            q.touchDevice.run(Date.now(), groupId, deviceId);
        }
        return { group, deviceId };
    }

    function credentialsOf(req) {
        const m = /^Bearer\s+(\S+)$/.exec(req.headers.authorization ?? '');
        return {
            groupId: req.headers['x-tidedrop-group'],
            deviceId: req.headers['x-tidedrop-device'],
            token: m?.[1],
        };
    }

    // ------------------------------------------------------------------ HTTP helpers

    async function readJson(req, limit = 64 * 1024) {
        let size = 0;
        const parts = [];
        for await (const part of req) {
            size += part.length;
            if (size > limit) throw new HttpError(413, 'request too large');
            parts.push(part);
        }
        try {
            const v = JSON.parse(Buffer.concat(parts).toString('utf8'));
            if (typeof v !== 'object' || v === null) throw new Error();
            return v;
        } catch {
            throw new HttpError(400, 'expected a JSON object');
        }
    }

    function json(res, status, body) {
        const data = JSON.stringify(body);
        res.writeHead(status, {
            'Content-Type': 'application/json; charset=utf-8',
            'Content-Length': Buffer.byteLength(data),
            'Cache-Control': 'no-store',
        });
        res.end(data);
    }

    // ------------------------------------------------------------------ API

    async function api(req, res, url) {
        const parts = url.pathname.split('/').filter(Boolean).slice(1); // after "api"
        const route = `${req.method} /${parts.map((p, i) => (i === 0 ? p : ':')).join('/')}`;

        if (route === 'GET /health') return json(res, 200, { ok: true });

        if (route === 'POST /groups') {
            const reg = req.headers['x-tidedrop-registration'];
            if (!config.registrationToken || typeof reg !== 'string'
                || !timingSafeEqual(sha256(reg), sha256(config.registrationToken))) {
                throw new HttpError(403, 'wrong registration token');
            }
            const body = await readJson(req);
            if (!ID.test(body.groupId ?? '') || !KEY.test(body.token ?? '')) throw new HttpError(400, 'bad group');
            if (q.group.get(body.groupId)) throw new HttpError(409, 'group exists');
            q.insertGroup.run(body.groupId, sha256(body.token).toString('hex'), Date.now());
            config.log(`group created`);
            return json(res, 201, {});
        }

        // Needs no credentials: the computer asking isn't in a group yet. The answer is sealed to
        // its key, so only it can open it.
        if (route === 'GET /join/:') {
            sweepJoins();
            const answer = KEY.test(parts[1] ?? '') && joins.get(parts[1]);
            if (!answer) throw new HttpError(404, 'no answer yet');
            return json(res, 200, { sealed: answer.sealed });
        }

        const creds = credentialsOf(req);

        if (route === 'GET /rotation') {
            const { group, deviceId } = authenticate(creds, { rotated: true });
            const row = q.sealedKey.get(group.id, deviceId);
            if (!row) throw new HttpError(404, 'no new key for this device');
            return json(res, 200, { groupId: group.rotated_to, sealedKey: row.sealed_key });
        }

        if (route === 'POST /devices') {
            const { group, deviceId } = authenticate(creds, { register: true });
            const body = await readJson(req);
            if (body.deviceId !== deviceId) throw new HttpError(400, 'deviceId must match the header');
            if (!KEY.test(body.publicKey ?? '') || !SEALED.test(body.name ?? '')) throw new HttpError(400, 'bad device');
            q.upsertDevice.run(group.id, deviceId, body.publicKey, body.name, Date.now());
            sendGroup(group.id, { type: 'devices' });
            return json(res, 200, {});
        }

        const { group, deviceId } = authenticate(creds);

        if (route === 'GET /devices') {
            return json(res, 200, q.devices.all(group.id).map((d) => ({
                deviceId: d.device_id, publicKey: d.public_key, name: d.name,
                lastSeen: d.last_seen, online: online(group.id, d.device_id),
            })));
        }

        if (route === 'DELETE /devices/:') {
            if (parts[1] !== deviceId) throw new HttpError(403, 'remove other devices with a key rotation');
            q.deleteDevice.run(group.id, deviceId);
            q.dropRecipient.run(deviceId, group.id);
            for (const { id } of q.groupItems.all(group.id)) {
                const row = q.item.get(id);
                if (row.sender === deviceId || q.unacked.get(id).n === 0) await deleteItem(id);
            }
            sendGroup(group.id, { type: 'devices' }, deviceId);
            return json(res, 200, {});
        }

        if (route === 'POST /join/:') {
            if (!KEY.test(parts[1] ?? '')) throw new HttpError(400, 'bad public key');
            const body = await readJson(req);
            if (!SEALED.test(body.sealed ?? '')) throw new HttpError(400, 'bad answer');
            sweepJoins();
            if (joins.has(parts[1])) throw new HttpError(409, 'this code was already answered');
            if (joins.size >= config.maxJoins) throw new HttpError(503, 'too many computers are joining; try again later');
            joins.set(parts[1], { sealed: body.sealed, expires: Date.now() + config.joinTtlMs });
            return json(res, 201, {});
        }

        if (route === 'POST /rotate') return rotate(res, group, deviceId, await readJson(req, 256 * 1024));

        if (route === 'GET /items') {
            return json(res, 200, q.waiting.all(group.id, deviceId).map(publicItem));
        }

        if (route === 'POST /items') return createItem(res, group, deviceId, await readJson(req, 2 * 1024 * 1024));

        if (route === 'POST /items/:/:' && parts[2] === 'ack') {
            await ack(group.id, deviceId, parts[1]);
            return json(res, 200, {});
        }

        if (route === 'PUT /blobs/:/:') return putChunk(req, res, group, deviceId, parts[1], parts[2]);
        if (route === 'GET /blobs/:/:') return getChunk(res, group, deviceId, parts[1], parts[2]);

        throw new HttpError(404, 'not found');
    }

    async function createItem(res, group, deviceId, body) {
        const { id, kind, meta, chunks, size } = body;
        if (!ID.test(id ?? '') || !['clip', 'file'].includes(kind)
            || typeof meta !== 'string' || !META.test(meta)
            || !Number.isInteger(chunks) || chunks < 0 || !Number.isInteger(size) || size < 0) {
            throw new HttpError(400, 'bad item');
        }
        if (chunks === 0 ? size !== 0 : (size < chunks * 17 || size > chunks * CHUNK_MAX)) {
            throw new HttpError(400, 'size and chunks disagree');
        }
        if (size > config.maxFileSize) throw new HttpError(413, 'file too large');
        if (q.item.get(id)) throw new HttpError(409, 'item exists');

        const recipients = q.devices.all(group.id).map((d) => d.device_id).filter((d) => d !== deviceId);
        if (recipients.length === 0) return json(res, 201, { recipients: 0 });

        if (kind === 'clip') {
            for (const old of q.senderClips.all(group.id, deviceId)) await deleteItem(old.id);
        }
        if (q.groupStorage.get(group.id).n + size > config.maxGroupStorage) {
            throw new HttpError(413, 'too much is waiting to be delivered; try again later');
        }
        const now = Date.now();
        tx(db, () => {
            q.insertItem.run(id, group.id, deviceId, kind, meta, chunks, size, now, chunks === 0 ? 1 : 0);
            for (const r of recipients) q.insertRecipient.run(id, r);
        });
        if (chunks === 0) deliver(q.item.get(id));
        return json(res, 201, { recipients: recipients.length });
    }

    async function putChunk(req, res, group, deviceId, id, nText) {
        const row = q.item.get(id);
        if (!row || row.group_id !== group.id || row.sender !== deviceId) throw new HttpError(404, 'no such upload');
        const n = Number(nText);
        if (row.ready || !Number.isInteger(n) || n !== row.received || n >= row.chunks) {
            throw new HttpError(409, `expected chunk ${row.received}`);
        }
        const declared = Number(req.headers['content-length']);
        if (declared > CHUNK_MAX) throw new HttpError(413, 'chunk too large');

        const dir = path.join(blobRoot, id);
        await mkdir(dir, { recursive: true });
        const tmp = path.join(dir, `${n}.part`);
        let written = 0;
        const limiter = async function* (source) {
            for await (const part of source) {
                written += part.length;
                if (written > CHUNK_MAX) throw new HttpError(413, 'chunk too large');
                yield part;
            }
        };
        try {
            await pipeline(req, limiter, createWriteStream(tmp));
        } catch (e) {
            await rm(tmp, { force: true });
            throw e instanceof HttpError ? e : new HttpError(400, 'upload interrupted');
        }
        if (written < 17) {
            await rm(tmp, { force: true });
            throw new HttpError(400, 'chunk too small');
        }
        if (!q.item.get(id)) { // deleted (replaced, expired) while uploading
            await rm(dir, { recursive: true, force: true });
            throw new HttpError(410, 'item was deleted');
        }
        await rename(tmp, path.join(dir, String(n)));
        q.markReceived.run(id);
        if (n === row.chunks - 1) {
            q.markReady.run(id);
            deliver(q.item.get(id));
        }
        return json(res, 200, {});
    }

    async function getChunk(res, group, deviceId, id, nText) {
        const row = q.item.get(id);
        if (!row || row.group_id !== group.id || !row.ready || !q.recipient.get(id, deviceId)) {
            throw new HttpError(404, 'no such item');
        }
        const n = Number(nText);
        if (!Number.isInteger(n) || n < 0 || n >= row.chunks) throw new HttpError(404, 'no such chunk');
        const file = path.join(blobRoot, id, String(n));
        const info = await stat(file).catch(() => null);
        if (!info) throw new HttpError(404, 'no such chunk');
        res.writeHead(200, {
            'Content-Type': 'application/octet-stream',
            'Content-Length': info.size,
            'Cache-Control': 'no-store',
        });
        await pipeline(createReadStream(file), res);
    }

    async function rotate(res, group, deviceId, body) {
        const { groupId, token, remove, devices } = body;
        if (!ID.test(groupId ?? '') || !KEY.test(token ?? '') || !Array.isArray(remove)
            || typeof devices !== 'object' || devices === null) {
            throw new HttpError(400, 'bad rotation');
        }
        if (q.group.get(groupId)) throw new HttpError(409, 'group exists');
        const current = q.devices.all(group.id);
        const removeSet = new Set(remove);
        if (removeSet.has(deviceId)) throw new HttpError(400, 'leave instead of removing yourself');
        const remaining = current.filter((d) => !removeSet.has(d.device_id));
        const given = Object.keys(devices);
        if (given.length !== remaining.length || remaining.some((d) => !devices[d.device_id])) {
            throw new HttpError(409, 'the device list changed; fetch it and try again');
        }
        for (const d of remaining) {
            const e = devices[d.device_id];
            if (!SEALED.test(e.sealedKey ?? '') || !SEALED.test(e.name ?? '')) throw new HttpError(400, 'bad device entry');
        }
        const oldItems = q.groupItems.all(group.id).map((r) => r.id);
        const now = Date.now();
        tx(db, () => {
            q.insertGroup.run(groupId, sha256(token).toString('hex'), now);
            for (const d of remaining) {
                q.upsertDevice.run(groupId, d.device_id, d.public_key, devices[d.device_id].name, d.last_seen);
                q.insertSealed.run(group.id, d.device_id, devices[d.device_id].sealedKey);
            }
            for (const r of q.removedOf.all(group.id)) q.insertRemoved.run(groupId, r.device_id);
            for (const id of removeSet) {
                q.insertRemoved.run(groupId, id);
                q.insertRemoved.run(group.id, id);
            }
            db.prepare('DELETE FROM devices WHERE group_id = ?').run(group.id);
            q.markRotated.run(groupId, now, group.id);
        });
        for (const id of oldItems) await deleteItem(id, false);
        for (const id of removeSet) closeDevice(group.id, id, 4403, 'removed');
        sendGroup(group.id, { type: 'rotated' });
        config.log(`group rotated, ${removeSet.size} device(s) removed`);
        return json(res, 200, {});
    }

    // ------------------------------------------------------------------ static files

    const TYPES = {
        '.html': 'text/html; charset=utf-8', '.js': 'text/javascript; charset=utf-8',
        '.mjs': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8',
        '.json': 'application/json', '.webmanifest': 'application/manifest+json',
        '.svg': 'image/svg+xml', '.png': 'image/png', '.ico': 'image/x-icon',
    };

    async function serveStatic(req, res, url) {
        if (req.method !== 'GET' && req.method !== 'HEAD') throw new HttpError(405, 'method not allowed');
        let file;
        const vendor = config.vendor?.[url.pathname];
        if (vendor) {
            file = vendor;
        } else {
            const rel = url.pathname === '/' ? 'index.html' : decodeURIComponent(url.pathname).replace(/^\/+/, '');
            file = path.resolve(config.webDir, rel);
            if (!file.startsWith(path.resolve(config.webDir) + path.sep)) throw new HttpError(404, 'not found');
        }
        const info = await stat(file).catch(() => null);
        if (!info?.isFile()) throw new HttpError(404, 'not found');
        res.writeHead(200, {
            'Content-Type': TYPES[path.extname(file)] ?? 'application/octet-stream',
            'Content-Length': info.size,
            'Cache-Control': 'no-cache',
            'Content-Security-Policy': "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; "
                + "img-src 'self' blob: data:; connect-src 'self'; style-src 'self'; "
                + "base-uri 'none'; frame-ancestors 'none'; form-action 'none'",
            'X-Content-Type-Options': 'nosniff',
            'Referrer-Policy': 'no-referrer',
        });
        if (req.method === 'HEAD') return res.end();
        await pipeline(createReadStream(file), res);
    }

    // ------------------------------------------------------------------ server

    const server = http.createServer(async (req, res) => {
        const url = new URL(req.url, 'http://localhost');
        try {
            if (url.pathname === '/api' || url.pathname.startsWith('/api/')) await api(req, res, url);
            else await serveStatic(req, res, url);
        } catch (e) {
            const status = e instanceof HttpError ? e.status : 500;
            if (status === 500) config.log('error:', e);
            if (!res.headersSent) json(res, status, { error: status === 500 ? 'internal error' : e.message });
            else res.destroy();
            req.resume();
        }
    });

    const wss = new WebSocketServer({ noServer: true, maxPayload: 64 * 1024 });
    server.on('upgrade', (req, socket, head) => {
        if (new URL(req.url, 'http://localhost').pathname !== '/api/ws') return socket.destroy();
        wss.handleUpgrade(req, socket, head, (ws) => onSocket(ws));
    });

    function onSocket(ws) {
        let who = null;
        ws.alive = true;
        const authTimer = setTimeout(() => ws.close(4401, 'no auth'), 10e3);
        ws.on('pong', () => { ws.alive = true; });
        ws.on('message', async (data) => {
            let msg;
            try { msg = JSON.parse(data.toString('utf8')); } catch { return ws.close(4400, 'bad message'); }
            if (!who) {
                if (msg.type !== 'auth') return ws.close(4401, 'auth first');
                try {
                    const { group, deviceId } = authenticate({ groupId: msg.group, deviceId: msg.device, token: msg.token });
                    clearTimeout(authTimer);
                    who = { groupId: group.id, deviceId };
                    if (!sockets.has(who.groupId)) sockets.set(who.groupId, new Map());
                    const byDevice = sockets.get(who.groupId);
                    const first = !byDevice.has(deviceId);
                    if (first) byDevice.set(deviceId, new Set());
                    byDevice.get(deviceId).add(ws);
                    ws.send(JSON.stringify({ type: 'ready' }));
                    if (first) sendGroup(who.groupId, { type: 'devices' }, deviceId);
                } catch (e) {
                    ws.close(e.status === 410 ? 4410 : e.status === 403 ? 4403 : 4401, e.message);
                }
                return;
            }
            if (msg.type === 'ping') ws.send(JSON.stringify({ type: 'pong' }));
            else if (msg.type === 'ack' && typeof msg.id === 'string') {
                await ack(who.groupId, who.deviceId, msg.id).catch(() => {});
            }
        });
        ws.on('close', () => {
            clearTimeout(authTimer);
            if (!who) return;
            const byDevice = sockets.get(who.groupId);
            const set = byDevice?.get(who.deviceId);
            set?.delete(ws);
            if (set && set.size === 0) {
                byDevice.delete(who.deviceId);
                if (byDevice.size === 0) sockets.delete(who.groupId);
                sendGroup(who.groupId, { type: 'devices' });
            }
        });
    }

    const heartbeat = setInterval(() => {
        for (const ws of wss.clients) {
            if (!ws.alive) { ws.terminate(); continue; }
            ws.alive = false;
            ws.ping();
        }
    }, 30e3);
    const sweeper = setInterval(() => sweep().catch((e) => config.log('sweep failed:', e)), config.sweepIntervalMs);

    async function start(port, host) {
        await mkdir(blobRoot, { recursive: true });
        // Chunks left from a crash or an older run that no item points to any more.
        const known = new Set(q.allItems.all().map((r) => r.id));
        for (const name of await readdir(blobRoot)) {
            if (!known.has(name)) await rm(path.join(blobRoot, name), { recursive: true, force: true });
        }
        await new Promise((resolve) => server.listen(port, host, resolve));
        return server.address();
    }

    async function close() {
        clearInterval(heartbeat);
        clearInterval(sweeper);
        for (const ws of wss.clients) ws.terminate();
        await new Promise((resolve) => server.close(resolve));
        db.close();
    }

    return { server, start, close, sweep, db };
}
