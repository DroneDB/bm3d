// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// Hierarchies of nodes drawn at random, for the tests of what holds for any model.

/** A deterministic pseudo-random generator of numbers from 0 to 1, so that a failure can be reproduced. */
export const randomNumbers = (seed) => () => (seed = (seed * 1664525 + 1013904223) % 4294967296) / 4294967296;

/**
 * A hierarchy of levels, each node with one or two parents of the level above, as the DAG of a model is: the table of its
 * patches (nodeCount, sink, rootCount, firstPatch, patches), and the parents and the children of each node.
 * A level has from 2 to `width` + 1 nodes, the first one has one.
 */
export function randomHierarchy(next, { levels: levelCount = 5, width: widest = 4 } = {}) {
	const levels = [[0]];
	const parents = [[]];
	let count = 1;
	for (let level = 1; level < levelCount; level++) {
		const here = [];
		const width = 2 + Math.floor(next() * widest);
		for (let i = 0; i < width; i++) {
			const above = levels[level - 1];
			const chosen = new Set([above[Math.floor(next() * above.length)]]);
			if (next() < 0.5) chosen.add(above[Math.floor(next() * above.length)]);
			parents[count] = [...chosen];
			here.push(count++);
		}
		levels.push(here);
	}
	// the patch table, from the parents
	const children = Array.from({ length: count }, () => []);
	parents.forEach((list, child) => list.forEach((parent) => children[parent].push(child)));
	const firstPatch = [0];
	const patches = [];
	children.forEach((list) => {
		if (list.length === 0) patches.push(count, 1, 0); // the sink
		list.forEach((child) => patches.push(child, 1, 0));
		firstPatch.push(patches.length / 3);
	});
	firstPatch.push(patches.length / 3);
	const table = { nodeCount: count + 1, sink: count, rootCount: 1, firstPatch: Uint32Array.from(firstPatch), patches: Uint32Array.from(patches) };
	return { table, parents, children };
}
