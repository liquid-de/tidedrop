// SPDX-License-Identifier: GPL-3.0-or-later
// TideDrop for the iPhone (or any browser): receives what your other devices copy or send, and
// sends text, photos and files to them. Everything is encrypted here before it leaves the phone;
// see PROTOCOL.md.
import sodiumModule from '/vendor/libsodium-wrappers.mjs';
import * as td from '/crypto.js';
import { Scanner, cameraErrorMessage } from '/scan.js';

const $ = (id) => document.getElementById(id);
const MAX_SEND = 200 * 1024 * 1024; // a phone holds the whole file in memory while encrypting
const KEEP_ITEMS = 30;

let sodium;
let state = null;        // {K, deviceId, keys, name}
let group = null;        // derived from state.K
let socket = null;
let reconnectDelay = 1000;
let rotating = false;    // the server said the group key changed
let devices = [];
const handling = new Set();

// ---------------------------------------------------------------- storage (IndexedDB)

function idb() {
    return new Promise((resolve, reject) => {
        const req = indexedDB.open('tidedrop', 1);
        req.onupgradeneeded = () => {
            req.result.createObjectStore('kv');
            req.result.createObjectStore('items', { keyPath: 'id' });
        };
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error);
    });
}
async function store(name, mode, fn) {
    const db = await idb();
    return new Promise((resolve, reject) => {
        const tx = db.transaction(name, mode);
        const r = fn(tx.objectStore(name));
        tx.oncomplete = () => resolve(r?.result);
        tx.onerror = () => reject(tx.error);
    });
}
const kvGet = (k) => store('kv', 'readonly', (s) => s.get(k));
const kvSet = (k, v) => store('kv', 'readwrite', (s) => s.put(v, k));
const kvDelete = (k) => store('kv', 'readwrite', (s) => s.delete(k));
const itemsAll = () => store('items', 'readonly', (s) => s.getAll());
const itemPut = (item) => store('items', 'readwrite', (s) => s.put(item));
const itemsClear = () => store('items', 'readwrite', (s) => s.clear());
const itemDelete = (id) => store('items', 'readwrite', (s) => s.delete(id));

// ---------------------------------------------------------------- UI helpers

function show(section) {
    if (section !== 'unpaired') stopScan();
    for (const id of ['loading', 'unpaired', 'pair', 'app']) $(id).hidden = id !== section;
}
function setStatus(online, text) {
    $('status').textContent = text;
    $('status').classList.toggle('online', online);
}
function showError(message) {
    $('error').textContent = message ?? '';
    $('error').hidden = !message;
}
function ago(ms) {
    const s = Math.max(0, (Date.now() - ms) / 1000);
    if (s < 60) return 'just now';
    if (s < 3600) return `${Math.floor(s / 60)} min ago`;
    if (s < 86400) return `${Math.floor(s / 3600)} h ago`;
    return new Date(ms).toLocaleDateString();
}
function nameOf(deviceId) {
    return devices.find((d) => d.id === deviceId)?.name ?? 'another device';
}

// ---------------------------------------------------------------- server

function headers(extra = {}) {
    return {
        Authorization: `Bearer ${group.token}`,
        'X-TideDrop-Group': group.groupId,
        'X-TideDrop-Device': state.deviceId,
        ...extra,
    };
}
async function api(method, path, body) {
    const isBytes = body instanceof Uint8Array;
    const res = await fetch(path, {
        method,
        headers: headers(body === undefined ? {} : { 'Content-Type': isBytes ? 'application/octet-stream' : 'application/json' }),
        body: body === undefined ? undefined : isBytes ? body : JSON.stringify(body),
        cache: 'no-store',
    });
    const type = res.headers.get('content-type') ?? '';
    const data = type.includes('json') ? await res.json() : new Uint8Array(await res.arrayBuffer());
    if (!res.ok) {
        const err = new Error(data?.error ?? `The server answered ${res.status}`);
        err.status = res.status;
        throw err;
    }
    return data;
}

function useKey(K) {
    state.K = K;
    group = td.deriveGroup(sodium, K);
}

async function saveState() {
    await kvSet('state', { ...state, K: td.b64(sodium, state.K) });
}

async function registerDevice() {
    await api('POST', '/api/devices', {
        deviceId: state.deviceId,
        publicKey: state.keys.publicKey,
        name: td.sealName(sodium, group.nameKey, state.deviceId, state.name),
    });
}

// ---------------------------------------------------------------- push channel

function connect() {
    if (!state || socket) return;
    const ws = new WebSocket(`${location.protocol === 'https:' ? 'wss' : 'ws'}://${location.host}/api/ws`);
    socket = ws;
    ws.onopen = () => ws.send(JSON.stringify({ type: 'auth', group: group.groupId, device: state.deviceId, token: group.token }));
    ws.onmessage = (e) => {
        const msg = JSON.parse(e.data);
        if (msg.type === 'ready') {
            reconnectDelay = 1000;
            setStatus(true, 'Connected');
            refreshDevices();
            fetchWaiting();
        } else if (msg.type === 'item') {
            receive(msg.item);
        } else if (msg.type === 'devices') {
            refreshDevices();
        } else if (msg.type === 'rotated') {
            rotating = true;
            ws.close();
        }
    };
    ws.onclose = (e) => {
        if (socket === ws) socket = null;
        setStatus(false, 'Offline');
        if (e.code === 4410 || rotating) {
            rotating = false;
            return void pickUpNewKey();
        }
        if (e.code === 4403) return void removedHere();
        if (document.visibilityState === 'visible') {
            setTimeout(connect, reconnectDelay);
            reconnectDelay = Math.min(reconnectDelay * 2, 30000);
        }
    };
}

// iOS suspends pages in the background; reconnect and catch up when it comes back.
document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible' && state) {
        reconnectDelay = 1000;
        if (!socket) connect();
        else fetchWaiting();
    }
});

async function pickUpNewKey() {
    try {
        const r = await api('GET', '/api/rotation');
        const K = td.openSealedKey(sodium, r.sealedKey, state.keys.publicKey, state.keys.privateKey);
        useKey(K);
        await saveState();
        connect();
    } catch (e) {
        if (e.status === 403 || e.status === 404) return removedHere();
        if (e.status === 409) return connect(); // the key didn't change after all
        setTimeout(pickUpNewKey, 10000); // offline; try again

    }
}

async function removedHere() {
    closeAddComputer();
    await kvDelete('state');
    await itemsClear();
    state = group = null;
    show('unpaired');
    setStatus(false, '');
    showError('This iPhone was removed from your TideDrop devices.');
}

// ---------------------------------------------------------------- receiving

async function fetchWaiting() {
    try {
        for (const item of await api('GET', '/api/items')) await receive(item);
    } catch (e) {
        if (e.status === 410) pickUpNewKey();
    }
}

async function receive(item) {
    if (handling.has(item.id)) return;
    handling.add(item.id);
    try {
        let meta;
        try {
            meta = td.openMeta(sodium, group.itemKey, group.groupId, item.id, item.from, item.meta);
        } catch {
            await ack(item.id); // can never be read
            return;
        }
        const entry = { id: item.id, from: item.from, fromName: nameOf(item.from), time: Date.now(), type: meta.type };
        if (meta.type === 'text') {
            entry.text = meta.text;
        } else {
            const dec = td.blobDecryptor(sodium, meta.fileKey, meta.header);
            const parts = [];
            for (let n = 0; n < item.chunks; n++) {
                parts.push(dec.push(await api('GET', `/api/blobs/${item.id}/${n}`)));
            }
            if (!dec.finished) throw new Error('The item was cut short.');
            entry.blob = new Blob(parts, { type: meta.mime || 'application/octet-stream' });
            entry.name = meta.name || (meta.type === 'image' ? 'Image.png' : 'File');
        }
        await itemPut(entry);
        await ack(item.id);
        await trimItems();
        renderItems();
    } catch (e) {
        handling.delete(item.id); // try again next time it's offered
        showError(`Couldn't receive an item: ${e.message}`);
    }
}

async function ack(id) {
    if (socket?.readyState === WebSocket.OPEN) socket.send(JSON.stringify({ type: 'ack', id }));
    else await api('POST', `/api/items/${id}/ack`);
}

async function trimItems() {
    const all = (await itemsAll()).sort((a, b) => b.time - a.time);
    for (const old of all.slice(KEEP_ITEMS)) await itemDelete(old.id);
}

// ---------------------------------------------------------------- sending

function progress(value) {
    $('progress').hidden = value === null;
    if (value !== null) $('progress').value = value;
}

async function sendText(text) {
    if (!text) return;
    if (new TextEncoder().encode(text).length > td.MAX_TEXT) throw new Error('That text is too long (1 MB at most).');
    const id = td.randomId(sodium);
    const meta = td.sealMeta(sodium, group.itemKey, group.groupId, id, state.deviceId, { type: 'text', text, created: Date.now() });
    const r = await api('POST', '/api/items', { id, kind: 'clip', meta, chunks: 0, size: 0 });
    flash(r.recipients ? 'Sent' : 'No other devices yet');
}

async function sendBlob(bytes, { type, name, mime, kind }) {
    const id = td.randomId(sodium);
    const blob = td.encryptBlob(sodium, bytes);
    const meta = td.sealMeta(sodium, group.itemKey, group.groupId, id, state.deviceId, {
        type, name, mime, size: bytes.length, fileKey: blob.fileKey, header: blob.header, created: Date.now(),
    });
    const size = blob.chunks.reduce((n, c) => n + c.length, 0);
    const r = await api('POST', '/api/items', { id, kind, meta, chunks: blob.chunks.length, size });
    if (!r.recipients) return flash('No other devices yet');
    for (let n = 0; n < blob.chunks.length; n++) {
        progress(n / blob.chunks.length);
        await api('PUT', `/api/blobs/${id}/${n}`, blob.chunks[n]);
    }
    flash('Sent');
}

function flash(text) {
    setStatus(socket?.readyState === WebSocket.OPEN, text);
    setTimeout(() => setStatus(socket?.readyState === WebSocket.OPEN, socket ? 'Connected' : 'Offline'), 2000);
}

async function busy(button, fn) {
    showError(null);
    button.disabled = true;
    try {
        await fn();
    } catch (e) {
        showError(e.message);
    } finally {
        button.disabled = false;
        progress(null);
    }
}

$('paste').addEventListener('click', () => busy($('paste'), async () => {
    // Images first (a copied photo), then text. iOS asks to allow pasting.
    if (navigator.clipboard.read) {
        try {
            for (const entry of await navigator.clipboard.read()) {
                const imageType = entry.types.find((t) => t.startsWith('image/'));
                if (imageType) {
                    const bytes = new Uint8Array(await (await entry.getType(imageType)).arrayBuffer());
                    return sendBlob(bytes, { type: 'image', kind: 'clip', mime: imageType, name: `Image.${imageType.split('/')[1]}` });
                }
                if (entry.types.includes('text/plain')) {
                    return sendText(await (await entry.getType('text/plain')).text());
                }
            }
        } catch (e) {
            if (e.name === 'NotAllowedError') throw new Error('Pasting was not allowed.');
        }
    }
    const text = await navigator.clipboard.readText();
    if (!text) throw new Error('The clipboard is empty.');
    await sendText(text);
}));

$('send-text').addEventListener('click', () => busy($('send-text'), async () => {
    await sendText($('text').value);
    $('text').value = '';
}));

$('files').addEventListener('change', () => busy($('paste'), async () => {
    const files = [...$('files').files];
    $('files').value = '';
    for (const f of files) {
        if (f.size > MAX_SEND) throw new Error(`${f.name} is too large to send from a phone (200 MB at most).`);
        const bytes = new Uint8Array(await f.arrayBuffer());
        await sendBlob(bytes, { type: 'file', kind: 'file', name: f.name, mime: f.type || 'application/octet-stream' });
    }
}));

// ---------------------------------------------------------------- lists

async function refreshDevices() {
    try {
        const list = await api('GET', '/api/devices');
        devices = list.map((d) => {
            let name;
            try { name = td.openName(sodium, group.nameKey, d.deviceId, d.name); } catch { name = 'Unknown device'; }
            return { id: d.deviceId, name, online: d.online, lastSeen: d.lastSeen, self: d.deviceId === state.deviceId };
        }).sort((a, b) => (b.self - a.self) || a.name.localeCompare(b.name));
        const ul = $('devices');
        ul.replaceChildren(...devices.map((d) => {
            const li = document.createElement('li');
            const name = document.createElement('span');
            name.textContent = d.name;
            const sub = document.createElement('span');
            sub.className = 'sub';
            sub.textContent = d.self ? 'This device' : d.online ? 'Online' : `Seen ${ago(d.lastSeen)}`;
            li.append(name, sub);
            return li;
        }));
        checkComputerAdded();
    } catch (e) {
        if (e.status === 410) pickUpNewKey();
    }
}

function actionButton(label, fn) {
    const b = document.createElement('button');
    b.textContent = label;
    b.addEventListener('click', async () => {
        try {
            await fn();
            b.textContent = 'Done';
            b.classList.add('copied');
            setTimeout(() => { b.textContent = label; b.classList.remove('copied'); }, 1500);
        } catch (e) {
            showError(e.message);
        }
    });
    return b;
}

async function renderItems() {
    const items = (await itemsAll()).sort((a, b) => b.time - a.time);
    const tpl = $('item-template');
    $('items').replaceChildren(...items.map((it) => {
        const li = tpl.content.firstElementChild.cloneNode(true);
        li.querySelector('.from').textContent = `From ${it.fromName}`;
        li.querySelector('time').textContent = ago(it.time);
        const body = li.querySelector('.body');
        const actions = li.querySelector('.actions');
        if (it.type === 'text') {
            body.textContent = it.text;
            actions.append(actionButton('Copy', () => navigator.clipboard.writeText(it.text)));
        } else if (it.type === 'image') {
            const img = document.createElement('img');
            img.src = URL.createObjectURL(it.blob);
            img.alt = it.name;
            body.append(img);
            actions.append(actionButton('Copy', () => navigator.clipboard.write([new ClipboardItem({ [it.blob.type]: it.blob })])));
            actions.append(actionButton('Save', () => saveFile(it)));
        } else {
            const name = document.createElement('div');
            name.className = 'file';
            name.textContent = it.name;
            body.append(name);
            actions.append(actionButton('Save', () => saveFile(it)));
        }
        return li;
    }));
    $('empty').hidden = items.length > 0;
    $('clear').hidden = items.length === 0;
}

async function saveFile(it) {
    const file = new File([it.blob], it.name, { type: it.blob.type });
    if (navigator.canShare?.({ files: [file] })) return navigator.share({ files: [file] });
    const a = document.createElement('a');
    a.href = URL.createObjectURL(file);
    a.download = it.name;
    a.click();
}

$('clear').addEventListener('click', async () => {
    await itemsClear();
    renderItems();
});

$('leave').addEventListener('click', async () => {
    if (!confirm('Remove this iPhone from your TideDrop devices? It forgets the key; add it again from your computer to come back.')) return;
    try { await api('DELETE', `/api/devices/${state.deviceId}`); } catch { /* forget it here anyway */ }
    socket?.close(4000);
    await removedHere();
    showError(null);
});

// ---------------------------------------------------------------- joining by scanning or pasting

const scanner = new Scanner($('scan-video'));

function scanMessage(text, problem = false) {
    $('scan-message').textContent = text ?? '';
    $('scan-message').hidden = !text;
    $('scan-message').classList.toggle('problem', problem);
}

function stopScan() {
    scanner.stop();
    $('scanner').hidden = true;
    $('scan-cancel').hidden = true;
    $('scan').hidden = false;
}

// A scanned or pasted pairing link joins like an opened one, but only for this server, and
// nothing scanned is ever opened. Returns an error message, or null once it has gone on to pairing.
function joinWithLink(text) {
    if (td.parseJoinLink(sodium, text)) {
        return 'That code is for adding a computer from a phone that is already set up. '
            + 'Set up this phone first: choose Add Device on a computer that has TideDrop set up.';
    }
    const pairing = td.parsePairingLink(sodium, text);
    if (!pairing || !/^https?:/.test(pairing.origin)) {
        return "That isn't a TideDrop pairing code. Use the one Add Device shows on your computer.";
    }
    if (pairing.origin !== location.origin) {
        return `That code is for another TideDrop server (${new URL(pairing.origin).host}). `
            + 'Open TideDrop from that server to add this iPhone there.';
    }
    stopScan();
    scanMessage(null);
    $('link').value = '';
    showError(null);
    pairFromLink(pairing.K);
    return null;
}

$('scan').addEventListener('click', async () => {
    if (!sodium) return;
    showError(null);
    scanMessage('Starting the camera…');
    $('scan').hidden = true;
    $('scan-cancel').hidden = false;
    $('scanner').hidden = false;
    try {
        let last = null;
        await scanner.start((text) => {
            if (text === last) return; // the same wrong code, frame after frame
            last = text;
            const problem = joinWithLink(text);
            if (problem) scanMessage(problem, true);
        });
        if (scanner.running) scanMessage('Point the camera at the QR code on your computer.');
    } catch (e) {
        stopScan();
        scanMessage(`${cameraErrorMessage(e)} You can paste the link instead.`, true);
        $('paste-link').open = true;
    }
});

$('scan-cancel').addEventListener('click', () => {
    stopScan();
    scanMessage(null);
});

$('link-join').addEventListener('click', () => {
    if (!sodium) return;
    stopScan();
    scanMessage(joinWithLink($('link').value), true);
});

// Never leave the camera on in the background.
document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'hidden' && scanner.running) {
        stopScan();
        scanMessage(null);
    }
    if (document.visibilityState === 'hidden' && pcScanner.running) closeAddComputer();
});
window.addEventListener('pagehide', () => {
    stopScan();
    pcScanner.stop();
});

// ---------------------------------------------------------------- adding a computer
// A computer that isn't set up shows a code with a one-time public key (PROTOCOL.md, "Joining
// from a computer"). This phone sends it the group key sealed to that key, with a random PIN
// that only this screen shows; the computer won't use the key until the PIN is typed there.

const pcScanner = new Scanner($('addpc-video'));
let pcAnswered = null; // {publicKey, knownDevices} once a PIN is showing

function addComputerMessage(text, problem = false) {
    $('addpc-message').textContent = text ?? '';
    $('addpc-message').hidden = !text;
    $('addpc-message').classList.toggle('problem', problem);
}

function addComputerStage(stage) {
    for (const s of ['scan', 'confirm', 'pin']) $(`addpc-${s}`).hidden = s !== stage;
    $('addpc-cancel').textContent = stage === 'pin' ? 'Done' : 'Cancel';
}

function closeAddComputer() {
    pcScanner.stop();
    pcAnswered = null;
    $('addpc-card').hidden = true;
    $('addpc').hidden = false;
    $('addpc-pin-value').textContent = '';
    addComputerMessage(null);
}

// Returns an error message, or null once it has gone on to confirming.
function addComputerWithLink(text) {
    const join = td.parseJoinLink(sodium, text);
    if (!join) {
        return td.parsePairingLink(sodium, text)
            ? 'That code adds a phone. Use the code that TideDrop shows on a computer that isn\'t set up yet.'
            : "That isn't a TideDrop code. Use the one TideDrop's setup shows on the computer.";
    }
    if (join.origin !== location.origin) {
        return `That computer uses another TideDrop server (${new URL(join.origin).host}). `
            + 'On the computer, choose Change… under the code and type this server\'s address.';
    }
    pcScanner.stop();
    addComputerMessage(null);
    addComputerStage('confirm');
    $('addpc-yes').onclick = () => busy($('addpc-yes'), async () => {
        const pin = td.newPin(sodium);
        const sealed = td.sealJoinAnswer(sodium, state.K, pin, join.publicKey);
        try {
            await api('POST', `/api/join/${join.publicKey}`, { sealed });
        } catch (e) {
            if (e.status === 409) {
                closeAddComputer();
                throw new Error('That code was already answered, maybe by someone else who saw it. '
                    + 'Don\'t pair on the computer: click It\'s Different there and scan the new code.');
            }
            throw e;
        }
        pcAnswered = { publicKey: join.publicKey, knownDevices: new Set(devices.map((d) => d.id)) };
        $('addpc-pin-value').textContent = `${pin.slice(0, 3)} ${pin.slice(3)}`;
        addComputerStage('pin');
    });
    return null;
}

async function openAddComputer(link) {
    showError(null);
    $('addpc').hidden = true;
    $('addpc-card').hidden = false;
    addComputerMessage(null);
    if (link) {
        const problem = addComputerWithLink(link);
        if (!problem) return;
        addComputerMessage(problem, true);
    }
    addComputerStage('scan');
    $('addpc-scanner').hidden = false;
    if (!link) addComputerMessage('Starting the camera…');
    try {
        let last = null;
        await pcScanner.start((text) => {
            if (text === last) return;
            last = text;
            const problem = addComputerWithLink(text);
            if (problem) addComputerMessage(problem, true);
        });
        if (pcScanner.running && !link) addComputerMessage('Point the camera at the QR code on your computer.');
    } catch (e) {
        $('addpc-scanner').hidden = true;
        addComputerMessage(cameraErrorMessage(e), true);
    }
}

// The computer showed up in the device list: it typed the PIN and registered.
function checkComputerAdded() {
    if (!pcAnswered) return;
    const added = devices.find((d) => !d.self && !pcAnswered.knownDevices.has(d.id));
    if (!added) return;
    closeAddComputer();
    flash(`Added ${added.name}`);
}

$('addpc').addEventListener('click', () => openAddComputer(null));
$('addpc-cancel').addEventListener('click', closeAddComputer);

// ---------------------------------------------------------------- start

async function pairFromLink(K) {
    show('pair');
    $('name').value = /iPad/.test(navigator.userAgent) ? 'iPad' : /iPhone/.test(navigator.userAgent) ? 'iPhone' : 'Browser';
    $('pair-button').onclick = () => busy($('pair-button'), async () => {
        state = {
            deviceId: td.randomId(sodium),
            keys: td.newDeviceKeys(sodium),
            name: $('name').value.trim() || 'iPhone',
        };
        useKey(K);
        try {
            await registerDevice();
        } catch (e) {
            state = group = null;
            throw e.status === 401 ? new Error('This link is no longer valid. Get a new one with Add Device.') : e;
        }
        await saveState();
        startApp();
    });
}

function startApp() {
    show('app');
    setStatus(false, 'Connecting…');
    renderItems();
    connect();
    // A Shortcut can open …/#send=<text> to send what was shared to it.
    const send = /(?:^#|&)send=([^&]*)/.exec(location.hash);
    if (send) {
        history.replaceState(null, '', '/');
        busy($('paste'), () => sendText(decodeURIComponent(send[1])));
    }
}

async function main() {
    await sodiumModule.ready;
    sodium = sodiumModule;
    const pairing = td.parsePairingLink(sodium, location.href);
    const joinCode = td.parseJoinLink(sodium, location.href) ? location.href : null;
    // The key never stays in the address bar or history.
    if (pairing || joinCode) history.replaceState(null, '', '/');

    const saved = await kvGet('state').catch(() => null);
    if (saved) {
        state = { ...saved };
        useKey(td.unb64(sodium, saved.K));
        if (pairing && td.b64(sodium, pairing.K) !== saved.K) {
            showError('This iPhone is already set up with other devices. Remove it first to join a different group.');
        }
        startApp();
        if (joinCode) openAddComputer(joinCode);
        return;
    }
    if (joinCode) {
        show('unpaired');
        return showError('That code adds a computer from a phone that is already set up. Set up this phone first.');
    }
    if (pairing) {
        if (pairing.origin !== location.origin) return show('unpaired');
        return pairFromLink(pairing.K);
    }
    show('unpaired');
}

main().catch((e) => {
    show('unpaired');
    showError(`TideDrop couldn't start: ${e.message}`);
});
