// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The limit on the range requests for nodes that are open at the same time on one WebGL context:
// measured at the server, with a file in the new layout (a request for a node) and one written the old way
// (two requests for a node), and the rules of the slots it is made of.

import { describe, expect, it } from 'vitest';
import { PerspectiveCamera } from 'three';

import { MAX_OPEN_REQUESTS, RequestSlots, SlotClaim } from '../src/context.js';
import { Bm3dError, ErrorCode } from '../src/format.js';
import { Instance } from '../src/instance.js';
import { ABSENT, Bm3dMesh, LOADING, READY } from '../src/mesh.js';
import { fakeWebp } from './support/models.js';
import { setupMesh, spans, stubDecoder, useMeshSetup } from './support/mesh-setup.js';
import { buildBm3d, LAYOUT } from './support/writer.js';

useMeshSetup();

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

/** Waits until `done()` is true. */
async function until(done) {
	for (let guard = 0; !done(); guard++) {
		expect(guard).toBeLessThan(2000);
		await sleep(1);
	}
}

/** The nodes of `mesh` that are loading. */
const loading = (mesh) => Array.from(mesh.status.keys()).filter((id) => mesh.status[id] === LOADING);

/** A root and `count` leaves, each with a texture of its own: a model that has more nodes than the limit allows requests. */
function wideModel(count, layout) {
	const node = (i, patches, faceCount) => ({
		payload: Uint8Array.from({ length: 40 + i }, (_, k) => (i * 31 + k) & 0xff),
		error: i === 0 ? 1 : 0.5,
		vertexCount: 6,
		faceCount,
		cone: [0, 0, 32766, 32760],
		sphere: [0, 0, 0, 1],
		tightRadius: 1,
		patches,
	});
	const nodes = [node(0, Array.from({ length: count }, (_, i) => ({ node: i + 1, triangleOffset: i + 1, texture: 0 })), count)];
	for (let i = 1; i <= count; i++) nodes.push(node(i, [{ node: -1, triangleOffset: 1, texture: i }], 1));
	return buildBm3d({ nodes, textures: Array.from({ length: count + 1 }, (_, i) => fakeWebp(40 + i)), layout, sphere: { center: [0, 0, 0], radius: 1 } });
}

/** Loads node `id` alone and waits until it is there: a model whose root has arrived starts its other nodes as the limits allow. */
async function loadNode({ context, mesh, instance, settled }, id = 0) {
	const done = settled(id);
	mesh.request(context, id, instance);
	await done;
	expect(mesh.status[id]).toBe(READY);
}

/** Asks for every node, the largest error first, as the frames of a viewer do, until they are all there. */
async function loadAll({ context, mesh, instance }, { pace = 2 } = {}) {
	const nodes = Array.from({ length: mesh.sink }, (_, i) => i);
	for (let guard = 0; nodes.some((id) => mesh.status[id] !== READY); guard++) {
		expect(guard).toBeLessThan(2000);
		context.candidates = nodes.filter((id) => mesh.status[id] === ABSENT && mesh.isAvailable(id)).map((id) => ({ id, mesh, instance, error: nodes.length - id, frame: 0 }));
		context.updateCache();
		await sleep(pace);
	}
}

describe('the range requests for nodes that are open at the same time', () => {
	it('stay at the limit, 6, for a file in the new layout (a request for each node)', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), serverOptions: { delay: 15 } });
		expect(loaded.context.limits.openRequests).toBe(MAX_OPEN_REQUESTS);
		expect(MAX_OPEN_REQUESTS).toBeLessThanOrEqual(6);
		await loadAll(loaded);
		expect(loaded.server.traffic.maxOpen).toBe(6);
		expect(loaded.server.requests.filter((r) => r.range).length).toBe(31);
		expect(loaded.errors).toEqual([]);
		expect(loaded.context.slots.used).toBe(0);
	});

	it('stay at the limit for a file written by bm3d 1.1.3 (two requests for a node)', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.SEPARATE), serverOptions: { delay: 15 } });
		await loadAll(loaded);
		expect(loaded.server.traffic.maxOpen).toBe(6);
		expect(loaded.server.requests.filter((r) => r.range).length).toBe(62);
		expect(loaded.errors).toEqual([]);
		expect(loaded.context.slots.used).toBe(0);
	});

	it('are as many as the limit, and never more, when the frames of a view ask for the nodes, in either layout', async () => {
		for (const layout of [LAYOUT.INTERLEAVED, LAYOUT.SEPARATE]) {
			const loaded = await setupMesh({ bytes: wideModel(30, layout), serverOptions: { delay: 15 } });
			const { context, mesh, gl, server } = loaded;
			context.meshes.push(mesh); // a view of the same file on the same context shares it
			const instance = new Instance(gl);
			instance.open(mesh.url);
			await mesh.ready;
			const camera = new PerspectiveCamera(45, 1, 0.1, 100);
			camera.position.set(0, 0, 4);
			camera.updateMatrixWorld();
			let reached = 0;
			for (let guard = 0; mesh.status.indexOf(ABSENT) !== mesh.sink || context.pending > 0; guard++) {
				expect(guard).toBeLessThan(2000);
				instance.updateView([0, 0, 800, 800], camera.projectionMatrix.elements, camera.matrixWorldInverse.elements);
				context.frame++;
				instance.traversal();
				context.updateCache();
				expect(context.slots.used).toBeLessThanOrEqual(6);
				if (context.slots.used === 6) reached++;
				await sleep(2);
			}
			expect(server.traffic.maxOpen, layout).toBe(6);
			expect(reached, layout).toBeGreaterThan(10); // and not for one moment only
			expect(server.requests.filter((r) => r.range).length).toBe(layout === LAYOUT.INTERLEAVED ? 31 : 62);
			expect(loaded.errors).toEqual([]);
		}
	});

	it('follow the limit of the context, and a node of two requests still loads when the limit is odd', async () => {
		for (const [layout, limit] of [[LAYOUT.INTERLEAVED, 3], [LAYOUT.SEPARATE, 3], [LAYOUT.SEPARATE, 5], [LAYOUT.SEPARATE, 2], [LAYOUT.SEPARATE, 1]]) {
			const loaded = await setupMesh({ bytes: wideModel(12, layout), serverOptions: { delay: 10 } });
			loaded.context.limits.openRequests = limit;
			await loadAll(loaded);
			expect(loaded.server.traffic.maxOpen, `${layout} ${limit}`).toBeLessThanOrEqual(Math.max(2, limit));
			expect(loaded.errors).toEqual([]);
		}
	});

	it('do not include the requests that the cache answers', async () => {
		const entries = new Map();
		const store = {
			get: async (key) => entries.get(key)?.slice(0),
			put: async (key, url, file, bytes) => void entries.set(key, bytes),
			evict: async () => {},
		};
		const first = await setupMesh({ bytes: wideModel(20, LAYOUT.INTERLEAVED), cache: store, serverOptions: { delay: 5 } });
		await loadAll(first);

		// every node is in the cache: no request is open, and the nodes load all the same, with the narrowest limit
		const second = await setupMesh({ cache: store, server: first.server });
		second.context.limits.openRequests = 2;
		first.server.traffic.maxOpen = 0;
		first.server.requests.length = 0;
		await loadAll(second);
		expect(first.server.requests.length).toBe(0);
		expect(first.server.traffic.maxOpen).toBe(0);
		expect(second.context.slots.used).toBe(0);
	});

	describe('with the first node of the model, and the cache', () => {
		const memoryStore = () => {
			const entries = new Map();
			return { entries, get: async (key) => entries.get(key)?.slice(0), put: async (key, url, file, bytes) => void entries.set(key, bytes), evict: async () => {} };
		};

		/** A stored model of `count` leaves; with `rootOnly`, the stored ranges of the leaves are dropped from the store. */
		async function storedModel(count, { rootOnly = false } = {}) {
			const store = memoryStore();
			const first = await setupMesh({ bytes: wideModel(count, LAYOUT.INTERLEAVED), cache: store, serverOptions: { delay: 5 } });
			await loadAll(first);
			if (rootOnly) {
				const rootRanges = [first.mesh.payloadRange(0), first.mesh.textureRange(first.mesh.textureOf(0))].map(([a, b]) => `${a}-${b}`);
				for (let id = 1; id <= count; id++) {
					for (const [a, b] of [first.mesh.payloadRange(id), first.mesh.textureRange(first.mesh.textureOf(id))]) {
						const range = `${a}-${b}`;
						if (rootRanges.includes(range)) continue;
						for (const key of [...store.entries.keys()]) if (key.endsWith(`#${range}`)) store.entries.delete(key);
					}
				}
			}
			return { store, server: first.server };
		}

		/**
		 * Two views of the model: `rooter` lists the root, `waiter` the leaves, and lists them again whenever it is told to
		 * (as a viewer that draws on every update does), so only the wake when the root is READY can start the leaves.
		 */
		function views(loaded, count) {
			const updates = { wakes: 0, atRoot: -1 }; // the times the waiter is told while none of its nodes has started: the wake, not an arrival
			const { context, mesh } = loaded;
			context.meshes.push(mesh);
			const rooter = { onUpdate: () => (updates.atRoot = updates.wakes) }; // the root is READY: the wake is after this
			const listLeaves = () => {
				context.candidates = Array.from({ length: count }, (_, i) => ({ id: i + 1, mesh, instance: waiter, error: 49 - i, frame: 0 }));
				context.updateCache();
			};
			const waiter = {
				onUpdate: () => {
					if (mesh.status.slice(1, mesh.sink).every((status) => status === 0)) updates.wakes++;
					listLeaves();
				},
			};
			const start = () => {
				context.candidates = [{ id: 0, mesh, instance: rooter, error: 100, frame: 0 }, ...Array.from({ length: count }, (_, i) => ({ id: i + 1, mesh, instance: waiter, error: 49 - i, frame: 0 }))];
				context.updateCache();
			};
			return { updates, start };
		}

		it('a stored model: the root comes from the cache, the gate opens, the view that waited is told and starts its nodes, no node is requested', async () => {
			const { store, server } = await storedModel(12);
			const loaded = await setupMesh({ cache: store, server });
			const { context, mesh } = loaded;
			context.limits.openRequests = 2;
			const { updates, start } = views(loaded, 12);
			server.requests.length = 0;
			server.traffic.maxOpen = 0;
			start();
			// only the root starts, and the view of the leaves is held back
			expect(loading(mesh)).toEqual([0]);
			expect(mesh.waitsForFirstNode).toBe(true);
			await until(() => mesh.status[0] === READY);
			expect(mesh.waitsForFirstNode).toBe(false);
			// the wake itself: nothing lists the nodes but the view that is told, and the leaves start
			await sleep(0);
			expect(updates.wakes).toBeGreaterThan(updates.atRoot);
			expect(mesh.status.slice(1, mesh.sink).some((status) => status !== 0)).toBe(true); // and its nodes started
			await until(() => context.pending === 0 && mesh.status.slice(0, mesh.sink).every((status) => status === READY));
			expect(server.requests.filter((r) => r.range).length).toBe(0);
			expect(server.traffic.maxOpen).toBe(0);
			expect(loaded.errors).toEqual([]);
			expect(context.slots.used).toBe(0);
		});

		it('a root in the cache and no other node: the others go to the server only when the root is READY', async () => {
			const { store, server } = await storedModel(8, { rootOnly: true });
			const loaded = await setupMesh({ cache: store, server });
			const { context, mesh } = loaded;
			const { updates, start } = views(loaded, 8);
			server.requests.length = 0;
			start();
			expect(loading(mesh)).toEqual([0]);
			await until(() => mesh.status[0] === READY);
			expect(server.requests.length).toBe(0); // the root never went to the server, and nothing else was asked for before it
			await sleep(0);
			expect(updates.wakes).toBeGreaterThan(updates.atRoot);
			expect(mesh.status.slice(1, mesh.sink).some((status) => status !== 0)).toBe(true);
			await until(() => context.pending === 0 && mesh.status.slice(0, mesh.sink).every((status) => status === READY));
			expect(server.requests.filter((r) => r.range).length).toBe(8); // a request for each leaf, none for the root
			expect(loaded.errors).toEqual([]);
			expect(context.slots.used).toBe(0);
		});
	});

	it('are started for the nodes with the largest error first', async () => {
		const loaded = await setupMesh({ bytes: wideModel(20, LAYOUT.INTERLEAVED), serverOptions: { delay: 10 } });
		const order = [];
		const request = loaded.mesh.request.bind(loaded.mesh);
		loaded.mesh.request = (context, id, instance) => {
			order.push(id);
			request(context, id, instance);
		};
		await loadAll(loaded);
		expect(order).toEqual(Array.from({ length: 21 }, (_, i) => i));
	});

	it('count a request that is made again', async () => {
		const spy = { failures: 3, worst: 0, armed: false };
		const loaded = await setupMesh({
			bytes: wideModel(12, LAYOUT.SEPARATE),
			serverOptions: { delay: 10 },
			fetch: async (url, init) => {
				if (spy.armed) spy.worst = Math.max(spy.worst, loaded.context.slots.used);
				if (spy.armed && spy.failures > 0) {
					spy.failures--;
					throw new TypeError('network down');
				}
				return fetch(url, init);
			},
		});
		// the failures are those of the requests of many nodes at once: the root is there before
		await loadNode(loaded);
		spy.armed = true;
		await loadAll(loaded);
		expect(spy.failures).toBe(0);
		expect(spy.worst).toBeLessThanOrEqual(6);
		expect(loaded.server.traffic.maxOpen).toBeLessThanOrEqual(6);
		expect(loaded.errors).toEqual([]);
		expect(loaded.context.slots.used).toBe(0);
		expect(loaded.context.slots.waiting.length).toBe(0);
	});
});

describe('the slots of a node are given back', () => {
	const settledSlots = async (loaded) => {
		await sleep(30);
		expect(loaded.context.slots.used).toBe(0);
		expect(loaded.context.slots.waiting.length).toBe(0);
	};

	it('when it arrives, in either layout', async () => {
		for (const layout of [LAYOUT.INTERLEAVED, LAYOUT.SEPARATE]) {
			const loaded = await setupMesh({ layout });
			for (const id of [0, 1, 2, 3, 4]) {
				const done = loaded.settled(id);
				loaded.mesh.request(loaded.context, id, loaded.instance);
				expect(loaded.context.slots.used).toBeGreaterThan(0);
				await done;
			}
			await settledSlots(loaded);
		}
	});

	it('when it is dropped, while its requests are open and before they start', async () => {
		const loaded = await setupMesh({ layout: LAYOUT.SEPARATE, serverOptions: { delay: 20 } });
		loaded.mesh.request(loaded.context, 1, loaded.instance);
		expect(loaded.context.slots.used).toBe(2);
		await sleep(5);
		loaded.mesh.release(loaded.context, 1);
		loaded.mesh.request(loaded.context, 3, loaded.instance);
		loaded.mesh.release(loaded.context, 3); // at once: the slots it reserved have not been used
		await settledSlots(loaded);
	});

	it('when its stream is corrupt, and when the network stays down', async () => {
		const corrupt = await setupMesh({ decoder: stubDecoder({ fail: () => new Bm3dError(ErrorCode.CORRUPT_NODE, 'corrupt') }) });
		const done = corrupt.settled(1);
		corrupt.mesh.request(corrupt.context, 1, corrupt.instance);
		await done;
		await settledSlots(corrupt);

		const network = { down: false };
		const down = await setupMesh({
			layout: LAYOUT.SEPARATE,
			fetch: async (url, init) => {
				if (network.down) throw new TypeError('network down');
				return fetch(url, init);
			},
		});
		network.down = true;
		const gone = down.settled(1);
		down.mesh.request(down.context, 1, down.instance);
		await gone;
		expect(down.errors.length).toBe(1);
		await settledSlots(down);
	});
});

describe('a view whose nodes wait for free requests', () => {
	/** The test server's file, with every request held open, and `candidates` as a frame of a view lists them. */
	async function full() {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), serverOptions: { delay: 50 } });
		const { context, mesh } = loaded;
		await loadNode(loaded); // so that the frames start as many nodes as the requests allow
		const view = () => ({ updates: 0, onUpdate() { this.updates++; } });
		const frame = (instance) => {
			context.candidates = Array.from({ length: 10 }, (_, id) => id).filter((id) => mesh.status[id] === ABSENT).map((id) => ({ id, mesh, instance, error: 100 - id, frame: 0 }));
			context.updateCache();
		};
		return { ...loaded, view, frame };
	}
	/** Until the requests that were stopped are over (well before the server would have answered them). */
	const aborts = () => sleep(20);

	it('is told when the requests of nodes that were dropped have ended, so that it asks again', async () => {
		const { context, mesh, view, frame, server } = await full();
		const instance = view();
		frame(instance);
		expect(context.slots.used).toBe(6);
		mesh.flush(context);
		// the requests are stopped but are not over: they count until they are
		expect(context.slots.used).toBe(6);
		frame(instance);
		expect(context.pending).toBe(0);
		expect(instance.updates).toBe(0);
		await aborts();
		expect(instance.updates).toBe(1);
		frame(instance);
		expect(context.pending).toBe(1); // the root was dropped too: it goes alone again
		mesh.flush(context);
		await aborts();
		expect(context.slots.used).toBe(0);
		expect(server.traffic.maxOpen).toBeLessThanOrEqual(6);
	});

	it('is told when it is not the view whose nodes were dropped, and not when it was closed or nothing of it waits', async () => {
		const { context, mesh, view, frame } = await full();
		const [dropped, waits, closed, idle] = [view(), view(), view(), view()];
		frame(dropped);
		frame(waits);
		frame(closed);
		context.refused.delete(closed); // as Instance.close does
		mesh.flush(context);
		expect(waits.updates).toBe(0); // never from inside flush
		await aborts();
		expect([waits.updates, closed.updates, idle.updates]).toEqual([1, 0, 0]);
		expect(context.refused.size).toBe(0);
	});

	it('is told when the requests before its own have failed', async () => {
		const network = { down: false };
		const loaded = await setupMesh({
			bytes: wideModel(30, LAYOUT.INTERLEAVED),
			fetch: async (url, init) => {
				if (network.down) throw new TypeError('network down');
				return fetch(url, init);
			},
		});
		const { context, mesh, errors } = loaded;
		await loadNode(loaded);
		const instance = { updates: 0, onUpdate() { this.updates++; } };
		network.down = true;
		for (const ids of [[1, 2, 3, 4, 5, 6], [7]]) {
			context.candidates = ids.map((id) => ({ id, mesh, instance, error: 100 - id, frame: 0 }));
			context.updateCache();
		}
		expect(context.pending).toBe(6);
		await sleep(10);
		expect(errors.length).toBe(6);
		expect(instance.updates).toBe(1);
		expect(context.slots.used).toBe(0);
	});
});

describe('the first node of a model', () => {
	/** A view of `mesh` that counts how often it is told to draw, and its frame: it lists `ids` (the absent ones), the largest error first, above `base`. */
	const view = () => ({ updates: 0, onUpdate() { this.updates++; } });
	const frame = (context, mesh, instance, { ids = Array.from({ length: 10 }, (_, id) => id), base = 100 } = {}) => {
		context.candidates.push(...ids.filter((id) => mesh.status[id] === ABSENT && mesh.isAvailable(id)).map((id) => ({ id, mesh, instance, error: base - id, frame: 0 })));
		context.updateCache();
	};

	it('goes alone, though more requests are free, and the limits apply once it is there (a frame of a view)', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), serverOptions: { delay: 30 } });
		const { context, mesh, gl, server } = loaded;
		context.meshes.push(mesh);
		const instance = new Instance(gl);
		instance.open(mesh.url);
		await mesh.ready;
		const camera = new PerspectiveCamera(45, 1, 0.1, 100);
		camera.position.set(0, 0, 4);
		camera.updateMatrixWorld();
		const draw = () => {
			instance.updateView([0, 0, 800, 800], camera.projectionMatrix.elements, camera.matrixWorldInverse.elements);
			context.frame++;
			instance.traversal();
			context.updateCache();
		};
		draw();
		expect(loading(mesh)).toEqual([0]);
		expect(context.slots.used).toBe(1);
		expect(context.slots.free).toBe(5);
		await sleep(10);
		draw(); // another frame while the root is on its way
		expect(loading(mesh)).toEqual([0]);
		expect(server.traffic.open).toBe(1);
		await until(() => mesh.status[0] === READY);
		expect(server.traffic.maxOpen).toBe(1);
		draw();
		expect(loading(mesh).length).toBe(6);
		expect(context.slots.used).toBe(6);
		await until(() => mesh.status.indexOf(ABSENT) === mesh.sink && context.pending === 0 ? true : (draw(), false));
		expect(server.traffic.maxOpen).toBe(6);
		expect(loaded.errors).toEqual([]);
		instance.close();
	});

	it('goes alone with its two requests in a file written before 1.4.0, and the view that waited is told when it is there', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.SEPARATE), serverOptions: { delay: 30 } });
		const { context, mesh, server, ranges } = loaded;
		const instance = view();
		frame(context, mesh, instance);
		expect(loading(mesh)).toEqual([0]);
		expect(context.slots.used).toBe(2);
		await sleep(10);
		expect(server.traffic.open).toBe(2);
		await until(() => mesh.status[0] === READY);
		expect(server.traffic.maxOpen).toBe(2);
		const root = spans(mesh, 0);
		expect(ranges().sort()).toEqual([root.payload, root.texture].sort());
		await sleep(0);
		expect(instance.updates).toBeGreaterThan(0); // told to draw again: its frame lists the other nodes
		frame(context, mesh, instance);
		expect(loading(mesh).length).toBe(3); // two requests each
		expect(context.slots.used).toBe(6);
	});

	it('holds the others back while its request is made again, and lets them start when it is given up', async () => {
		const network = { failures: 0, only: null }; // only: the range whose requests fail, when not all of them
		const loaded = await setupMesh({
			bytes: wideModel(30, LAYOUT.INTERLEAVED),
			serverOptions: { delay: 10 },
			fetch: async (url, init) => {
				if (network.failures > 0 && (!network.only || init.headers.Range === network.only)) {
					network.failures--;
					await sleep(5);
					throw new TypeError('network down');
				}
				return fetch(url, init);
			},
		});
		const { context, mesh, errors } = loaded;
		const instance = view();

		// one failure: the request is made again, and the root is there in the end
		network.failures = 1;
		frame(context, mesh, instance);
		await sleep(7);
		frame(context, mesh, instance);
		expect(loading(mesh)).toEqual([0]);
		await until(() => mesh.status[0] === READY);
		expect(errors).toEqual([]);
		mesh.flush(context);
		await until(() => context.slots.used === 0);

		// the network stays down for the root: it is given up, and the next node starts. The view lists its nodes
		// again whenever it is told to, as a viewer draws a frame: told of each request of the root that ends, it
		// finds the root still on its way and waits again, so only the root that is given up can tell it last
		network.only = spans(mesh, 0).both;
		network.failures = 1000;
		instance.updates = 0;
		instance.onUpdate = function () {
			this.updates++;
			frame(context, mesh, this);
		};
		frame(context, mesh, instance);
		expect(loading(mesh)).toEqual([0]);
		await until(() => errors.length === 1);
		expect(errors[0].node).toBe(0);
		expect(mesh.isAvailable(0)).toBe(false);
		await sleep(0);
		expect(instance.updates).toBeGreaterThan(0);
		expect(loading(mesh)).toEqual([1]); // started by the view, and the first node now
		expect(mesh.waitsForFirstNode).toBe(true);
		await until(() => mesh.status[1] === READY);
		expect(loading(mesh).length).toBe(6);
		expect(errors.length).toBe(1);
		instance.onUpdate = null;
		mesh.flush(context);
		await until(() => context.slots.used === 0);
	});

	it('is not waited for when it is dropped, or when the last view of the model is closed', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), serverOptions: { delay: 30 } });
		const { context, mesh, gl } = loaded;
		const instance = view();
		frame(context, mesh, instance);
		expect(loading(mesh)).toEqual([0]);
		mesh.release(context, 0);
		expect(mesh.waitsForFirstNode).toBe(false);
		frame(context, mesh, instance, { ids: [3, 4, 5] });
		expect(loading(mesh)).toEqual([3]);
		mesh.flush(context);
		await until(() => context.slots.used === 0);

		// two views share the model: the root goes on for the one that stays, and is stopped with the last
		context.meshes.push(mesh);
		const [first, second] = [new Instance(gl), new Instance(gl)];
		first.open(mesh.url);
		second.open(mesh.url);
		await mesh.ready;
		frame(context, mesh, first);
		frame(context, mesh, second);
		expect(context.refused.has(second)).toBe(true);
		first.close();
		expect(loading(mesh)).toEqual([0]);
		second.close();
		expect(context.refused.size).toBe(0);
		expect(loading(mesh)).toEqual([]);
		expect(mesh.waitsForFirstNode).toBe(false);
		await until(() => context.slots.used === 0);
	});

	it('tells every view that waited for it when it is there, not only the one that asked for it', async () => {
		let decode;
		const held = new Promise((resolve) => (decode = resolve));
		const stub = stubDecoder();
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), decoder: { decode: async (...args) => (await held, stub.decode(...args)) } });
		const { context, mesh } = loaded;
		const [asks, waits] = [view(), view()];
		frame(context, mesh, asks);
		frame(context, mesh, waits);
		await until(() => context.slots.used === 0); // the bytes are here, the root is being decoded
		await sleep(0);
		expect(waits.updates).toBe(1); // told of the free request: its frame lists the nodes again, and they wait
		frame(context, mesh, waits);
		expect(loading(mesh)).toEqual([0]);
		decode();
		await until(() => mesh.status[0] === READY);
		await sleep(0);
		expect(waits.updates).toBe(2);
		frame(context, mesh, waits);
		expect(loading(mesh).length).toBe(6);
		mesh.flush(context);
	});

	it('tells the views that waited for it when it is given up after its bytes are here (it could not be decoded)', async () => {
		let decode;
		const held = new Promise((resolve) => (decode = resolve));
		const decoder = {
			async decode() {
				await held;
				throw new Bm3dError(ErrorCode.CORRUPT_NODE, 'the payload of the root could not be decoded');
			},
		};
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), decoder });
		const { context, mesh, errors } = loaded;
		const waits = view();
		frame(context, mesh, waits);
		expect(loading(mesh)).toEqual([0]);
		await until(() => context.slots.used === 0); // the bytes are here, the root is being decoded
		await sleep(0);
		expect(waits.updates).toBe(1); // told of the free request: its frame lists the nodes again, and they wait
		frame(context, mesh, waits);
		expect(loading(mesh)).toEqual([0]);
		expect(context.refused.has(waits)).toBe(true);

		// no request ends from now on: only the root that is given up can tell the view
		decode();
		await until(() => errors.length === 1);
		expect(errors[0].node).toBe(0);
		expect(errors[0].error.code).toBe(ErrorCode.CORRUPT_NODE);
		expect(mesh.isAvailable(0)).toBe(false);
		expect(mesh.waitsForFirstNode).toBe(false);
		await sleep(0);
		expect(waits.updates).toBe(2);
		expect(context.refused.size).toBe(0);
		frame(context, mesh, waits);
		expect(loading(mesh)).toEqual([1]);
		mesh.flush(context);
		await until(() => context.slots.used === 0);
	});

	it('is waited for by its own model only, on a context that several models share', async () => {
		const loaded = await setupMesh({ bytes: wideModel(30, LAYOUT.INTERLEAVED), serverOptions: { delay: 10 } });
		const { context, mesh: a } = loaded;
		// another model on the same context, whose nodes are decoded when the test lets them
		let decodeB;
		const heldB = new Promise((resolve) => (decodeB = resolve));
		const b = new Bm3dMesh(a.url, { onError: (error, node) => loaded.errors.push({ error, node }) });
		await b.ready;
		const stub = stubDecoder();
		Object.defineProperty(b, 'decoder', { value: { decode: async (...args) => (await heldB, stub.decode(...args)) } });
		const [viewA, viewB] = [view(), view()];

		// the nodes of b come before those of a (larger errors), but only the roots start
		frame(context, b, viewB, { base: 200 });
		frame(context, a, viewA);
		expect(loading(a)).toEqual([0]);
		expect(loading(b)).toEqual([0]);
		expect(context.slots.used).toBe(2);

		// the root of a is there, the bytes of the root of b too (it is decoded): a takes every request, b still
		// waits for its root
		await until(() => a.status[0] === READY && context.slots.used === 0);
		expect(b.waitsForFirstNode).toBe(true);
		frame(context, b, viewB, { base: 200 });
		frame(context, a, viewA);
		expect(loading(b)).toEqual([0]);
		expect(loading(a).length).toBe(6);
		expect(context.slots.used).toBe(6);

		// and b loads as usual once its root is there
		decodeB();
		await until(() => b.status[0] === READY);
		await until(() => context.slots.used === 0);
		frame(context, b, viewB, { base: 200 });
		expect(loading(b).length).toBe(6);
		expect(loaded.errors).toEqual([]);
		a.flush(context);
		b.flush(context);
	});
});

describe('RequestSlots', () => {
	const limits = (openRequests) => ({ openRequests, nodesPerUpdate: 6 });

	it('hands a slot to the request that waited longest, when one is given back', async () => {
		const slots = new RequestSlots(limits(2));
		await slots.acquire();
		await slots.acquire();
		const order = [];
		const first = slots.acquire().then(() => order.push('first'));
		const second = slots.acquire().then(() => order.push('second'));
		await sleep(1);
		expect(order).toEqual([]);
		expect(slots.used).toBe(2);
		slots.release();
		await first;
		expect(order).toEqual(['first']);
		expect(slots.used).toBe(2);
		slots.release();
		await second;
		expect(order).toEqual(['first', 'second']);
		slots.release(2);
		expect(slots.used).toBe(0);
	});

	it('does not let a request pass those that wait, though a slot is free', async () => {
		const slots = new RequestSlots(limits(3));
		slots.reserve(3);
		let granted = false;
		const waiting = slots.acquire().then(() => (granted = true));
		slots.limits.openRequests = 5;
		slots.release(); // one given back: the one that waits has it
		await waiting;
		expect(granted).toBe(true);
		expect(slots.used).toBe(3);
		await slots.acquire(); // two are free, nobody waits
		expect(slots.used).toBe(4);
	});

	it('forgets a request that waits when it is aborted, without taking a slot', async () => {
		const slots = new RequestSlots(limits(2));
		slots.reserve(2);
		const controller = new AbortController();
		const waiting = slots.acquire(controller.signal);
		controller.abort();
		await expect(waiting).rejects.toMatchObject({ name: 'AbortError' });
		expect(slots.waiting.length).toBe(0);
		await expect(slots.acquire(controller.signal)).rejects.toMatchObject({ name: 'AbortError' });
		slots.release();
		expect(slots.used).toBe(1);
	});

	it('never has a limit below the two requests of a node, and takes a lowered limit when slots are given back', async () => {
		const slots = new RequestSlots(limits(1));
		expect(slots.limit).toBe(2);
		expect(slots.free).toBe(2);
		slots.limits.openRequests = 6;
		slots.reserve(6);
		slots.limits.openRequests = 4;
		expect(slots.free).toBe(0);
		let granted = false;
		const waiting = slots.acquire().then(() => (granted = true));
		slots.release(); // 5 used, over the limit of 4
		slots.release(); // 4
		await sleep(1);
		expect(granted).toBe(false);
		slots.release(); // 3
		await waiting;
		expect(slots.used).toBe(4);
	});

	it('gives a request that holds a claim a slot to run, and the slot back however it ends', async () => {
		const slots = new RequestSlots(limits(2));
		const claim = new SlotClaim(slots, 1);
		expect(slots.used).toBe(1);
		const ok = claim.run(undefined, async () => {
			expect(slots.used).toBe(1);
			return 'bytes';
		});
		expect(slots.used).toBe(1); // reserved slot taken before the first await: still one in use
		expect(await ok).toBe('bytes');
		expect(slots.used).toBe(0);
		await expect(claim.run(undefined, async () => Promise.reject(new Error('down')))).rejects.toThrow('down');
		expect(slots.used).toBe(0);

		const more = new SlotClaim(slots, 2);
		more.drop();
		expect(slots.used).toBe(0);
		more.drop();
		expect(slots.used).toBe(0);
	});
});
