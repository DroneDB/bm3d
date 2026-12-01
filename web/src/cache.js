// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The opt-in cache of the bytes a model is made of (its index, node payloads and textures), in the
// browser's IndexedDB. An entry belongs to one version of one file: the key is the URL, the format
// version and the ETag of the file, so a file that is replaced (new ETag) is never answered from
// the old bytes, and the entries of the old version are deleted when the new one is opened.
// A file whose server gives no ETag is not cached: there would be no way to know it is current.
//
// A store is `{ get(key), put(key, url, fileKey, buffer), evict(url, keepFileKey) }`, all asynchronous;
// the IndexedDB store below is the one the viewer makes, and a host can pass its own.

const DATABASE = 'bm3d-viewer';
const STORE = 'ranges';

function promisify(request) {
	return new Promise((resolve, reject) => {
		request.onsuccess = () => resolve(request.result);
		request.onerror = () => reject(request.error);
	});
}

function transactionDone(transaction) {
	return new Promise((resolve, reject) => {
		transaction.oncomplete = () => resolve();
		transaction.onerror = () => reject(transaction.error);
		transaction.onabort = () => reject(transaction.error);
	});
}

/** The store in IndexedDB, or null where the browser has none. */
export function createIndexedDbStore(indexedDB = globalThis.indexedDB) {
	if (!indexedDB) return null;
	const opening = new Promise((resolve, reject) => {
		const request = indexedDB.open(DATABASE, 1);
		request.onupgradeneeded = () => {
			const store = request.result.createObjectStore(STORE, { keyPath: 'key' });
			store.createIndex('url', 'url');
		};
		request.onsuccess = () => resolve(request.result);
		request.onerror = () => reject(request.error);
	});
	const objectStore = async (mode) => (await opening).transaction(STORE, mode);

	return {
		async get(key) {
			const record = await promisify((await objectStore('readonly')).objectStore(STORE).get(key));
			return record ? record.bytes : undefined;
		},
		async put(key, url, fileKey, bytes) {
			const transaction = await objectStore('readwrite');
			transaction.objectStore(STORE).put({ key, url, fileKey, bytes });
			await transactionDone(transaction);
		},
		async evict(url, keepFileKey) {
			const transaction = await objectStore('readwrite');
			const cursorRequest = transaction.objectStore(STORE).index('url').openCursor(IDBKeyRange.only(url));
			cursorRequest.onsuccess = () => {
				const cursor = cursorRequest.result;
				if (!cursor) return;
				if (cursor.value.fileKey !== keepFileKey) cursor.delete();
				cursor.continue();
			};
			await transactionDone(transaction);
		},
	};
}

/** The key of one version of one file. */
export function fileKey(url, formatVersion, etag) {
	return `${url}|v${formatVersion}|${etag}`;
}

/**
 * A source that answers from `store` what it has and keeps what it reads, for a file whose
 * URL, version and ETag make `key`. A failure of the store (full disk, private browsing) is
 * ignored: the cache is an optimisation and the bytes come from the network.
 *
 * Each entry is one range that was asked for, under the key of its two ends: the node payloads and
 * the textures are kept one by one whichever way they were read. A viewer that reads a node and its
 * texture with one request (`readParts`) keeps the two parts, and a viewer that has them in the cache
 * from a visit that read them one by one (or the other way round) finds them, so a model stored by
 * any version of the viewer is served without a request.
 */
export function cachedSource(source, store, url, key) {
	store.evict(url, key).catch(() => {});
	const entry = (start, end) => `${key}#${start}-${end}`;
	const lookup = (start, end) => store.get(entry(start, end)).catch(() => undefined);
	// A copy: the caller may hand `bytes` to a worker (which detaches it) before the store clones it
	const remember = (start, end, bytes) => store.put(entry(start, end), url, key, bytes.slice(0)).catch(() => {});

	const fetchRange = async (start, end, options) => {
		const bytes = await source.read(start, end, options);
		remember(start, end, bytes);
		return bytes;
	};

	return {
		...source,
		async read(start, end, options) {
			return (await lookup(start, end)) || fetchRange(start, end, options);
		},
		/**
		 * The parts of the range `start` .. `end - 1`: from the store where it has them; a part it lacks
		 * is read from the network, with one request for the whole range when it has none of them.
		 */
		async readParts(start, end, parts, options) {
			const found = await Promise.all(parts.map(([from, to]) => lookup(from, to)));
			if (found.every(Boolean)) return found;
			const absent = parts.filter((_, i) => !found[i]);
			if (absent.length === parts.length) {
				const whole = await source.read(start, end, options);
				return parts.map(([from, to]) => {
					const bytes = whole.slice(from - start, to - start);
					remember(from, to, bytes);
					return bytes;
				});
			}
			return Promise.all(parts.map(([from, to], i) => found[i] || fetchRange(from, to, options)));
		},
	};
}
