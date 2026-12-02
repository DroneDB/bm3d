// SPDX-License-Identifier: MIT
//
// Derived from html/js/nexus.js of Nexus (https://github.com/cnr-isti-vclab/nexus, commit
// d805432), modified by Digipa for bm3d-viewer.
// Nexus: Copyright (c) 2012-2020, Visual Computing Lab, ISTI - CNR. All rights reserved.
// MIT licence; the licence text is in the LICENSE file of this package.

// What the meshes drawn on one WebGL context share: the budget of memory for nodes, the range
// requests that are open, the error the view accepts, and the rule that decides which nodes to load
// next and which to drop to make room. Nodes of different contexts are never shared.

const TARGET_ERROR = 2.0; // in pixels: the error does not go lower than this if the view reaches it
const MAX_CACHE_SIZE = 512 * (1 << 20); // bytes of nodes kept (an estimate: see Bm3dMesh)

// The limits on requests, in one place. A browser keeps at most 6 connections open to a host over
// HTTP/1.1, and the requests for nodes are not the only ones the page makes, so the number of range
// requests for nodes that are open at the same time stays at most 6 (a node asks for one request,
// or two when its texture is not next to its payload in the file). Nodes are not limited: as many
// are started as the free requests allow, at most NODES_PER_UPDATE in one update of the cache, which
// is also how many the traversal lists. Until a model has a node it can draw, its first node (its root,
// the one with the largest error) goes alone, while the other models of the context load as usual: on a
// link that the requests share, the root would share its bandwidth with the five nodes started with it,
// and the first view of the model would come later by the time they take (see Bm3dMesh.waitsForFirstNode).
// Once the root is there the limits apply at once. An application does not change them; a test that
// measures them does, through `limits` of the context (`object.geometry.instance.context.limits`).
export const MAX_OPEN_REQUESTS = 6;
export const NODES_PER_UPDATE = 6;

function aborted(signal) {
	return signal.reason || new DOMException('The request was aborted', 'AbortError');
}

/**
 * The range requests for nodes that are open on one context. `used` counts those that are open and
 * those that a node reserved when it started; a request that cannot get a slot waits for one.
 * `limits.openRequests` is read each time, so that a change applies at once; it is never below 2,
 * the requests of one node, which would otherwise never fit.
 */
export class RequestSlots {
	constructor(limits) {
		this.limits = limits;
		this.used = 0;
		this.waiting = [];
		this.onFree = () => {}; // called when slots were given back and some are free
	}

	get limit() {
		return Math.max(2, this.limits.openRequests);
	}

	get free() {
		return Math.max(0, this.limit - this.used);
	}

	/** Takes `count` slots now, for a node that was checked to fit (`free`). */
	reserve(count) {
		this.used += count;
	}

	/** Takes one slot: at once when there is one and nobody waits before, else when one is given back. */
	acquire(signal) {
		if (signal && signal.aborted) return Promise.reject(aborted(signal));
		if (!this.waiting.length && this.used < this.limit) {
			this.used++;
			return Promise.resolve();
		}
		return new Promise((resolve, reject) => {
			const waiter = { resolve, signal };
			if (signal) {
				waiter.stop = () => {
					this.waiting.splice(this.waiting.indexOf(waiter), 1);
					reject(aborted(signal));
				};
				signal.addEventListener('abort', waiter.stop, { once: true });
			}
			this.waiting.push(waiter);
		});
	}

	/** Gives `count` slots back (default one) and lets the requests that wait have them, the first to wait first. */
	release(count = 1) {
		if (count === 0) return;
		this.used -= count;
		while (this.waiting.length && this.used < this.limit) {
			const waiter = this.waiting.shift();
			if (waiter.stop) waiter.signal.removeEventListener('abort', waiter.stop);
			this.used++;
			waiter.resolve();
		}
		if (this.free > 0) this.onFree();
	}
}

/**
 * The slots one node asked for when it started. Its first requests use the ones it reserved; a request that
 * is made again (the retry of a failure) takes another one, and waits for it.
 */
export class SlotClaim {
	constructor(slots, reserved) {
		this.slots = slots;
		this.reserved = reserved;
		slots.reserve(reserved);
	}

	/**
	 * Runs `read`, which starts a request (or asks the cache), holding a slot until it ends, however it ends.
	 * The slot is taken before the first await, so that a node that is dropped right after it started is
	 * already counted.
	 */
	async run(signal, read) {
		if (this.reserved > 0) this.reserved--;
		else await this.slots.acquire(signal);
		try {
			return await read();
		} finally {
			this.slots.release();
		}
	}

	/** Gives back what the node reserved and did not use (it was dropped before its requests started). */
	drop() {
		this.slots.release(this.reserved);
		this.reserved = 0;
	}
}

export class GlContext {
	constructor(gl) {
		this.gl = gl;
		this.meshes = [];
		this.frame = 0; // the number of the frame being drawn, set by the host
		this.cacheSize = 0;
		this.candidates = [];
		this.pending = 0; // the nodes being loaded
		this.limits = { openRequests: MAX_OPEN_REQUESTS, nodesPerUpdate: NODES_PER_UPDATE };
		this.slots = new RequestSlots(this.limits);
		this.slots.onFree = () => this.wakeRefused();
		this.refused = new Set(); // the instances with a candidate that did not fit in the free slots
		this.waking = false;
		this.maxCacheSize = MAX_CACHE_SIZE;
		this.targetError = TARGET_ERROR;
		this.currentError = TARGET_ERROR;
		this.rendered = 0;
		this.realError = 0;
	}

	/**
	 * Called after a frame, and whenever a node arrives: loads the candidates the traversal listed (the
	 * nodes it wants and does not have), the one with the largest error first, dropping the nodes with the
	 * smallest error to stay within the budget. A node is started when the requests it needs fit in the free
	 * slots (see RequestSlots); one that does not fit waits, and no node with a smaller error goes before it.
	 * A model that waits for its first node starts nothing else (see MAX_OPEN_REQUESTS); the nodes of the other
	 * models are started past it. The views whose nodes wait for slots, or for the first node, are told when some
	 * are free (see wakeRefused).
	 */
	updateCache() {
		const candidates = this.candidates.sort((a, b) => b.error - a.error);
		this.candidates = [];
		let started = 0;
		for (const [i, candidate] of candidates.entries()) {
			const { mesh, id } = candidate;
			if (started === this.limits.nodesPerUpdate) return;
			if (mesh.status[id] !== 0) continue; // listed twice, or loaded since
			if (mesh.waitsForFirstNode) {
				this.refused.add(candidate.instance);
				continue;
			}
			if (!this.makeRoom(candidate)) return;
			if (this.slots.free < mesh.requestCount(id)) {
				for (const { instance } of candidates.slice(i)) this.refused.add(instance);
				return;
			}
			mesh.request(this, id, candidate.instance);
			started++;
		}
	}

	/**
	 * Tells the instances whose candidates waited for slots that some are free (onUpdate), so that a host that draws
	 * when it is told to draws, and the candidates are listed again. A request that ends without a node arriving
	 * (its node was dropped, or failed) frees a slot that nothing else would tell them of. They are told after
	 * the code that gave the slot back has run: it may be in the middle of dropping the nodes of a model, and the host may
	 * draw at once.
	 */
	wakeRefused() {
		if (this.waking || this.refused.size === 0) return;
		this.waking = true;
		queueMicrotask(() => {
			this.waking = false;
			for (const instance of [...this.refused]) {
				// not one that was closed meanwhile
				if (this.refused.delete(instance) && instance.onUpdate) instance.onUpdate();
			}
		});
	}

	/**
	 * Drops the nodes with the smallest error until the budget has room for `candidate`. False when there is
	 * nothing to drop, or only nodes the current frame needs more than the candidate.
	 */
	makeRoom(candidate) {
		while (this.cacheSize > this.maxCacheSize) {
			let worst = null;
			for (const mesh of this.meshes) {
				for (let i = 0; i < mesh.nodeCount; i++) {
					if (mesh.status[i] === 1 && (!worst || mesh.errors[i] < worst.error)) worst = { error: mesh.errors[i], frame: mesh.frames[i], mesh, id: i };
				}
			}
			if (!worst || (worst.error >= candidate.error && worst.frame === candidate.frame)) return false;
			worst.mesh.release(this, worst.id);
		}
		return true;
	}
}

const contexts = new WeakMap();

/** The state shared by everything drawn on `gl`. */
export function getContext(gl) {
	if (!gl.isTexture) throw new TypeError('bm3d: not a WebGL rendering context');
	let context = contexts.get(gl);
	if (!context) {
		context = new GlContext(gl);
		contexts.set(gl, context);
	}
	return context;
}

export const getTargetError = (gl) => getContext(gl).targetError;
export const getMaxCacheSize = (gl) => getContext(gl).maxCacheSize;

export function setTargetError(gl, error) {
	const context = getContext(gl);
	context.targetError = error;
	context.currentError = error;
}

export function setMaxCacheSize(gl, bytes) {
	getContext(gl).maxCacheSize = bytes;
}
