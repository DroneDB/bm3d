// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The fade between levels of detail: the Bayer matrix, the values of the nodes (several parents, several
// levels, nodes that come and go), the draw calls with and without a fade, and the call of onUpdate.

import { afterEach, describe, expect, it, vi } from 'vitest';

import { bayerIndex, bayerThreshold, FadeValues, parentTable } from '../src/fade.js';
import { Instance } from '../src/instance.js';
import { READY } from '../src/mesh.js';
import { fakeGl } from './support/fake-gl.js';
import { randomHierarchy, randomNumbers } from './support/hierarchy.js';
import { model } from './support/models.js';
import { startServer } from './support/server.js';

describe('the Bayer matrix', () => {
	// the 8 x 8 matrix as it is printed everywhere (rows are y, columns x)
	const printed = [
		[0, 32, 8, 40, 2, 34, 10, 42],
		[48, 16, 56, 24, 50, 18, 58, 26],
		[12, 44, 4, 36, 14, 46, 6, 38],
		[60, 28, 52, 20, 62, 30, 54, 22],
		[3, 35, 11, 43, 1, 33, 9, 41],
		[51, 19, 59, 27, 49, 17, 57, 25],
		[15, 47, 7, 39, 13, 45, 5, 37],
		[63, 31, 55, 23, 61, 29, 53, 21],
	];

	it('is the printed matrix', () => {
		for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++) expect(bayerIndex(x, y), `${x},${y}`).toBe(printed[y][x]);
	});

	it('repeats every 8 pixels and holds each of 0 to 63 once in a period', () => {
		const seen = new Set();
		for (let y = 0; y < 8; y++) {
			for (let x = 0; x < 8; x++) {
				seen.add(bayerIndex(x, y));
				expect(bayerIndex(x + 8, y + 16)).toBe(bayerIndex(x, y));
				expect(bayerIndex(x + 800, y + 8)).toBe(bayerIndex(x, y));
			}
		}
		expect(seen.size).toBe(64);
		expect(Math.min(...seen)).toBe(0);
		expect(Math.max(...seen)).toBe(63);
	});

	it('gives thresholds from 0 up to, and not including, 1', () => {
		expect(bayerThreshold(0, 0)).toBe(0);
		expect(bayerThreshold(7, 7)).toBe(21 / 64);
		const all = [];
		for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++) all.push(bayerThreshold(x, y));
		expect(Math.max(...all)).toBe(63 / 64);
		expect(Math.min(...all)).toBe(0);
	});

	it('shows a fraction of the pixels equal to the value, in a pattern that spreads them', () => {
		const shown = (value) => {
			let count = 0;
			for (let y = 0; y < 8; y++) for (let x = 0; x < 8; x++) if (bayerThreshold(x, y) < value) count++;
			return count;
		};
		expect(shown(0)).toBe(0);
		expect(shown(0.5)).toBe(32);
		expect(shown(1)).toBe(64);
		// at one half, the pixels of a row alternate
		expect([0, 1, 2, 3, 4, 5, 6, 7].map((x) => (bayerThreshold(x, 0) < 0.5 ? 1 : 0))).toEqual([1, 0, 1, 0, 1, 0, 1, 0]);
	});
});

/** The nodes of the test model: 0 -> 1, 2; 1 -> 3, 4; 2 -> 3 (node 3 has two parents). */
function dag() {
	return {
		nodeCount: 6,
		sink: 5,
		rootCount: 1,
		firstPatch: Uint32Array.from([0, 2, 4, 5, 6, 8]),
		patches: Uint32Array.from([1, 3, 0, 2, 6, 0, 3, 4, 0, 4, 8, 0, 3, 8, 0, 5, 12, 0, 5, 5, 0, 5, 12, 0]),
	};
}

describe('the parents of the nodes', () => {
	it('lists them from the patches', () => {
		const { nodeCount, firstPatch, patches, sink } = dag();
		const { first, list } = parentTable(nodeCount, firstPatch, patches, sink);
		const parentsOf = (n) => Array.from(list.subarray(first[n], first[n + 1])).sort();
		expect([0, 1, 2, 3, 4, 5].map(parentsOf)).toEqual([[], [0], [0], [1, 2], [1], []]);
	});
});

/** A mesh for FadeValues: the table of the parents, the roots, and the generation of each node. */
function fadeMesh(table = dag(), rootCount = 1) {
	const { nodeCount, firstPatch, patches, sink } = table;
	return { sink, rootCount, generation: new Uint32Array(nodeCount), parents: parentTable(nodeCount, firstPatch, patches, sink), nodeCount };
}

const select = (nodeCount, ...ids) => Uint8Array.from({ length: nodeCount }, (_, i) => (ids.includes(i) ? 1 : 0));

describe('the value of a node', () => {
	it('is 1 for the coarsest nodes, and rises from 0 to 1 in the fade time for the others', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		const selected = select(6, 0, 1, 2);
		expect(fade.update(mesh, selected, 1000, 300)).toBe(true);
		expect(Array.from(fade.values.subarray(0, 3))).toEqual([1, 0, 0]);
		fade.update(mesh, selected, 1150, 300);
		expect(Array.from(fade.values.subarray(0, 3))).toEqual([1, 0.5, 0.5]);
		expect(fade.update(mesh, selected, 1300, 300)).toBe(false);
		expect(Array.from(fade.values.subarray(0, 3))).toEqual([1, 1, 1]);
		fade.update(mesh, selected, 5000, 300);
		expect(Array.from(fade.values.subarray(0, 3))).toEqual([1, 1, 1]); // stays at 1
	});

	it('stays at 1 for a node that has reached it when the fade is made longer, and starts again when it is not selected', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		fade.update(mesh, select(6, 0, 1), 0, 100);
		fade.update(mesh, select(6, 0, 1), 100, 100);
		expect(fade.values[1]).toBe(1);
		expect(fade.update(mesh, select(6, 0, 1), 110, 1000)).toBe(false);
		expect(fade.values[1]).toBe(1);
		expect(fade.update(mesh, select(6, 0, 1, 3), 120, 1000)).toBe(true); // a new one has the new time
		fade.update(mesh, select(6, 0, 1, 3), 620, 1000);
		expect(fade.values[3]).toBe(0.5);
		fade.update(mesh, select(6, 0), 630, 1000);
		fade.update(mesh, select(6, 0, 1), 640, 1000);
		expect(fade.values[1]).toBe(0);
	});

	it('is the smallest of its own and those of its parents, over several levels', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		fade.update(mesh, select(6, 0), 0, 400);
		fade.update(mesh, select(6, 0, 1), 100, 400); // node 1 starts at 100
		fade.update(mesh, select(6, 0, 1, 3), 300, 400); // node 3 starts at 300: its own value is 0, node 1 has 0.5
		expect(fade.values[1]).toBe(0.5);
		expect(fade.values[3]).toBe(0);
		fade.update(mesh, select(6, 0, 1, 3), 700, 400); // node 1 is at 1, node 3 at 1
		expect(fade.values[1]).toBe(1);
		expect(fade.values[3]).toBe(1);
		// node 3 is older than its parent 1: it cannot show more than its parent
		const second = new FadeValues(6);
		second.update(mesh, select(6, 0, 3), 0, 400);
		second.update(mesh, select(6, 0, 1, 3), 300, 400); // node 1 has just arrived at 300, node 3 has 0.75 of its own
		expect(second.values[3]).toBe(0); // the smaller of 0.75 and the 0 of node 1
		second.update(mesh, select(6, 0, 1, 3), 400, 400);
		expect(second.values[1]).toBe(0.25);
		expect(second.values[3]).toBe(0.25);
	});

	it('is the smallest over all the parents of a node that has several', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		fade.update(mesh, select(6, 0, 1), 0, 1000);
		fade.update(mesh, select(6, 0, 1, 2), 500, 1000); // node 1: 0.5; node 2 starts
		fade.update(mesh, select(6, 0, 1, 2, 3), 600, 1000); // node 1: 0.6; node 2: 0.1; node 3 starts
		expect(fade.values[1]).toBeCloseTo(0.6, 12);
		expect(fade.values[2]).toBeCloseTo(0.1, 12);
		expect(fade.values[3]).toBe(0);
		fade.update(mesh, select(6, 0, 1, 2, 3), 1400, 1000); // node 1 is 1, node 2 is 0.9, node 3 has 0.8 of its own
		expect(fade.values[1]).toBe(1);
		expect(fade.values[2]).toBeCloseTo(0.9, 12);
		expect(fade.values[3]).toBeCloseTo(0.8, 12);
		fade.update(mesh, select(6, 0, 1, 2, 3), 1550, 1000); // node 2: 1, node 3: 0.95
		expect(fade.values[2]).toBe(1);
		expect(fade.values[3]).toBeCloseTo(0.95, 12);
	});

	it('does not count a parent that is not selected', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		fade.update(mesh, select(6, 0, 1, 3), 0, 100);
		// node 2, the other parent of node 3, is not selected, as when it is outside the view
		fade.update(mesh, select(6, 0, 1, 3), 50, 100);
		expect(fade.values[3]).toBe(0.5);
		expect(fade.values[1]).toBe(0.5);
	});

	it('starts again when the node is selected again, dropped and loaded again, and is not harmed by a clock that goes back', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		fade.update(mesh, select(6, 0, 1), 0, 100);
		fade.update(mesh, select(6, 0, 1), 100, 100);
		expect(fade.values[1]).toBe(1);

		fade.update(mesh, select(6, 0), 150, 100); // not selected
		fade.update(mesh, select(6, 0, 1), 160, 100);
		expect(fade.values[1]).toBe(0);
		fade.update(mesh, select(6, 0, 1), 210, 100);
		expect(fade.values[1]).toBe(0.5);

		mesh.generation[1]++; // dropped and loaded again between two frames
		fade.update(mesh, select(6, 0, 1), 260, 100);
		expect(fade.values[1]).toBe(0);

		fade.update(mesh, select(6, 0, 1), 10, 100); // the clock went back
		expect(fade.values[1]).toBe(0);
	});

	it('changes the generation of a node when the node is dropped', async () => {
		const { instance } = await openFading();
		const { mesh, context } = instance;
		expect(mesh.generation[1]).toBe(0);
		mesh.release(context, 1);
		expect(mesh.generation[1]).toBe(1);
		mesh.release(context, 1); // not there: nothing happens
		expect(mesh.generation[1]).toBe(1);
	});

	it('is 1 for every root, when there are several', () => {
		const table = { nodeCount: 4, sink: 3, rootCount: 2, firstPatch: Uint32Array.from([0, 1, 2, 2]), patches: Uint32Array.from([2, 2, 0, 2, 2, 0]) };
		const fade = new FadeValues(4);
		fade.update(fadeMesh(table, 2), select(4, 0, 1, 2), 0, 100);
		expect(Array.from(fade.values.subarray(0, 3))).toEqual([1, 1, 0]);
	});
});

describe('the pixels each node draws', () => {
	/** Whether the patch of `node` towards `child` (selected or not) draws at a pixel of threshold `threshold`. */
	const draws = (values, selected, node, child, threshold) => threshold < values[node] && (!selected[child] || threshold >= values[child]);

	/** A hierarchy with the selected nodes a cut closed upward: a node is selected only if all its parents are. */
	function randomCase(next) {
		const { table, parents, children } = randomHierarchy(next);
		const selected = new Uint8Array(table.nodeCount);
		selected[0] = 1;
		for (let n = 1; n < table.sink; n++) selected[n] = parents[n].every((p) => selected[p]) && next() < 0.7 ? 1 : 0;
		return { table, selected, children };
	}

	it('are exactly the pixels of the surface, each by one node, whatever the levels and the parents', () => {
		const next = randomNumbers(7);
		for (let trial = 0; trial < 200; trial++) {
			const { table, selected, children } = randomCase(next);
			const mesh = fadeMesh(table);
			const fade = new FadeValues(table.nodeCount);
			// the nodes were selected at different times, and the frame is somewhere in the fade
			const times = Array.from({ length: table.nodeCount }, (_, n) => (n === 0 ? 0 : Math.floor(next() * 300)));
			for (const now of [0, 90, 180, 299, 400]) {
				const visible = selected.map((s, n) => (s && times[n] <= now ? 1 : 0));
				fade.update(mesh, visible, now, 300);
				// every path from a root through selected nodes ends in one node whose child is not selected: the
				// patches along the path must draw each pixel once
				const walk = (path) => {
					const node = path[path.length - 1];
					const next = children[node].filter((c) => visible[c]);
					if (next.length < children[node].length || children[node].length === 0) {
						// the patch of this node towards a child that is not selected (or the sink): the path ends here
						for (const [x, y] of [[0, 0], [1, 0], [2, 0], [3, 1], [5, 2], [7, 7]]) {
							const t = bayerThreshold(x, y);
							const drawn = path.filter((n, i) => draws(fade.values, visible, n, i + 1 < path.length ? path[i + 1] : table.sink, t));
							expect(drawn.length, `trial ${trial} path ${path} pixel ${x},${y}`).toBe(1);
						}
					}
					for (const child of next) walk([...path, child]);
				};
				walk([0]);
			}
		}
	});

	it('have no gap and no overlap at every one of the 64 thresholds, for a chain that fades at once', () => {
		const mesh = fadeMesh();
		const fade = new FadeValues(6);
		const visible = select(6, 0, 1, 3);
		fade.update(mesh, select(6, 0, 1), 0, 640);
		for (const now of [10, 100, 200, 320, 500, 700]) {
			fade.update(mesh, visible, now, 640);
			for (let k = 0; k < 64; k++) {
				const t = k / 64;
				const drawn = [[0, 1], [1, 3], [3, 5]].filter(([node, child]) => draws(fade.values, visible, node, child, t));
				expect(drawn.length, `${now} ${k}`).toBe(1);
			}
		}
	});
});

const servers = [];
async function serve(bytes) {
	const server = await startServer((path) => (path === '/model.bm3d' ? { data: bytes } : null));
	servers.push(server);
	return `${server.url}/model.bm3d`;
}
afterEach(async () => {
	await Promise.all(servers.splice(0).map((server) => server.close()));
});

/** An instance of the test model without textures, all its nodes loaded, that draws on a recording context. */
async function openFading({ fade = 300, textures = false } = {}) {
	const gl = fakeGl();
	const instance = new Instance(gl);
	const loaded = new Promise((resolve, reject) => {
		instance.onLoad = resolve;
		instance.onError = reject;
	});
	instance.open(await serve(model({ textures })));
	await loaded;
	instance.mesh.status.fill(READY);
	instance.mesh.vbo.fill({});
	instance.mesh.ibo.fill({});
	instance.fade = fade;
	instance.fadeUniforms = { fade: 'fade', child: 'child' };
	instance.attributes = { position: 0, normal: -1, color: -1, uv: -1, map: 0 };
	instance.updateView([0, 0, 800, 800], new Float32Array(16).fill(0).map((_, i) => (i % 5 === 0 ? 1 : 0)), new Float32Array(16).fill(0).map((_, i) => (i % 5 === 0 ? 1 : 0)));
	instance.traversal = () => {}; // the test chooses the nodes
	return { gl, instance };
}

const callsOf = (gl, from = 0) => gl.calls.slice(from).filter((c) => c.name === 'drawElements' || c.name === 'uniform1f').map((c) => (c.name === 'drawElements' ? ['draw', c.args[1] / 3, c.args[3] / 6] : ['uniform', c.args[0], c.args[1]]));

/** Draws the nodes `ids` (at time `now`, for `camera`) and returns the draw and uniform calls. */
function drawn(instance, gl, ids, now, camera) {
	instance.selected = select(instance.mesh.nodeCount, ...ids);
	instance.clock = () => now;
	const before = gl.calls.length;
	instance.render(camera);
	return callsOf(gl, before);
}

describe('the draw calls', () => {
	// The patches of the test model, as (child, end of the patch in the triangle list):
	//   node 0: (1, 3) (2, 6)    node 1: (3, 4) (4, 8)    node 2: (3, 8)    node 3: (sink, 12)    node 4: (sink, 5) (sink, 12)
	// A draw call is ['draw', number of triangles, first triangle]
	const SETS = [
		[[0], [['draw', 6, 0]]],
		[[0, 1], [['draw', 3, 3], ['draw', 8, 0]]],
		[[0, 2], [['draw', 3, 0], ['draw', 8, 0]]],
		[[0, 1, 2], [['draw', 8, 0], ['draw', 8, 0]]],
		[[0, 1, 2, 3], [['draw', 4, 4], ['draw', 12, 0]]],
		[[3], [['draw', 12, 0]]],
		[[4], [['draw', 12, 0]]],
	];

	it('draw the triangles of the patches whose child is not selected, joined, as without a fade', async () => {
		const { gl, instance } = await openFading({ fade: 0 });
		for (const [ids, expected] of SETS) expect(drawn(instance, gl, ids, 0), String(ids)).toEqual(expected);
	});

	it('are the same, with no uniform set, when a fade is on and nothing fades', async () => {
		const { gl, instance } = await openFading();
		let time = 0;
		for (const [ids, expected] of SETS) {
			drawn(instance, gl, ids, time); // selected now, at the start of the fade
			time += 10000;
			expect(drawn(instance, gl, ids, time), String(ids)).toEqual(expected);
			expect(instance.fading).toBe(false);
			drawn(instance, gl, [0], time); // everything else is dropped
		}
	});

	it('draw nothing of a node that has just been selected, and its parents draw all it replaces', async () => {
		const { gl, instance } = await openFading();
		drawn(instance, gl, [0], 0);
		// at the frame where nodes 1 and 2 are selected, their value is 0: node 0 draws all its triangles
		expect(drawn(instance, gl, [0, 1, 2], 10)).toEqual([['draw', 6, 0]]);
		expect(instance.fading).toBe(true);
	});

	it('set the two values for each range, and put the neutral values back after the last one', async () => {
		const { gl, instance } = await openFading();
		drawn(instance, gl, [0, 1, 2], 0);
		const calls = drawn(instance, gl, [0, 1, 2], 150); // nodes 1 and 2 are at 0.5
		expect(calls).toEqual([
			// node 0: both patches go to nodes of value 0.5, joined into one range
			['uniform', 'fade', 1], ['uniform', 'child', 0.5], ['draw', 6, 0],
			// nodes 1 and 2: their own value, their children are not selected
			['uniform', 'fade', 0.5], ['uniform', 'child', 0], ['draw', 8, 0],
			['draw', 8, 0],
			// the program is left as three.js believes it is
			['uniform', 'fade', 1], ['uniform', 'child', 0],
		]);
		expect(instance.fading).toBe(true);
	});

	it('draw a patch whose child fades apart from the patches whose child is not selected', async () => {
		const { gl, instance } = await openFading();
		drawn(instance, gl, [0, 1], 0);
		drawn(instance, gl, [0, 1], 300); // node 1 is at 1
		// node 4 is selected at 450: its value is 0, so node 1 draws its patch to it whole, joined with the other one
		expect(drawn(instance, gl, [0, 1, 4], 450)).toEqual([['draw', 3, 3], ['draw', 8, 0]]);
		// node 4 is at 0.5
		expect(drawn(instance, gl, [0, 1, 4], 600)).toEqual([
			['draw', 3, 3], // node 0, its patch to node 2
			['draw', 4, 0], // node 1, its patch to node 3
			['uniform', 'fade', 1], ['uniform', 'child', 0.5], ['draw', 4, 4], // its patch to node 4: the pixels node 4 does not draw
			['uniform', 'fade', 0.5], ['uniform', 'child', 0], ['draw', 12, 0], // node 4 itself
			['uniform', 'fade', 1], ['uniform', 'child', 0],
		]);
	});

	it('bind the texture of a node once, however many ranges it draws', async () => {
		const { gl, instance } = await openFading({ textures: true });
		drawn(instance, gl, [0, 1, 2], 0);
		drawn(instance, gl, [0, 1, 2, 3], 300);
		gl.calls.length = 0;
		drawn(instance, gl, [0, 1, 2, 3], 450); // node 3 is at 0.5: node 1 draws two ranges
		expect(gl.calls.filter((c) => c.name === 'bindTexture').length).toBe(2); // nodes 1 and 2 share a texture, node 3 has another
		expect(gl.calls.filter((c) => c.name === 'drawElements').length).toBe(4);
	});

	it('draw a node that has two parents at the pixels of each parent that its node does not draw', async () => {
		const { gl, instance } = await openFading();
		drawn(instance, gl, [0, 1, 2], 0);
		// node 3 (the child of nodes 1 and 2) is selected at 300, when they are at 1: its value is 0, and nothing of it shows
		expect(drawn(instance, gl, [0, 1, 2, 3], 300)).toEqual([['draw', 8, 0], ['draw', 8, 0]]);
		// at 450 it is at 0.5: each parent draws the rest of what it shares with it
		expect(drawn(instance, gl, [0, 1, 2, 3], 450)).toEqual([
			['uniform', 'fade', 1], ['uniform', 'child', 0.5], ['draw', 4, 0], // node 1, its patch to node 3
			['uniform', 'fade', 1], ['uniform', 'child', 0], ['draw', 4, 4], // node 1, its patch to node 4
			['uniform', 'fade', 1], ['uniform', 'child', 0.5], ['draw', 8, 0], // node 2, its patch to node 3
			['uniform', 'fade', 0.5], ['uniform', 'child', 0], ['draw', 12, 0], // node 3
			['uniform', 'fade', 1], ['uniform', 'child', 0],
		]);
		// at 600 node 3 is at 1 and the patches of its parents to it are not drawn at all
		expect(drawn(instance, gl, [0, 1, 2, 3], 600)).toEqual([['draw', 4, 4], ['draw', 12, 0]]);
		expect(instance.fading).toBe(false);
	});

	it('draw as without a fade when the program has no uniforms for it', async () => {
		const { gl, instance } = await openFading();
		instance.fadeUniforms = null;
		drawn(instance, gl, [0, 1, 2], 0);
		const calls = drawn(instance, gl, [0, 1, 2], 100);
		expect(calls).toEqual([['draw', 8, 0], ['draw', 8, 0]]);
		expect(instance.fading).toBe(false);
	});

	it('keep the time of the nodes while the program has no uniforms, so that a program that gets them does not fade the whole model', async () => {
		const { gl, instance } = await openFading();
		instance.fadeUniforms = null;
		drawn(instance, gl, [0, 1, 2], 0);
		drawn(instance, gl, [0, 1, 2], 1000);
		instance.fadeUniforms = { fade: 'fade', child: 'child' };
		expect(drawn(instance, gl, [0, 1, 2], 1010)).toEqual([['draw', 8, 0], ['draw', 8, 0]]);
		expect(instance.fading).toBe(false);
	});

	it('put the neutral values back even when drawing fails', async () => {
		const { gl, instance } = await openFading();
		drawn(instance, gl, [0, 1, 2], 0);
		const draw = gl.drawElements;
		gl.drawElements = () => {
			throw new Error('lost context');
		};
		instance.selected = select(instance.mesh.nodeCount, 0, 1, 2);
		instance.clock = () => 150;
		const before = gl.calls.length;
		expect(() => instance.render()).toThrow('lost context');
		gl.drawElements = draw;
		expect(callsOf(gl, before).slice(-2)).toEqual([['uniform', 'fade', 1], ['uniform', 'child', 0]]);
	});
});

describe('onUpdate during a fade', () => {
	/** A scheduler that keeps what is asked of it, to run it when the test wants. */
	function manualFrames(instance) {
		const frames = [];
		instance.schedule = (callback) => frames.push(callback);
		return { frames, run: () => frames.splice(0).forEach((callback) => callback()) };
	}

	it('is called for each frame while the fade lasts, after the frame and not inside it', async () => {
		const { gl, instance } = await openFading();
		const { frames, run } = manualFrames(instance);
		let drawing = false;
		let calledInside = false;
		let updates = 0;
		instance.onUpdate = () => {
			if (drawing) calledInside = true;
			updates++;
		};
		const render = (ids, now) => {
			drawing = true;
			drawn(instance, gl, ids, now);
			drawing = false;
		};
		render([0, 1, 2], 0);
		expect(updates).toBe(0);
		expect(frames.length).toBe(1);
		run();
		expect(updates).toBe(1);
		render([0, 1, 2], 100);
		render([0, 1, 2], 110); // two frames before the callback runs: one call
		expect(frames.length).toBe(1);
		run();
		expect(updates).toBe(2);
		render([0, 1, 2], 300); // the fade is over
		expect(frames.length).toBe(0);
		expect(calledInside).toBe(false);
		expect(instance.fading).toBe(false);
	});

	it('does not recurse into a host that draws at once in onUpdate', async () => {
		const { gl, instance } = await openFading();
		const { frames, run } = manualFrames(instance);
		let depth = 0;
		let deepest = 0;
		let now = 0;
		instance.selected = select(instance.mesh.nodeCount, 0, 1, 2, 3);
		instance.onUpdate = () => {
			// the host of the README: draw again when told to
			depth++;
			deepest = Math.max(deepest, depth);
			now += 16;
			instance.clock = () => now;
			instance.render();
			depth--;
		};
		instance.clock = () => now;
		instance.render();
		let rounds = 0;
		while (frames.length && rounds++ < 100) run();
		expect(deepest).toBe(1);
		expect(now).toBeGreaterThanOrEqual(300);
		expect(now).toBeLessThan(400);
		expect(instance.fading).toBe(false);
		expect(gl.calls.length).toBeGreaterThan(0);
	});

	it('is not called after the instance is closed, nor without a fade, nor for a program that cannot show it', async () => {
		const closed = await openFading();
		const first = manualFrames(closed.instance);
		let updates = 0;
		closed.instance.onUpdate = () => updates++;
		drawn(closed.instance, closed.gl, [0, 1, 2], 0);
		expect(first.frames.length).toBe(1);
		closed.instance.close();
		first.run();
		expect(updates).toBe(0);

		const plain = await openFading({ fade: 0 });
		const second = manualFrames(plain.instance);
		plain.instance.onUpdate = () => updates++;
		drawn(plain.instance, plain.gl, [0, 1, 2], 0);
		drawn(plain.instance, plain.gl, [0, 1, 2], 10);
		expect(second.frames.length).toBe(0);

		const shader = await openFading();
		shader.instance.fadeUniforms = null;
		const third = manualFrames(shader.instance);
		shader.instance.onUpdate = () => updates++;
		drawn(shader.instance, shader.gl, [0, 1, 2], 0);
		drawn(shader.instance, shader.gl, [0, 1, 2], 10);
		expect(third.frames.length).toBe(0);

		const silent = await openFading();
		const fourth = manualFrames(silent.instance);
		drawn(silent.instance, silent.gl, [0, 1, 2], 0);
		expect(fourth.frames.length).toBe(0); // no onUpdate to call
		expect(updates).toBe(0);
	});

	it('waits for the next frame with requestAnimationFrame, or a timer where the page has none', async () => {
		vi.useFakeTimers();
		try {
			const { instance } = await openFading();
			let called = 0;
			instance.schedule(() => called++);
			expect(called).toBe(0);
			vi.advanceTimersByTime(16);
			expect(called).toBe(1);

			let frame;
			globalThis.requestAnimationFrame = (callback) => (frame = callback);
			instance.schedule(() => called++);
			vi.advanceTimersByTime(100);
			expect(called).toBe(1);
			frame();
			expect(called).toBe(2);
		} finally {
			delete globalThis.requestAnimationFrame;
			vi.useRealTimers();
		}
	});
});

describe('the fade of several views of one model', () => {
	it('is kept for each view: a node is selected at its own time in each', async () => {
		const one = await openFading();
		const two = new Instance(one.gl);
		const loaded = new Promise((resolve, reject) => {
			two.onLoad = resolve;
			two.onError = reject;
		});
		two.open(one.instance.mesh.url); // the same model on the same context: the view shares the nodes
		await loaded;
		expect(two.mesh).toBe(one.instance.mesh);
		two.fade = 300;
		two.fadeUniforms = { fade: 'fade', child: 'child' };
		two.attributes = one.instance.attributes;
		two.updateView([0, 0, 800, 800], one.instance.projectionMatrix, one.instance.modelView);
		two.traversal = () => {};

		drawn(one.instance, one.gl, [0, 1, 2], 0);
		drawn(two, one.gl, [0], 0);
		drawn(one.instance, one.gl, [0, 1, 2], 150);
		const calls = drawn(two, one.gl, [0, 1, 2], 150); // nodes 1 and 2 are new in this view
		expect(calls).toEqual([['draw', 6, 0]]);
		expect(one.instance.fadeValues[1]).toBe(0.5);
		expect(two.fadeValues[1]).toBe(0);
	});
});

describe('the fade of one object that several cameras draw', () => {
	const main = { name: 'main' };
	const inset = { name: 'inset' };
	/** A frame of `camera` that draws the nodes `ids`: the values of the nodes it selects. */
	function frame(instance, gl, camera, ids, now) {
		drawn(instance, gl, ids, now, camera);
		return ids.map((id) => instance.fadeValues[id]);
	}

	it('ends in each view, though each frame of one drops the nodes of the other', async () => {
		const { gl, instance } = await openFading();
		for (const now of [0, 100, 200]) {
			expect(frame(instance, gl, main, [0, 1], now)).toEqual([1, now / 300]);
			expect(frame(instance, gl, inset, [0, 2], now)).toEqual([1, now / 300]);
			expect(instance.fading).toBe(true);
		}
		expect(frame(instance, gl, main, [0, 1], 300)).toEqual([1, 1]);
		expect(instance.fading).toBe(true); // the inset has not drawn the end of its own
		expect(frame(instance, gl, inset, [0, 2], 300)).toEqual([1, 1]);
		expect(instance.fading).toBe(false);
		expect(frame(instance, gl, main, [0, 1], 316)).toEqual([1, 1]);
		expect(frame(instance, gl, inset, [0, 2], 316)).toEqual([1, 1]);
		expect(instance.fading).toBe(false);
	});

	it('is in progress while one view fades, and onUpdate is called for it', async () => {
		const { gl, instance } = await openFading();
		const frames = [];
		let updates = 0;
		instance.schedule = (callback) => frames.push(callback);
		instance.onUpdate = () => updates++;
		const tick = () => frames.splice(0).forEach((callback) => callback());
		frame(instance, gl, main, [0, 1], 0);
		frame(instance, gl, inset, [0], 0);
		expect(instance.fading).toBe(true); // the last frame, of the inset, shows no fade
		tick();
		expect(updates).toBe(1);
		frame(instance, gl, main, [0, 1], 300);
		frame(instance, gl, inset, [0], 300);
		tick();
		expect(updates).toBe(1);
		expect(instance.fading).toBe(false);
	});

	it('does not go on for a camera that does not draw any more', async () => {
		const { gl, instance } = await openFading();
		instance.schedule = () => {};
		frame(instance, gl, inset, [0, 2], 0);
		for (let now = 0; now <= 1300; now += 100) {
			frame(instance, gl, main, [0], now);
			expect(instance.fading).toBe(true);
		}
		frame(instance, gl, main, [0], 1400);
		expect(instance.fading).toBe(false);
		expect(instance.fadeViews.unfinished.size).toBe(0);
		// it comes back: the fade is over
		expect(frame(instance, gl, inset, [0, 2], 1500)).toEqual([1, 1]);

		// and when nothing is drawn at all, as when the object is hidden
		frame(instance, gl, main, [0, 1], 2000);
		expect(instance.fading).toBe(true);
		instance.clock = () => 4000;
		expect(instance.fading).toBe(false);
	});

	it('is one fade for a host that makes a camera for each frame', async () => {
		const { gl, instance } = await openFading();
		expect(frame(instance, gl, {}, [0, 1], 0)).toEqual([1, 0]);
		expect(frame(instance, gl, {}, [0, 1], 150)).toEqual([1, 0.5]);
		expect(frame(instance, gl, {}, [0, 1, 3], 300)).toEqual([1, 1, 0]);
		expect(frame(instance, gl, {}, [0, 1, 3], 600)).toEqual([1, 1, 1]);
		instance.clock = () => 2000;
		expect(instance.fading).toBe(false);
	});

	it('ends, and all nodes are drawn, for a host that makes a camera for each frame and draws an inset after it', async () => {
		const { gl, instance } = await openFading();
		instance.schedule = () => {};
		let now = 0;
		for (let i = 0; i < 100; i++, now += 16) {
			frame(instance, gl, {}, [0, 1, 3], now);
			frame(instance, gl, inset, [0, 2], now);
		}
		expect(frame(instance, gl, {}, [0, 1, 3], now)).toEqual([1, 1, 1]);
		expect(frame(instance, gl, inset, [0, 2], now)).toEqual([1, 1]);
		expect(drawn(instance, gl, [0, 1, 3], now, {})).toEqual([['draw', 3, 3], ['draw', 4, 4], ['draw', 12, 0]]);
		instance.clock = () => now + 2000;
		expect(instance.fading).toBe(false);
		expect(instance.fadeViews.unfinished.size).toBeLessThan(120);
		frame(instance, gl, inset, [0, 2], now + 2000);
		expect(instance.fadeViews.unfinished.size).toBe(0);
	});

	it('ends, and all nodes are drawn, for a host that moves one camera between two renders in each frame', async () => {
		for (const step of [16, 1000]) { // also when a frame takes longer than the fade
			const { gl, instance } = await openFading();
			instance.schedule = () => {};
			let now = 0;
			for (let i = 0; i < 100; i++, now += step) {
				frame(instance, gl, main, [0, 1, 3], now);
				frame(instance, gl, main, [0, 2], now);
			}
			for (let i = 0; i < 5; i++, now += step) {
				expect(frame(instance, gl, main, [0, 1, 3], now)).toEqual([1, 1, 1]);
				expect(instance.fading).toBe(false);
				expect(frame(instance, gl, main, [0, 2], now)).toEqual([1, 1]);
				expect(instance.fading).toBe(false);
			}
			// when the host draws as it should, the nodes fade again
			for (const later of [0, 300]) frame(instance, gl, main, [0, 1, 3], now + later);
			frame(instance, gl, main, [0], now + 400);
			expect(frame(instance, gl, main, [0, 1, 3], now + 410)).toEqual([1, 0, 0]);
		}
	});

	it('does not depend on the last pass of a camera: a pass whose program cannot show it does not end it', async () => {
		const { gl, instance } = await openFading();
		const uniforms = instance.fadeUniforms;
		const plainPass = (now) => {
			instance.fadeUniforms = null;
			const calls = drawn(instance, gl, [0, 1, 2], now, main);
			instance.fadeUniforms = uniforms;
			return calls;
		};
		drawn(instance, gl, [0, 1, 2], 0, main);
		expect(plainPass(0)).toEqual([['draw', 8, 0], ['draw', 8, 0]]);
		expect(instance.fading).toBe(true);
		expect(frame(instance, gl, main, [0, 1, 2], 150)).toEqual([1, 0.5, 0.5]);
		plainPass(150);
		expect(instance.fading).toBe(true);
		plainPass(300); // before the one that shows it
		expect(instance.fading).toBe(false);
		expect(frame(instance, gl, main, [0, 1, 2], 300)).toEqual([1, 1, 1]);
	});
});

describe('a fade that is turned on at run time', () => {
	it('is for the nodes that are drawn later: those that were drawn stay whole, in each view', async () => {
		const { gl, instance } = await openFading({ fade: 0 });
		const [main, inset] = [{}, {}];
		drawn(instance, gl, [0, 1], 0, main);
		drawn(instance, gl, [0, 2], 0, inset);
		expect(instance.fading).toBe(false);
		instance.fade = 300;
		expect(instance.fading).toBe(false);
		// the same calls as without a fade
		expect(drawn(instance, gl, [0, 1], 10, main)).toEqual([['draw', 3, 3], ['draw', 8, 0]]);
		expect(drawn(instance, gl, [0, 2], 10, inset)).toEqual([['draw', 3, 0], ['draw', 8, 0]]);
		expect(instance.fading).toBe(false);
		// a node that the view has not drawn fades in
		drawn(instance, gl, [0, 1, 3], 100, main);
		expect(Array.from(instance.fadeValues.subarray(0, 4))).toEqual([1, 1, 0, 0]);
		expect(instance.fading).toBe(true);
		drawn(instance, gl, [0, 1, 3], 250, main);
		expect(instance.fadeValues[3]).toBe(0.5);

		// off and on again, in the middle of that fade: node 3 was drawn whole meanwhile
		instance.fade = 0;
		expect(instance.fading).toBe(false);
		drawn(instance, gl, [0, 1, 3], 260, main);
		instance.fade = 300;
		drawn(instance, gl, [0, 1, 3], 270, main);
		expect(instance.fadeValues[3]).toBe(1);
		expect(instance.fading).toBe(false);
		// one that left and comes back fades in as ever
		drawn(instance, gl, [0], 280, main);
		drawn(instance, gl, [0, 1], 290, main);
		expect(instance.fadeValues[1]).toBe(0);
	});

	it('before the first frame fades in what is drawn after it, but the coarsest nodes', async () => {
		const { gl, instance } = await openFading({ fade: 0 });
		instance.fade = 300;
		drawn(instance, gl, [0, 1], 5);
		expect(Array.from(instance.fadeValues.subarray(0, 2))).toEqual([1, 0]);
	});

	it('fades in a node that was dropped and loaded again since', async () => {
		const { gl, instance } = await openFading({ fade: 0 });
		drawn(instance, gl, [0, 1], 0);
		instance.fade = 300;
		drawn(instance, gl, [0, 1], 10);
		expect(instance.fadeValues[1]).toBe(1);
		instance.mesh.generation[1]++;
		drawn(instance, gl, [0, 1], 20);
		expect(instance.fadeValues[1]).toBe(0);
	});
});
