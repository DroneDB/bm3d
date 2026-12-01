// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// What the traversal selects (drawn) and what it lists (to be loaded), over hierarchies and states drawn at
// random: the selection is that of viewer 1.3.0, which is written again here, and the candidates are not
// limited by where the selection stops.

import { beforeEach, describe, expect, it } from 'vitest';

import { GlContext } from '../src/context.js';
import { Instance } from '../src/instance.js';
import { ABSENT, LOADING, READY } from '../src/mesh.js';
import { PriorityQueue } from '../src/priority-queue.js';
import { fakeGl } from './support/fake-gl.js';
import { randomHierarchy, randomNumbers } from './support/hierarchy.js';

/** A mesh, as far as the traversal uses one, over the patches of a hierarchy. */
function meshOf({ nodeCount, sink, rootCount, firstPatch, patches }, next) {
	const mesh = {
		nodeCount,
		sink,
		rootCount,
		firstPatch,
		patches,
		status: new Uint8Array(nodeCount),
		unavailable: new Uint8Array(nodeCount),
		isAvailable: (id) => !mesh.unavailable[id],
		errors: new Float32Array(nodeCount),
		frames: new Uint32Array(nodeCount),
		vertexCounts: Uint32Array.from({ length: nodeCount }, () => 100 + Math.floor(next() * 900)),
		geometricError: new Float32Array(nodeCount),
		spheres: new Float32Array(nodeCount * 5),
	};
	return mesh;
}

/**
 * An instance on `mesh` whose node n has the error `errors[n]` in pixels and adds to the drawing if `inView[n]`
 * (its expanded sphere is in the frustum; by default every node).
 */
function instanceOf(mesh, errors, inView = null) {
	const instance = new Instance(fakeGl());
	instance.context = new GlContext(instance.gl);
	instance.mesh = mesh;
	instance.nodeError = (n) => errors[n];
	// (the traversal asks for the sphere of a node: its first number is made the number of the node)
	for (let n = 0; n < mesh.nodeCount; n++) mesh.spheres[n * 5] = n;
	instance.isVisible = (n) => !inView || inView[n] === 1;
	return instance;
}

/** The selection of viewer 1.3.0: as it was in its traversal, without the listing of the nodes. */
function selection130(instance, errors, inView = null) {
	const { mesh, drawBudget } = instance;
	const { currentError } = instance.context;
	const n = mesh.nodeCount;
	const selected = new Uint8Array(n);
	const visited = new Uint8Array(n);
	const blockedNodes = new Uint8Array(n);
	const queue = new PriorityQueue(n);
	let drawSize = 0;
	let nblocked = 0;
	const insert = (node) => {
		visited[node] = 1;
		if (node > 0 && errors[node] < currentError) return;
		queue.push(node, errors[node]);
	};
	const expand = (node) => {
		if (drawSize > drawBudget) return false;
		if (mesh.status[node] !== READY) return false;
		if (!inView || inView[node]) drawSize += mesh.vertexCounts[node] * 0.8;
		return true;
	};
	for (let i = 0; i < mesh.rootCount; i++) insert(i);
	while (queue.size && nblocked < 3) {
		const node = queue.pop();
		const expanded = expand(node); // (a blocked node counts for the budget too)
		const blocked = blockedNodes[node] || !expanded;
		if (blocked) nblocked++;
		else selected[node] = 1;
		for (let i = mesh.firstPatch[node]; i < mesh.firstPatch[node + 1]; ++i) {
			const child = mesh.patches[i * 3];
			if (child === mesh.sink) break;
			if (blocked) blockedNodes[child] = 1;
			if (!visited[child]) insert(child);
		}
	}
	return { selected, nblocked, drawSize, queued: queue.size, currentError };
}

/** Whether viewer 1.3.0 traverses again when the view did not change, after a traversal with the result `last`. */
function traversesAgain130(instance, last) {
	if (last.currentError !== instance.context.currentError) return true;
	if (last.selected.some((selected, n) => selected && instance.mesh.status[n] === ABSENT)) return true;
	return last.queued > 0 || last.nblocked > 0;
}

/**
 * What culling does to a state: the error of a node whose tight sphere is out of the frustum is 1000 times smaller, so a
 * node may be taken before one of its parents; the expanded sphere, which holds the tight one, may be in it or not.
 */
function cull(errors, next) {
	const share = next();
	const inView = new Uint8Array(errors.length).fill(1);
	for (let n = 0; n < errors.length; n++) {
		if (next() >= share) continue;
		errors[n] /= 1000;
		inView[n] = next() < 0.5 ? 1 : 0;
	}
	return inView;
}

/** A hierarchy with a random state of its nodes: errors that never grow from parent to child, some above the target error. */
function randomState(next) {
	const { table, parents } = randomHierarchy(next, { levels: 6, width: 8 });
	const mesh = meshOf(table, next);
	const errors = new Float32Array(table.nodeCount);
	const ready = next();
	const loading = next() * (1 - ready);
	for (let n = 0; n < table.sink; n++) {
		errors[n] = parents[n].length ? Math.min(...parents[n].map((p) => errors[p])) * (0.3 + 0.7 * next()) : 100;
		const draw = next();
		mesh.status[n] = draw < ready ? READY : draw < ready + loading ? LOADING : ABSENT;
		mesh.unavailable[n] = mesh.status[n] === ABSENT && next() < 0.1 ? 1 : 0;
	}
	return { mesh, errors, parents };
}

describe('the selection', () => {
	it('is that of viewer 1.3.0 for any hierarchy, state of the nodes and drawing budget', () => {
		const next = randomNumbers(11);
		let stopped = 0;
		for (let trial = 0; trial < 3000; trial++) {
			const { mesh, errors } = randomState(next);
			const instance = instanceOf(mesh, errors);
			if (next() < 0.4) instance.drawBudget = next() * 8000;
			const expected = selection130(instance, errors);
			instance.traversal();
			expect(Array.from(instance.selected), `trial ${trial}`).toEqual(Array.from(expected.selected));
			expect(instance.nblocked).toBe(expected.nblocked);
			expect(instance.drawSize).toBe(expected.drawSize);
			if (expected.nblocked === 3) stopped++;
		}
		expect(stopped).toBeGreaterThan(500); // the states where it stops early are among them
	});

	it('is that of viewer 1.3.0 when nodes are out of the frustum', () => {
		const next = randomNumbers(31);
		let before = 0;
		for (let trial = 0; trial < 3000; trial++) {
			const { mesh, errors, parents } = randomState(next);
			const inView = cull(errors, next);
			const instance = instanceOf(mesh, errors, inView);
			if (next() < 0.5) instance.context.currentError = 0.01; // (so that a node out of the frustum may be wanted)
			if (next() < 0.4) instance.drawBudget = next() * 8000;
			const expected = selection130(instance, errors, inView);
			instance.traversal();
			expect(Array.from(instance.selected), `trial ${trial}`).toEqual(Array.from(expected.selected));
			expect(instance.nblocked).toBe(expected.nblocked);
			expect(instance.drawSize).toBe(expected.drawSize);
			if (parents.some((list, n) => list.some((parent) => expected.selected[n] && errors[parent] < errors[n]))) before++;
		}
		expect(before).toBeGreaterThan(100); // the states where a node comes before one of its parents are among them
	});

	it('is made again for a view that did not change exactly when viewer 1.3.0 makes it again', () => {
		const next = randomNumbers(41);
		const seen = { again: 0, not: 0 };
		for (let trial = 0; trial < 500; trial++) {
			const { mesh, errors } = randomState(next);
			const inView = cull(errors, next);
			const instance = instanceOf(mesh, errors, inView);
			instance.sameResolution = true;
			if (next() < 0.3) instance.drawBudget = next() * 8000;
			let expected = selection130(instance, errors, inView);
			instance.traversal();
			for (let frame = 0; frame < 12; frame++) {
				const draw = next();
				for (let n = 0; n < mesh.sink; n++) {
					if (draw < 0.4) mesh.status[n] = READY;
					else if (draw < 0.7 && next() < 0.2) mesh.status[n] = [ABSENT, LOADING, READY][Math.floor(next() * 3)];
				}
				if (next() < 0.1) instance.context.currentError = 0.01 + 10 * next();
				const again = traversesAgain130(instance, expected);
				if (again) expected = selection130(instance, errors, inView);
				const last = instance.selected;
				instance.traversal();
				expect(instance.selected !== last, `trial ${trial} frame ${frame}`).toBe(again);
				expect(Array.from(instance.selected)).toEqual(Array.from(expected.selected));
				seen[again ? 'again' : 'not']++;
			}
		}
		expect(seen.again).toBeGreaterThan(500);
		expect(seen.not).toBeGreaterThan(500);
	});

	it('is made again when the view did not change only while a node is waited for', () => {
		const next = randomNumbers(5);
		const { mesh, errors } = randomState(next);
		const instance = instanceOf(mesh, errors);
		mesh.unavailable.fill(0);
		mesh.status.fill(ABSENT);
		instance.sameResolution = true;
		instance.traversal();
		let last = instance.selected;
		const traversedAgain = () => {
			instance.traversal();
			const again = instance.selected !== last;
			last = instance.selected;
			return again;
		};
		expect(traversedAgain()).toBe(true);
		mesh.status.fill(LOADING);
		expect(traversedAgain()).toBe(true);
		mesh.status.fill(READY);
		expect(traversedAgain()).toBe(true); // the nodes that arrived
		expect(traversedAgain()).toBe(false);
		expect(traversedAgain()).toBe(false);
		mesh.status[0] = ABSENT; // dropped
		expect(traversedAgain()).toBe(true);
	});
});

describe('the nodes that are listed to be loaded', () => {
	let wide;
	beforeEach(() => {
		// 20 roots with one child each
		const patches = [];
		const firstPatch = [];
		for (let n = 0; n < 40; n++) {
			firstPatch.push(patches.length / 3);
			patches.push(n < 20 ? n + 20 : 40, 1, 0);
		}
		firstPatch.push(40, 40);
		wide = meshOf({ nodeCount: 41, sink: 40, rootCount: 20, firstPatch: Uint32Array.from(firstPatch), patches: Uint32Array.from(patches) }, () => 0);
	});
	const listed = (instance) => {
		instance.context.candidates = [];
		instance.traversal();
		return instance.context.candidates.map((c) => c.id);
	};
	const errorsOf = (roots, children) => Float32Array.from({ length: 41 }, (_, n) => (n < 20 ? roots : children) - (n % 20) / 100);

	it('are as many as one update of the cache takes, the largest error first', () => {
		const instance = instanceOf(wide, errorsOf(50, 10));
		expect(listed(instance)).toEqual([0, 1, 2, 3, 4, 5]);
		instance.context.limits.nodesPerUpdate = 2;
		expect(listed(instance)).toEqual([0, 1]);
	});

	it('do not depend on how many are being loaded', () => {
		const instance = instanceOf(wide, errorsOf(50, 10));
		for (let loading = 0; loading < 14; loading++) {
			wide.status.fill(ABSENT).fill(LOADING, 0, loading);
			expect(listed(instance)).toEqual([0, 1, 2, 3, 4, 5].map((i) => i + loading));
		}
	});

	it('are the coarser nodes before the finer ones that have smaller errors, and these only when there is room', () => {
		const instance = instanceOf(wide, errorsOf(50, 10));
		wide.status.fill(LOADING, 0, 17);
		expect(listed(instance)).toEqual([17, 18, 19, 20, 21, 22]);
	});

	it('have errors that never grow, and their parents are there, being loaded or listed before them, for any state', () => {
		const next = randomNumbers(23);
		for (let trial = 0; trial < 1000; trial++) {
			const { mesh, errors, parents } = randomState(next);
			const instance = instanceOf(mesh, errors);
			instance.traversal();
			const { candidates } = instance.context;
			expect(candidates.length).toBeLessThanOrEqual(6);
			candidates.forEach(({ id, error }, i) => {
				expect(mesh.status[id]).toBe(ABSENT);
				expect(mesh.unavailable[id]).toBe(0);
				if (i > 0) expect(error).toBeLessThanOrEqual(candidates[i - 1].error);
				for (const parent of parents[id]) {
					expect(mesh.unavailable[parent]).toBe(0);
					if (mesh.status[parent] === ABSENT) expect(candidates.slice(0, i).map((c) => c.id), `trial ${trial} node ${id}`).toContain(parent);
				}
			});
		}
	});

	it('do not include what is below a node that cannot be loaded', () => {
		const instance = instanceOf(wide, errorsOf(50, 10));
		wide.status.fill(READY, 0, 20);
		wide.status[3] = ABSENT;
		wide.unavailable[3] = 1;
		expect(listed(instance)).toEqual([20, 21, 22, 24, 25, 26]);
	});

	it('are not beyond what the drawing can hold', () => {
		// each node adds 80 vertices: the drawing is full after the one that passes 300
		const instance = instanceOf(wide, errorsOf(50, 10));
		instance.drawBudget = 300;
		expect(listed(instance)).toEqual([0, 1, 2, 3]);
		wide.status.fill(READY, 0, 4); // it is full: no more than the three nodes at which the selection stops
		expect(listed(instance)).toEqual([4, 5, 6]);
		wide.status.fill(LOADING, 4, 7);
		expect(listed(instance)).toEqual([]);
	});

	it('stop being asked for when the view is still and the cache is full', () => {
		const next = randomNumbers(53);
		let full = 0;
		for (let trial = 0; trial < 300; trial++) {
			const { mesh, errors } = randomState(next);
			const inView = trial % 2 ? cull(errors, next) : null;
			const instance = instanceOf(mesh, errors, inView);
			const { context } = instance;
			if (trial % 2) context.currentError = 0.01;
			const sizes = Array.from({ length: mesh.sink }, () => 50 + Math.floor(next() * 100));
			const total = sizes.reduce((sum, size) => sum + size, 0);
			mesh.status.fill(ABSENT);
			context.meshes = [mesh];
			context.maxCacheSize = total * (0.2 + 0.6 * next());
			if (next() < 0.3) instance.drawBudget = next() * 8000;
			let requests = 0;
			mesh.requestCount = () => 1;
			mesh.request = (c, id) => {
				requests++;
				mesh.status[id] = LOADING;
				c.cacheSize += sizes[id];
				c.slots.reserve(1);
			};
			mesh.release = (c, id) => {
				mesh.status[id] = ABSENT;
				c.cacheSize -= sizes[id];
			};
			for (let frame = 1; frame <= 300; frame++) {
				context.frame = frame;
				instance.traversal();
				context.updateCache();
				if (frame === 200) requests = 0; // all that the view needs, and the cache can hold, is there by now
				for (let n = 0; n < mesh.sink; n++) {
					if (mesh.status[n] !== LOADING || next() < 0.5) continue; // some arrive
					mesh.status[n] = READY;
					context.slots.release();
				}
			}
			expect(requests, `trial ${trial}`).toBe(0);
			expect(mesh.status.includes(LOADING)).toBe(false);
			if (context.cacheSize > context.maxCacheSize) full++;
		}
		expect(full).toBeGreaterThan(100);
	});

	it('are none when every node that is wanted is there', () => {
		const instance = instanceOf(wide, errorsOf(50, 1)); // the children are below the target error
		wide.status.fill(READY, 0, 20);
		expect(listed(instance)).toEqual([]);
		expect(instance.nblocked).toBe(0);
	});
});
