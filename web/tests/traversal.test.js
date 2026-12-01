// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// What the traversal selects (drawn) and what it lists (to be loaded), over hierarchies and states drawn at
// random: the selection is that of viewer 1.3.0, which is written again here, and the candidates are not
// limited by where the selection stops.

import { beforeEach, describe, expect, it } from 'vitest';

import { getContext } from '../src/context.js';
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

/** An instance on `mesh` that sees everything; the error of a node in pixels is `errors[node]`. */
function instanceOf(mesh, errors) {
	const instance = new Instance(fakeGl());
	instance.context = getContext(instance.gl);
	instance.mesh = mesh;
	instance.nodeError = (n) => errors[n];
	instance.isVisible = () => true;
	return instance;
}

/** The selection of viewer 1.3.0: as it was in its traversal, without the listing of the nodes. */
function selection130(instance, errors) {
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
		drawSize += mesh.vertexCounts[node] * 0.8;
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
	return { selected, nblocked, drawSize };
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

	it('are none when every node that is wanted is there', () => {
		const instance = instanceOf(wide, errorsOf(50, 1)); // the children are below the target error
		wide.status.fill(READY, 0, 20);
		expect(listed(instance)).toEqual([]);
		expect(instance.nblocked).toBe(0);
	});
});
