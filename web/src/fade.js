// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The fade between levels of detail. A node that replaces patches of its parents does not pop in: it
// appears over `fade` milliseconds, pixel by pixel (screen-door transparency, so that no blending and no
// sorting is needed and the depth buffer stays right). Each selected node has a value from 0 to 1: the
// smallest of the time since it was selected divided by `fade` and the values of its selected parents; the
// coarsest nodes have the value 1. Each pixel has a threshold of at least 0 and less than 1, from the
// 8 x 8 Bayer matrix. A patch is drawn at a pixel only if the threshold is less than the value of its node
// and, when the child of the patch is selected, not less than the value of the child. The values never
// grow from parent to child, so the thresholds below the value of a child are drawn by the child, those
// from there to the value of its parent by the parent, and so on up to a node of value 1: every pixel of a
// surface is drawn by exactly one node, whatever the number of levels that fade together.
//
// This file holds the arithmetic and the state of the views of a model; the shader code that applies the
// thresholds is in fade-material.js and the drawing in instance.js.

export const BAYER_SIZE = 8;

const NOT_SELECTED = Infinity; // for the time a node was selected
const ALWAYS = -Infinity;
// A view whose frames stop in the middle of a fade (its camera is not used any more, the object is hidden) counts as
// fading until this long (ms) after the fade would have been over
const ABANDONED_AFTER = 1000;
// A node that started to appear more often than this and never ended is drawn as without a fade: something
// (several views drawn as if they were one, see FadeViews) starts it again in each frame
const MAX_STARTS = 30;

/**
 * The 8 x 8 Bayer matrix at pixel (`x`, `y`), the integers 0 .. 63, from the recursive definition
 * M(2n) = 4 M(n) + M(2), M(2) = [[0, 2], [3, 1]] (the shader computes the same, see fade-material.js).
 */
export function bayerIndex(x, y) {
	const two = (a, b) => 2 * (a ^ b) + b;
	return 16 * two(x & 1, y & 1) + 4 * two((x >> 1) & 1, (y >> 1) & 1) + two((x >> 2) & 1, (y >> 2) & 1);
}

/** The threshold of a pixel: its matrix value divided by 64, so at least 0 and less than 1. */
export function bayerThreshold(x, y) {
	return bayerIndex(x, y) / (BAYER_SIZE * BAYER_SIZE);
}

/**
 * The parents of each node, as `{ first, list }`: the parents of node n are `list[first[n]]` ..
 * `list[first[n + 1] - 1]`, from the table of patches (child, end, texture), `firstPatch` and the sink.
 */
export function parentTable(nodeCount, firstPatch, patches, sink) {
	const first = new Uint32Array(nodeCount + 1);
	for (let n = 0; n < nodeCount - 1; n++) {
		for (let p = firstPatch[n]; p < firstPatch[n + 1]; p++) if (patches[p * 3] !== sink) first[patches[p * 3] + 1]++;
	}
	for (let n = 0; n < nodeCount; n++) first[n + 1] += first[n];
	const list = new Uint32Array(first[nodeCount]);
	const next = first.slice(0, nodeCount);
	for (let n = 0; n < nodeCount - 1; n++) {
		for (let p = firstPatch[n]; p < firstPatch[n + 1]; p++) if (patches[p * 3] !== sink) list[next[patches[p * 3]]++] = n;
	}
	return { first, list };
}

/**
 * The values of the nodes of one view of a model, and when each was selected. A node that stops being
 * selected, or is dropped and loaded again (its `generation` changes), starts again when it is selected.
 */
export class FadeValues {
	/** `starts` counts, for each node, how often it started to appear since it last ended: the views of an object share it. */
	constructor(nodeCount, starts = new Uint8ClampedArray(nodeCount)) {
		this.nodeCount = nodeCount;
		this.starts = starts;
		this.values = new Float64Array(nodeCount);
		this.since = new Float64Array(nodeCount).fill(NOT_SELECTED); // the time the node was selected
		this.generation = new Uint32Array(nodeCount);
		this.until = 0; // when the fade found by the last update is over
	}

	/** Takes the nodes `selected` for nodes that have been there always: they do not fade in. */
	startWith(mesh, selected) {
		for (let n = 0; n < mesh.sink; n++) if (selected[n]) this.since[n] = ALWAYS;
		this.generation.set(mesh.generation);
	}

	/** Takes over from `other` when each node was selected. */
	startAs(other) {
		this.since.set(other.since);
		this.generation.set(other.generation);
	}

	/**
	 * Computes the value of each selected node at time `now` (ms) for a fade of `fade` ms. `mesh` gives the
	 * number of real nodes (`sink`), the roots (`rootCount`), `generation` and the table of the parents.
	 * Returns whether a value is below 1, that is whether the fade is still going on. A parent comes
	 * before its children in the file (section 11 of the format), so one pass finds every value.
	 */
	update(mesh, selected, now, fade) {
		const { values, since, generation, starts } = this;
		const { first, list } = mesh.parents;
		let fading = false;
		this.until = -Infinity;
		for (let n = 0; n < mesh.sink; n++) {
			if (!selected[n]) {
				since[n] = NOT_SELECTED;
				continue;
			}
			if (since[n] === NOT_SELECTED || generation[n] !== mesh.generation[n]) {
				since[n] = now;
				generation[n] = mesh.generation[n];
				starts[n]++;
			}
			if (now - since[n] >= fade && since[n] !== ALWAYS) {
				// It stays whole until it is not selected, also when the fade is made longer
				since[n] = ALWAYS;
				starts[n] = 0;
			}
			const whole = n < mesh.rootCount || starts[n] > MAX_STARTS;
			let value = whole ? 1 : Math.min(1, Math.max(0, (now - since[n]) / fade));
			// A parent that is not selected draws nothing: the nodes above it draw its patches, whole
			for (let k = first[n]; k < first[n + 1]; k++) {
				const parent = list[k];
				if (selected[parent] && values[parent] < value) value = values[parent];
			}
			values[n] = value;
			if (value < 1) {
				fading = true;
				this.until = Math.max(this.until, since[n] + fade);
			}
		}
		return fading;
	}
}

/**
 * The fades of the views of one object: each camera that draws it (an inset, the two halves of a split view, the eyes of
 * a headset, which three.js draws with a camera each) selects nodes of its own, so each has its own values. A view is
 * its camera object. A camera that draws the object for the first time starts from what the last one drew, so a host
 * with one view that makes a new camera for each frame has one fade. With several views that are not told from each other (new
 * cameras for each frame beside others, or one camera that is moved between two renders) each starts the nodes of the
 * others again in each frame: such nodes are drawn without a fade after MAX_STARTS.
 */
export class FadeViews {
	constructor() {
		this.views = new WeakMap(); // camera -> { values, selected, shown, end }
		this.latest = null; // the view of the last frame
		this.starts = null; // see FadeValues
		// The ends ({ until }, the time) of the views whose last frame shows a fade that is not over: not the views, so
		// that a camera that is gone does not keep its values
		this.unfinished = new Set();
	}

	/**
	 * The values of the nodes for a frame of `camera` at time `now` (see FadeValues.update), or null without a fade
	 * (`fade` 0). The nodes that the view drew when there was no fade start with the value 1 when it is turned on.
	 * `shown` says whether the program of the frame draws with the values: a fade that no program
	 * of the view shows (a camera may draw several passes) is not a fade that goes on.
	 */
	update(camera, mesh, selected, now, fade, shown) {
		const view = this.views.get(camera) || { values: null, selected: null, shown: false, end: { until: 0 } };
		this.views.set(camera, view);
		for (const end of this.unfinished) if (isAbandoned(end, now)) this.unfinished.delete(end);
		const previous = view.values || view.selected ? view : this.latest;
		this.latest = view;
		if (!(fade > 0)) {
			view.values = null;
			view.selected = selected;
			this.unfinished.delete(view.end);
			return null;
		}
		if (!view.values) {
			if (!this.starts) this.starts = new Uint8ClampedArray(mesh.nodeCount);
			const values = new FadeValues(mesh.nodeCount, this.starts);
			if (previous && previous.values) values.startAs(previous.values);
			else if (previous) values.startWith(mesh, previous.selected);
			view.values = values;
			view.selected = null;
		}
		const going = view.values.update(mesh, selected, now, fade);
		view.shown = going && (view.shown || shown);
		view.end.until = view.values.until;
		if (view.shown) this.unfinished.add(view.end);
		else this.unfinished.delete(view.end);
		return view.values.values;
	}

	/** Whether a view shows a fade that is not over, at time `now`. */
	isFading(now) {
		for (const end of this.unfinished) if (!isAbandoned(end, now)) return true;
		return false;
	}
}

function isAbandoned(end, now) {
	return now > end.until + ABANDONED_AFTER;
}
