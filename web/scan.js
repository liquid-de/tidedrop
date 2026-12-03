// SPDX-License-Identifier: GPL-3.0-or-later
// The in-app QR scanner for pairing links. On an iPhone the Camera app opens scanned links in
// Safari, whose storage is separate from the Home Screen app's, so the app scans by itself.
// Uses BarcodeDetector where the browser has it, and jsQR (Apache-2.0, served by the relay from
// its node_modules; see server/src/index.js) elsewhere, iOS Safari included.

const MAX_SIDE = 720;   // frames are scaled down to this before jsQR reads them
const INTERVAL = 150;   // ms between reads

let jsQRModule = null;
function loadJsQR() {
    // jsQR is a UMD bundle: imported as a module it puts itself on `self`.
    jsQRModule ??= import('/vendor/jsQR.js').then(() => {
        if (typeof self.jsQR !== 'function') throw new Error('The QR decoder did not load.');
        return self.jsQR;
    }).catch((e) => {
        jsQRModule = null; // try again next time
        throw e;
    });
    return jsQRModule;
}

// Returns an async function that reads the QR codes in an image source (a <video>, <canvas> or
// <img>) and resolves to their texts. `native: false` skips BarcodeDetector.
export async function createDecoder({ native = true } = {}) {
    if (native && typeof BarcodeDetector === 'function') {
        try {
            if ((await BarcodeDetector.getSupportedFormats()).includes('qr_code')) {
                const detector = new BarcodeDetector({ formats: ['qr_code'] });
                return async (source) => (await detector.detect(source)).map((c) => c.rawValue);
            }
        } catch { /* use jsQR */ }
    }
    const jsQR = await loadJsQR();
    const canvas = document.createElement('canvas');
    const ctx = canvas.getContext('2d', { willReadFrequently: true });
    return async (source) => {
        const sw = source.videoWidth ?? source.naturalWidth ?? source.width;
        const sh = source.videoHeight ?? source.naturalHeight ?? source.height;
        if (!sw || !sh) return [];
        const scale = Math.min(1, MAX_SIDE / Math.max(sw, sh));
        const w = Math.round(sw * scale);
        const h = Math.round(sh * scale);
        if (canvas.width !== w) canvas.width = w;
        if (canvas.height !== h) canvas.height = h;
        ctx.drawImage(source, 0, 0, w, h);
        const code = jsQR(ctx.getImageData(0, 0, w, h).data, w, h);
        return code ? [code.data] : [];
    };
}

// What to tell the user when the camera can't start.
export function cameraErrorMessage(e) {
    switch (e?.name) {
    case 'NoCameraApi':
        return "This browser can't use the camera here.";
    case 'NotAllowedError':
    case 'SecurityError':
        return 'TideDrop isn\'t allowed to use the camera. On an iPhone, allow it in Settings → Apps → '
            + 'Safari → Camera (or tap Allow when asked), then try again.';
    case 'NotFoundError':
    case 'OverconstrainedError':
        return 'No camera was found.';
    case 'NotReadableError':
    case 'AbortError':
        return 'The camera is busy or couldn\'t start. Close other apps that use it and try again.';
    default:
        return `The camera couldn't start: ${e?.message || e}`;
    }
}

// Shows the rear camera in a <video> and calls onCode(text) for each QR code it reads, until
// stop(). start() rejects if the camera or the decoder can't start.
export class Scanner {
    constructor(video) {
        this.video = video;
        this.video.muted = true;
        this.video.playsInline = true;
        this.stream = null;
        this.run = null;
        this.timer = null;
    }

    get running() { return this.run !== null; }

    async start(onCode) {
        this.stop();
        const run = this.run = {};
        try {
            if (!navigator.mediaDevices?.getUserMedia) {
                throw Object.assign(new Error('no camera API'), { name: 'NoCameraApi' });
            }
            const decoder = createDecoder();
            decoder.catch(() => {}); // awaited below; don't report it twice
            const stream = await navigator.mediaDevices.getUserMedia({ video: { facingMode: 'environment' }, audio: false });
            if (this.run !== run) return void stopTracks(stream);
            this.stream = stream;
            this.video.srcObject = stream;
            await this.video.play();
            const decode = await decoder;
            if (this.run !== run) return;
            const tick = async () => {
                if (this.run !== run) return;
                let texts = [];
                if (this.video.readyState >= 2) {
                    try { texts = await decode(this.video); } catch { /* try the next frame */ }
                }
                for (const text of texts) {
                    if (this.run !== run) return;
                    onCode(text);
                }
                if (this.run === run) this.timer = setTimeout(tick, INTERVAL);
            };
            // The first read comes after start() has resolved, so onCode always follows it.
            this.timer = setTimeout(tick, 0);
        } catch (e) {
            if (this.run !== run) return; // cancelled meanwhile
            this.stop();
            throw e;
        }
    }

    stop() {
        this.run = null;
        clearTimeout(this.timer);
        this.timer = null;
        if (this.stream) stopTracks(this.stream);
        this.stream = null;
        this.video.pause();
        this.video.srcObject = null;
    }
}

function stopTracks(stream) {
    for (const track of stream.getTracks()) track.stop();
}
