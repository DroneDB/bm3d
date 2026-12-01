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
import { ABSENT, READY } from '../src/mesh.js';
import { fakeWebp } from './support/models.js';
import { setupMesh, stubDecoder, useMeshSetup } from './support/mesh-setup.js';
import { buildBm3d, LAYOUT } from './support/writer.js';

useMeshSetup();

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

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
		expect(context.pending).toBe(6);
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
		const instance = { updates: 0, onUpdate() { this.updates++; } };
		network.down = true;
		for (const ids of [[0, 1, 2, 3, 4, 5], [6]]) {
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
