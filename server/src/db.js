// SPDX-License-Identifier: GPL-3.0-or-later
// The server's records: groups, devices and waiting items. Everything in here is either a random
// id, a hash, a size or ciphertext (see PROTOCOL.md).
import { DatabaseSync } from 'node:sqlite';

export function openDb(path) {
    const db = new DatabaseSync(path);
    db.exec(`
        PRAGMA journal_mode = WAL;
        PRAGMA foreign_keys = ON;
        CREATE TABLE IF NOT EXISTS groups (
            id          TEXT PRIMARY KEY,
            token_hash  TEXT NOT NULL,
            created     INTEGER NOT NULL,
            rotated_to  TEXT,
            rotated_at  INTEGER
        );
        CREATE TABLE IF NOT EXISTS devices (
            group_id    TEXT NOT NULL REFERENCES groups(id) ON DELETE CASCADE,
            device_id   TEXT NOT NULL,
            public_key  TEXT NOT NULL,
            name        TEXT NOT NULL,
            last_seen   INTEGER NOT NULL,
            PRIMARY KEY (group_id, device_id)
        );
        CREATE TABLE IF NOT EXISTS removed (
            group_id    TEXT NOT NULL REFERENCES groups(id) ON DELETE CASCADE,
            device_id   TEXT NOT NULL,
            PRIMARY KEY (group_id, device_id)
        );
        CREATE TABLE IF NOT EXISTS sealed_keys (
            group_id    TEXT NOT NULL REFERENCES groups(id) ON DELETE CASCADE,
            device_id   TEXT NOT NULL,
            sealed_key  TEXT NOT NULL,
            PRIMARY KEY (group_id, device_id)
        );
        CREATE TABLE IF NOT EXISTS items (
            id          TEXT PRIMARY KEY,
            group_id    TEXT NOT NULL REFERENCES groups(id) ON DELETE CASCADE,
            sender      TEXT NOT NULL,
            kind        TEXT NOT NULL,
            meta        TEXT NOT NULL,
            chunks      INTEGER NOT NULL,
            size        INTEGER NOT NULL,
            created     INTEGER NOT NULL,
            ready       INTEGER NOT NULL,
            received    INTEGER NOT NULL DEFAULT 0
        );
        CREATE TABLE IF NOT EXISTS recipients (
            item_id     TEXT NOT NULL REFERENCES items(id) ON DELETE CASCADE,
            device_id   TEXT NOT NULL,
            acked       INTEGER NOT NULL DEFAULT 0,
            PRIMARY KEY (item_id, device_id)
        );
        CREATE INDEX IF NOT EXISTS items_group ON items(group_id);
    `);
    return db;
}

// Runs fn in a transaction.
export function tx(db, fn) {
    db.exec('BEGIN IMMEDIATE');
    try {
        const r = fn();
        db.exec('COMMIT');
        return r;
    } catch (e) {
        db.exec('ROLLBACK');
        throw e;
    }
}
