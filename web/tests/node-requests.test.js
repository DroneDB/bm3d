// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The requests a node makes: one for a node whose texture follows its payload in the file, two for a
// file written the old way, and what happens to that one request when the node is dropped, shares its
// texture, fails or is served by the cache. The decoder and the browser's image decoder are stubs: the
// payloads of the test models are not corto streams.

import { afterEach, beforeAll, afterAll, describe, expect, it } from 'vitest';

import { getContext } from '../src/context.js';
import { Bm3dError, ErrorCode } from '../src/format.js';
import { ABSENT, Bm3dMesh, READY } from '../src/mesh.js';
import { fakeGl } from './support/fake-gl.js';
import { model } from './support/models.js';
import { startServer } from './support/server.js';
import { LAYOUT } from './support/writer.js';

beforeAll(() => {
	globalThis.Image = class {
		decode() {
			return Promise.resolve();
		}
	};
});
afterAll(() => {
	delete globalThis.Image;
});

const servers = [];
afterEach(async () => {
	await Promise.all(servers.splice(0).map((server) => server.close()));
});

/** A decoder that answers every node with an empty model and keeps the bytes it was given. */
function stubDecoder({ fail = () => null } = {}) {
	const decoder = {
		payloads: new Map(),
		calls: [],
		async decode(buffer, expected) {
			const node = decoder.calls.length;
			decoder.calls.push(expected.vertexCount);
			const error = fail(expected, decoder.calls.filter((count) => count === expected.vertexCount).length);
			if (error) throw error;
			decoder.payloads.set(expected.vertexCount, Array.from(new Uint8Array(buffer)));
			return { position: new Float32Array(3 * expected.vertexCount), index: new Uint16Array(3 * expected.faceCount), uv: new Float32Array(2 * expected.vertexCount), node };
		},
	};
	return decoder;
}

/**
 * A mesh of the test model in `layout` on a server, a context, and what happens to it. The model's
 * nodes are 1 and 2 (they share texture 1, which follows the payload of node 1 in the interleaved layout),
 * 0, 3 and 4; the payload of node 1 has 48 bytes, so no padding comes before its texture, and the others have some.
 */
async function setup({ layout = LAYOUT.INTERLEAVED, decoder = stubDecoder(), fetch, cache, bytes = model({ layout }), mesh: tweak, server: running } = {}) {
	const server = running || (await startServer((path) => (path === '/model.bm3d' ? { data: bytes } : null)));
	if (!running) servers.push(server);
	const gl = fakeGl({ returns: { createBuffer: () => ({}), createTexture: () => ({}) } });
	const context = getContext(gl);
	const errors = [];
	const mesh = new Bm3dMesh(`${server.url}/model.bm3d`, { fetch, cache, onError: (error, node) => errors.push({ error, node }) });
	await mesh.ready;
	Object.defineProperty(mesh, 'decoder', { value: decoder });
	if (tweak) tweak(mesh);
	server.requests.length = 0;
	const arrived = [];
	const instance = { onUpdate: () => arrived.splice(0).forEach((resolve) => resolve()) };
	/** Resolves when node `id` is ready, or fails. */
	const settled = (id) =>
		new Promise((resolve) => {
			const check = () => (mesh.status[id] === READY ? resolve() : arrived.push(check));
			const original = mesh.options.onError;
			mesh.options.onError = (error, node) => {
				original(error, node);
				if (node === id) resolve();
			};
			check();
		});
	const ranges = () => server.requests.filter((r) => r.range).map((r) => r.range);
	return { server, gl, context, mesh, instance, decoder, errors, settled, ranges, bytes };
}

const rangeOf = (from, to) => `bytes=${from}-${to - 1}`;

/** The range of the payload of node `id` and the range that holds it and its texture. */
function spans(mesh, id) {
	const [from, to] = mesh.payloadRange(id);
	const [, textureEnd] = mesh.textureRange(mesh.textureOf(id));
	return { payload: rangeOf(from, to), both: rangeOf(from, textureEnd), texture: rangeOf(...mesh.textureRange(mesh.textureOf(id))) };
}

describe('a node whose texture follows its payload', () => {
	it('is read with one request, with the padding between them, and decoded and uploaded', async () => {
		for (const id of [0, 1]) {
			// node 0 has 3 bytes of padding after its payload, node 1 none
			const { mesh, context, instance, decoder, gl, settled, ranges, bytes } = await setup();
			const [from, to] = mesh.payloadRange(id);
			expect(mesh.textureRange(mesh.textureOf(id))[0]).toBe(Math.ceil(to / 8) * 8);
			expect(to % 8 === 0).toBe(id === 1);

			const done = settled(id);
			mesh.request(context, id, instance);
			await done;
			expect(ranges(), `node ${id}`).toEqual([spans(mesh, id).both]);
			expect(mesh.status[id]).toBe(READY);
			expect(decoder.payloads.get(mesh.vertexCounts[id])).toEqual(Array.from(bytes.subarray(from, to)));
			expect(mesh.texids[mesh.textureOf(id)]).not.toBeNull();
			expect(gl.calls.filter((c) => c.name === 'createTexture').length).toBe(1);
			expect(context.pending).toBe(0);
			expect(context.cacheSize).toBe(mesh.nsize[id]);
			expect(mesh.textureLoads.size).toBe(0);
		}
	});

	it('is read with two requests in a file written as bm3d 1.1.3 does, in either order of arrival', async () => {
		const { mesh, context, instance, settled, ranges } = await setup({ layout: LAYOUT.SEPARATE });
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(ranges().sort()).toEqual([spans(mesh, 1).payload, spans(mesh, 1).texture].sort());
		expect(mesh.status[1]).toBe(READY);
	});

	it('is read with two requests when the texture is not the next thing in the file', async () => {
		// the padding is more than the 7 bytes the writer leaves
		const bytes = model({ layout: LAYOUT.INTERLEAVED });
		const { mesh, context, instance, settled, ranges } = await setup({ bytes, mesh: (m) => (m.index.textures.offset[m.textureOf(0)] += 8) });
		const done = settled(0);
		mesh.request(context, 0, instance);
		await done;
		expect(ranges().length).toBe(2);
	});

	it('does not read a texture that another node is loading or has put on the GPU again', async () => {
		// nodes 1 and 2 share texture 1, which follows node 1
		const loading = await setup();
		loading.mesh.request(loading.context, 1, loading.instance);
		const second = loading.settled(2);
		loading.mesh.request(loading.context, 2, loading.instance);
		await second;
		await loading.settled(1);
		expect(loading.ranges().sort()).toEqual([spans(loading.mesh, 1).both, spans(loading.mesh, 2).payload].sort());
		expect(loading.gl.calls.filter((c) => c.name === 'createTexture').length).toBe(1);

		// the other way round: node 2 is not followed by its texture, so it takes two requests, and node 1 then one
		const { server, mesh, context, instance, settled, ranges } = await setup();
		const first = settled(2);
		mesh.request(context, 2, instance);
		await first;
		expect(ranges().sort()).toEqual([spans(mesh, 2).payload, spans(mesh, 2).texture].sort());
		server.requests.length = 0;
		const next = settled(1);
		mesh.request(context, 1, instance);
		await next;
		expect(ranges()).toEqual([spans(mesh, 1).payload]);
		expect(mesh.status[1]).toBe(READY);
	});

	it('is a model without textures read as ever', async () => {
		const { mesh, context, instance, settled, ranges } = await setup({ bytes: model({ textures: false }) });
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(ranges()).toEqual([rangeOf(...mesh.payloadRange(1))]);
	});
});

describe('the request of a node that is dropped', () => {
	/** A fetch that keeps what became of each request for a range, as `outcomes`. */
	function spyFetch() {
		const spy = { armed: false, outcomes: [] };
		spy.fetch = (url, init) => {
			if (!spy.armed) return fetch(url, init);
			const request = fetch(url, init);
			spy.outcomes.push(request.then(() => 'answered', (error) => error.name));
			return request;
		};
		return spy;
	}

	it('is stopped when no other node wants the texture, and nothing is uploaded', async () => {
		const spy = spyFetch();
		const { mesh, context, instance, gl, errors, settled } = await setup({ fetch: spy.fetch });
		spy.armed = true;
		const calls = gl.calls.length;
		mesh.request(context, 1, instance);
		expect(mesh.textureLoads.size).toBe(1);
		mesh.release(context, 1);
		expect(mesh.status[1]).toBe(ABSENT);
		expect(mesh.textureLoads.size).toBe(0);
		expect(mesh.texref[1]).toBe(0);
		expect(await Promise.all(spy.outcomes)).toEqual(['AbortError']);
		await new Promise((resolve) => setImmediate(resolve));
		expect(gl.calls.slice(calls).map((c) => c.name).filter((name) => name !== 'deleteBuffer')).toEqual([]);
		expect(errors).toEqual([]);
		expect(context.pending).toBe(0);
		expect(mesh.isAvailable(1)).toBe(true);

		// asked for again, the node is loaded as if nothing had been
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(mesh.status[1]).toBe(READY);
		expect(mesh.texids[1]).not.toBeNull();
	});

	it('goes on for the node that waits for the same texture, whose texture then arrives and is kept', async () => {
		const spy = spyFetch();
		const { mesh, context, instance, decoder, errors, settled } = await setup({ fetch: spy.fetch });
		spy.armed = true;
		mesh.request(context, 1, instance); // reads node 1 and the texture it shares with node 2
		mesh.request(context, 2, instance);
		mesh.release(context, 1);
		expect(mesh.textureLoads.size).toBe(1);
		expect(mesh.texref[1]).toBe(1);
		await settled(2);
		expect(await Promise.all(spy.outcomes)).toEqual(['answered', 'answered']);
		expect(mesh.status[2]).toBe(READY);
		expect(mesh.status[1]).toBe(ABSENT);
		expect(mesh.texids[1]).not.toBeNull();
		expect(decoder.calls).toEqual([mesh.vertexCounts[2]]); // the payload of the node that went is not decoded
		expect(errors).toEqual([]);
		// the texture goes with the last node that holds it
		mesh.release(context, 2);
		expect(mesh.texids[1]).toBeNull();
	});

	it('stops the shared request when the last node that waits for its texture goes too', async () => {
		const spy = spyFetch();
		const { mesh, context, instance } = await setup({ fetch: spy.fetch });
		spy.armed = true;
		mesh.request(context, 1, instance);
		mesh.request(context, 2, instance);
		mesh.release(context, 1);
		expect(mesh.textureLoads.size).toBe(1);
		mesh.release(context, 2);
		expect(mesh.textureLoads.size).toBe(0);
		const outcomes = await Promise.all(spy.outcomes);
		expect(outcomes).toContain('AbortError');
		expect(outcomes.length).toBe(2);
	});
});

describe('the failures of a node read with one request', () => {
	/** A source.read that changes the bytes of the combined request of node `id` with `change(bytes, textureStart)`. */
	const tamper = (id, change) => (mesh) => {
		const [from] = mesh.payloadRange(id);
		const to = mesh.textureRange(mesh.textureOf(id))[1];
		const read = mesh.source.read.bind(mesh.source);
		mesh.source.read = async (start, end, options) => {
			const bytes = await read(start, end, options);
			if (start === from && end === to) change(new Uint8Array(bytes), mesh.textureRange(mesh.textureOf(id))[0] - from);
			return bytes;
		};
	};

	it('is a corrupt node when the payload is corrupt, and the corrupt bytes are not asked for again', async () => {
		const decoder = stubDecoder({ fail: (expected) => new Bm3dError(ErrorCode.CORRUPT_NODE, `node of ${expected.vertexCount} vertices`) });
		const { mesh, context, instance, errors, settled, ranges } = await setup({ decoder });
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(errors.length).toBe(1);
		expect(errors[0].node).toBe(1);
		expect(errors[0].error.code).toBe(ErrorCode.CORRUPT_NODE);
		expect(mesh.status[1]).toBe(ABSENT);
		expect(mesh.failedUntil[1]).toBe(Infinity);
		expect(mesh.texref[1]).toBe(0);
		expect(mesh.textureLoads.size).toBe(0);
		expect(context.pending).toBe(0);
		expect(context.cacheSize).toBe(0);
		expect(ranges().length).toBe(1);
	});

	it('is a corrupt texture when the image is corrupt, and the node does not show', async () => {
		const { mesh, context, instance, errors, settled, gl } = await setup({ mesh: tamper(1, (bytes, at) => bytes.fill(0, at)) });
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(errors.length).toBe(1);
		expect(errors[0].error.code).toBe(ErrorCode.CORRUPT_TEXTURE);
		expect(mesh.status[1]).toBe(ABSENT);
		expect(mesh.failedUntil[1]).toBe(Infinity);
		expect(mesh.texids[1]).toBeNull();
		expect(gl.calls.filter((c) => c.name === 'createTexture').length).toBe(0);
		expect(context.cacheSize).toBe(0);
	});

	/** A fetch that fails the next `failures.left` requests for a range of the file (not the header) once armed. */
	function flakyFetch(failures) {
		return async (url, init) => {
			if (!failures.armed || failures.left === 0 || init.headers.Range === 'bytes=0-127') return fetch(url, init);
			failures.left--;
			failures.count++;
			throw new TypeError('network down');
		};
	}

	it('is made again when the network fails: the two parts of one request failing count as one failure', async () => {
		const failures = { armed: false, left: 2, count: 0 };
		const { mesh, context, instance, errors, settled } = await setup({ fetch: flakyFetch(failures) });
		failures.armed = true;
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(failures.count).toBe(2);
		expect(mesh.status[1]).toBe(READY);
		expect(errors).toEqual([]);
	});

	it('is given up when the network stays down, and tried again later', async () => {
		const failures = { armed: false, left: 100, count: 0 };
		const { mesh, context, instance, errors, settled } = await setup({ fetch: flakyFetch(failures) });
		failures.armed = true;
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(errors.length).toBe(1);
		expect(errors[0].error.name).toBe('TypeError');
		expect(mesh.status[1]).toBe(ABSENT);
		expect(Number.isFinite(mesh.failedUntil[1])).toBe(true);
		expect(context.pending).toBe(0);
		expect(mesh.textureLoads.size).toBe(0);
		// the node costs MAX_RETRIES + 1 failed requests, not twice that
		expect(failures.count).toBeLessThanOrEqual(4);
	});

	it('asks again for the payload only when the texture is there and the geometry failed', async () => {
		const decoder = stubDecoder({ fail: (expected, attempt) => (attempt === 1 ? new Error('the worker was restarted') : null) });
		const { mesh, context, instance, errors, settled, ranges, gl } = await setup({ decoder });
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(errors).toEqual([]);
		expect(ranges()).toEqual([spans(mesh, 1).both, spans(mesh, 1).payload]);
		expect(gl.calls.filter((c) => c.name === 'createTexture').length).toBe(1);
		expect(mesh.status[1]).toBe(READY);
	});

	it('asks again for the texture only when the geometry is there and the texture failed', async () => {
		let uploads = 0;
		const { mesh, context, instance, errors, settled, ranges, gl } = await setup();
		const create = gl.createTexture;
		gl.createTexture = () => {
			if (uploads++ === 0) throw new Error('out of memory');
			return create();
		};
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect(errors).toEqual([]);
		expect(ranges()).toEqual([spans(mesh, 1).both, spans(mesh, 1).texture]);
		expect(mesh.status[1]).toBe(READY);
	});
});

/** A store of the cache in memory, as the cache.js interface says. */
function memoryStore() {
	const entries = new Map();
	return {
		entries,
		get: async (key) => entries.get(key)?.slice(0),
		put: async (key, url, file, bytes) => void entries.set(key, bytes),
		evict: async () => {},
	};
}

describe('a model in the cache (cache: true)', () => {
	const shared = new Map(); // the server of the file a store holds: the keys of the cache have its URL
	/** The nodes of the model, each loaded once through the cache `store`; returns the requests the server saw. */
	async function visit(store, options = {}) {
		const { server, mesh, context, instance, settled, ranges } = await setup({ cache: store, server: shared.get(store), ...options });
		shared.set(store, server);
		for (const id of [0, 1, 2, 3, 4]) {
			const done = settled(id);
			mesh.request(context, id, instance);
			await done;
		}
		return { server, mesh, ranges: ranges(), context };
	}

	it('stores what one request read, so that the next visit asks the server for no node', async () => {
		const store = memoryStore();
		const first = await visit(store);
		// 3 textures: nodes 0, 1 and 3 read with a texture, 2 and 4 alone (2 shares texture 1, 4 texture 2)
		expect(first.ranges.length).toBe(5);

		const second = await visit(store);
		expect(second.ranges).toEqual([]);
		for (const id of [0, 1, 2, 3, 4]) expect(second.mesh.status[id]).toBe(READY);
	});

	it('serves a model that bm3d-viewer 1.1.3 stored, two requests for each node, without a node request', async () => {
		const store = memoryStore();
		// the old viewer: the same file, a request for the payload and one for the texture
		const old = await visit(store, { mesh: (mesh) => (mesh.canReadWithTexture = () => false) });
		expect(old.ranges.length).toBe(8);

		const now = await visit(store);
		expect(now.ranges).toEqual([]);
	});

	it('serves a file of the old layout as before', async () => {
		const store = memoryStore();
		await visit(store, { layout: LAYOUT.SEPARATE });
		const again = await visit(store, { layout: LAYOUT.SEPARATE });
		expect(again.ranges).toEqual([]);
	});

	it('asks only for the part that is not stored', async () => {
		const store = memoryStore();
		const first = await setup({ cache: store });
		await first.mesh.source.read(...first.mesh.textureRange(0)); // the texture of node 0, and not its payload
		const { mesh, context, instance, settled, ranges } = await setup({ cache: store, server: first.server });
		const done = settled(0);
		mesh.request(context, 0, instance);
		await done;
		expect(ranges()).toEqual([rangeOf(...mesh.payloadRange(0))]);
		expect(mesh.status[0]).toBe(READY);
	});
});
