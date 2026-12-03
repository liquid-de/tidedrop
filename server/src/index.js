// SPDX-License-Identifier: GPL-3.0-or-later
// Starts the TideDrop relay with settings from the environment (see README.md).
import { createRequire } from 'node:module';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { createTideDropServer } from './app.js';

const here = path.dirname(fileURLToPath(import.meta.url));
const require = createRequire(import.meta.url);
const env = process.env;
const num = (name, fallback) => (env[name] ? Number(env[name]) : fallback);

// libsodium.js for the web app, straight from node_modules: each package's main file is
// dist/modules/<name>.js, and the browser modules sit next to it in dist/modules-esm/.
const esm = (name) => path.join(path.dirname(require.resolve(name)), `../modules-esm/${name}.mjs`);
// jsQR (Apache-2.0, pinned) decodes QR codes for the web app's in-app scanner on browsers
// without BarcodeDetector, such as iOS Safari. Its licence is node_modules/jsqr/LICENSE.
const vendor = {
    '/vendor/libsodium-wrappers.mjs': esm('libsodium-wrappers'),
    '/vendor/libsodium.mjs': esm('libsodium'),
    '/vendor/jsQR.js': require.resolve('jsqr'),
};

if (!env.REGISTRATION_TOKEN) {
    console.warn('REGISTRATION_TOKEN is not set: nobody can create a group on this server.');
}

const app = createTideDropServer({
    dataDir: env.DATA_DIR ?? path.resolve(here, '../data'),
    webDir: env.WEB_DIR ?? path.resolve(here, '../../web'),
    vendor,
    registrationToken: env.REGISTRATION_TOKEN,
    itemTtlMs: num('ITEM_TTL_HOURS', 24) * 3600e3,
    maxFileSize: num('MAX_FILE_SIZE_MB', 2048) * 1024 ** 2,
    maxGroupStorage: num('MAX_GROUP_STORAGE_MB', 4096) * 1024 ** 2,
});

const address = await app.start(num('PORT', 8787), env.HOST ?? '127.0.0.1');
console.log(`TideDrop relay listening on ${address.address}:${address.port}`);

for (const signal of ['SIGINT', 'SIGTERM']) {
    process.on(signal, async () => {
        await app.close();
        process.exit(0);
    });
}
