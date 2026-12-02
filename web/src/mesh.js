// SPDX-License-Identifier: MIT
//
// Derived from html/js/nexus.js of Nexus (https://github.com/cnr-isti-vclab/nexus, commit
// d805432), modified by Digipa for bm3d-viewer.
// Nexus: Copyright (c) 2012-2020, Visual Computing Lab, ISTI - CNR. All rights reserved.
// MIT licence; the licence text is in the LICENSE file of this package.

// A model on one WebGL context: its index (the tables of the file), and for each node whether it
// is on the GPU, being loaded, or absent. The traversal (instance.js) says which nodes it wants;
// the cache rule (context.js) chooses; this class loads and drops them.

import { SlotClaim } from './context.js';
import { Bm3dError, checkTexture, ErrorCode, textureHasAlpha } from './format.js';
import { getDecoder } from './decoder-client.js';
import { parentTable } from './fade.js';
import { decodeImage, uploadNode, uploadTexture } from './gl-upload.js';
import { openModelFile } from './model-file.js';
import { readParts } from './source.js';

export const ABSENT = 0;
export const READY = 1;
export const LOADING = 2;

const MAX_RETRIES = 2; // a request that fails is made again this many times before the node is given up
const RETRY_AFTER = 10000; // ms before a node whose requests kept failing is asked for again
// The GPU size of a texture is not known before it is decoded. The cache budget counts this many
// times the size of its file.
const TEXTURE_SIZE_FACTOR = 10;

const alignTo8 = (n) => Math.ceil(n / 8) * 8;

export class Bm3dMesh {
	/** `options`: decoderPath, cache, fetch, requestInit (see Bm3dObject), onError(error, nodeId). */
	constructor(url, options = {}) {
		this.url = url;
		this.options = options;
		this.isReady = false;
		this.users = 0; // the instances that show it
		this.ready = this.open();
	}

	async open() {
		const { source, index } = await openModelFile(this.url, this.options);
		this.source = source;
		this.index = index;

		const { nodes } = index;
		const n = index.nodeCount;
		this.nodeCount = n;
		this.sink = index.sink;
		this.rootCount = index.rootCount;
		this.sphere = index.sphere;
		this.hasNormals = index.hasNormals;
		this.hasColors = index.hasColors;
		this.hasUvs = index.hasUvs;
		this.vertexCounts = nodes.vertexCount;
		this.faceCounts = nodes.faceCount;
		this.geometricError = nodes.error;
		this.spheres = nodes.spheres; // per node: centre x, y, z, radius of the saturated sphere, tight radius
		this.firstPatch = nodes.firstPatch;
		this.patches = index.patches; // per patch: child node, end in the triangle list, texture

		// The estimate of the memory of a node, for the cache budget
		const vertexSize = 12 + (this.hasNormals ? 6 : 0) + (this.hasColors ? 4 : 0) + (this.hasUvs ? 8 : 0);
		const faceSize = 6;
		this.nsize = new Float32Array(n);
		for (let i = 0; i < n - 1; i++) {
			this.nsize[i] = vertexSize * this.vertexCounts[i] + faceSize * this.faceCounts[i];
			if (this.hasUvs) this.nsize[i] += TEXTURE_SIZE_FACTOR * index.textures.length[this.textureOf(i)];
		}

		this.parentLists = null;
		this.status = new Uint8Array(n);
		this.generation = new Uint32Array(n); // changes each time the node is dropped, so that a view can tell a node that came back
		this.frames = new Uint32Array(n); // the frame in which the view last wanted the node
		this.errors = new Float32Array(n); // the largest error the view found in the node
		this.failedUntil = new Float64Array(n); // not asked for before this time (ms), Infinity for good
		this.loads = new Array(n).fill(null);
		this.vbo = new Array(n).fill(null);
		this.ibo = new Array(n).fill(null);
		this.texids = new Array(index.textureCount).fill(null);
		this.texref = new Uint32Array(index.textureCount); // nodes that hold each texture
		this.textureLoads = new Map();
		this.root = null; // positions and triangles of node 0, for ray casting
		this.hasCutout = false; // a texture that has arrived has an alpha: the texels it cuts out are not drawn

		this.isReady = true;
	}

	/** The parents of each node (see parentTable), found when a view first needs them. */
	get parents() {
		if (!this.parentLists) this.parentLists = parentTable(this.nodeCount, this.firstPatch, this.patches, this.sink);
		return this.parentLists;
	}

	/** The texture of a node: all its patches name the same one. */
	textureOf(id) {
		return this.patches[this.firstPatch[id] * 3 + 2];
	}

	get decoder() {
		return getDecoder(this.options.decoderPath);
	}

	/**
	 * Whether no other node of the model may be started now: nothing of it can be drawn yet and a node of it is on
	 * its way. That node is the first the cache rule started, the candidate with the largest error, normally a root:
	 * it has all the bandwidth until it is there (see MAX_OPEN_REQUESTS). One root is enough, since the view draws
	 * each selected node whatever happens to the others. A node is READY when its geometry and its texture are on the
	 * GPU, which is what the traversal asks before it selects a node. A node that fails and is given up, or is
	 * dropped (the last view of the model was closed), is no longer LOADING, so the next one can start; one whose
	 * request is made again (see partFailed) still holds the others back, as it holds its children.
	 */
	get waitsForFirstNode() {
		return !this.hasReadyNode && this.status.includes(LOADING);
	}

	/** Whether a node of the model is READY: a view has something to draw. */
	get hasReadyNode() {
		return this.status.includes(READY);
	}

	/** False for a node that failed and is not to be asked for yet. */
	isAvailable(id) {
		return this.failedUntil[id] <= performance.now();
	}

	/** Starts loading node `id` for `context`; `instance.onUpdate` is called when it is there. */
	request(context, id, instance) {
		const load = { controller: new AbortController(), waiting: 0, failed: new Set(), instance, claim: new SlotClaim(context.slots, this.requestCount(id)) };
		this.loads[id] = load;
		this.status[id] = LOADING;
		context.pending++;
		context.cacheSize += this.nsize[id];

		// The geometry first: when the texture follows the payload in the file, its request is the one that
		// fetches both, and the texture part finds it under way
		if (this.hasUvs) this.texref[this.textureOf(id)]++;
		this.start(context, id, load, () => this.startGeometry(context, id, load));
		if (this.hasUvs) this.start(context, id, load, () => this.startTexture(context, id, load));
	}

	/**
	 * One part of a node (its geometry, its texture): run `task`, again if it failed. A task returns
	 * `{ request, done }`: `done` is the promise of the part, and `request` an object that stands for the request
	 * the part is read with, the same one for the two parts of a node that one request reads.
	 */
	start(context, id, load, task) {
		load.waiting++;
		const attempt = () => {
			const { request, done } = task();
			done.then(
				() => this.partDone(context, id, load),
				(error) => this.partFailed(context, id, load, request, error, attempt),
			);
		};
		attempt();
	}

	partDone(context, id, load) {
		if (this.loads[id] !== load) return; // the node was dropped meanwhile
		if (--load.waiting > 0) return;
		const first = !this.hasReadyNode;
		this.loads[id] = null;
		this.status[id] = READY;
		context.pending--;
		if (load.instance.onUpdate) load.instance.onUpdate();
		// The first node lets the others of the model start: the views that listed them meanwhile list them again
		if (first) context.wakeRefused();
		context.updateCache();
	}

	partFailed(context, id, load, request, error, again) {
		if (this.loads[id] !== load) return;
		const dataError = error instanceof Bm3dError && (error.code === ErrorCode.CORRUPT_NODE || error.code === ErrorCode.CORRUPT_TEXTURE);
		// The two parts of a node that one request reads fail with it: that is one failure. A request is told
		// from another by itself, not by its error: each of them may fail with the same object
		if (!dataError && (load.failed.has(request) || load.failed.size < MAX_RETRIES)) {
			load.failed.add(request);
			again();
			return;
		}
		// Corrupt bytes stay corrupt; for a failing network the node is tried again later
		this.release(context, id);
		this.failedUntil[id] = dataError ? Infinity : performance.now() + RETRY_AFTER;
		this.reportError(error, id);
	}

	reportError(error, id) {
		if (this.options.onError) this.options.onError(error, id);
		else console.error(`bm3d: node ${id} of ${this.url}:`, error);
	}

	/** The geometry part of node `id` (see start). */
	startGeometry(context, id, load) {
		const { request, bytes } = this.readPayload(context, id, load.claim, load.controller.signal);
		return { request, done: this.loadGeometry(context, id, load, bytes) };
	}

	/** The texture part of node `id` (see start). */
	startTexture(context, id, load) {
		const tex = this.textureOf(id);
		if (this.texids[tex]) return { request: {}, done: Promise.resolve() };
		const request = this.textureLoads.get(tex) || this.startTextureLoad(context, tex, load.claim);
		return { request, done: request.promise };
	}

	async loadGeometry(context, id, load, bytesPromise) {
		const bytes = await bytesPromise;
		if (this.loads[id] !== load) return;
		const model = await this.decoder.decode(bytes, {
			vertexCount: this.vertexCounts[id],
			faceCount: this.faceCounts[id],
			normal: this.hasNormals,
			color: this.hasColors,
			uv: this.hasUvs,
		});
		if (this.loads[id] !== load) return;
		const { vbo, ibo } = uploadNode(context.gl, model);
		this.vbo[id] = vbo;
		this.ibo[id] = ibo;
		if (id === 0) this.root = { positions: model.position, indices: model.index };
	}

	/** The range of the file that holds the payload of node `id`. */
	payloadRange(id) {
		const start = this.index.nodes.payloadOffset[id];
		return [start, start + this.index.nodes.payloadLength[id]];
	}

	/** The range of the file that holds texture `tex`. */
	textureRange(tex) {
		const start = this.index.textures.offset[tex];
		return [start, start + this.index.textures.length[tex]];
	}

	/** Whether texture `tex` is on the GPU or on its way there. */
	hasTexture(tex) {
		return Boolean(this.texids[tex] || this.textureLoads.has(tex));
	}

	/** Whether the texture of node `id` starts where the padding after the payload of the node ends. */
	followsPayload(id) {
		return this.textureRange(this.textureOf(id))[0] === alignTo8(this.payloadRange(id)[1]);
	}

	/**
	 * Whether the payload of node `id` and its texture are read with one request: the texture follows the
	 * payload (files of bm3d 1.4.0 and later; an older file has all the textures after all the payloads, and
	 * a texture that several nodes use follows only the first), and nothing is loading or has loaded it, so
	 * that the request is not for bytes that are already here.
	 */
	canReadWithTexture(id) {
		return this.hasUvs && !this.hasTexture(this.textureOf(id)) && this.followsPayload(id);
	}

	/** How many range requests node `id` makes if it is requested now: one, or two when its texture has a request of its own. */
	requestCount(id) {
		return this.hasUvs && !this.hasTexture(this.textureOf(id)) && !this.followsPayload(id) ? 2 : 1;
	}

	/**
	 * The bytes of the payload of node `id` as `{ request, bytes }` (`bytes` is a promise): from the request that
	 * also reads its texture, or from one of their own. Every request holds one of the slots of `claim` (see
	 * RequestSlots) while it is open.
	 */
	readPayload(context, id, claim, signal) {
		if (this.canReadWithTexture(id)) {
			const request = this.startTextureLoad(context, this.textureOf(id), claim, id);
			return { request, bytes: request.payload };
		}
		const [start, end] = this.payloadRange(id);
		return { request: {}, bytes: claim.run(signal, () => this.source.read(start, end, { signal })) };
	}

	/**
	 * Starts loading texture `tex`: `{ controller, promise, payload }`, kept in textureLoads until it
	 * ends, so that the nodes that share the texture wait for one request. Given the node `id` whose payload comes just before it (canReadWithTexture), one request reads
	 * both and `payload` resolves to the bytes of the payload. The request belongs to the texture: it is
	 * stopped when no node wants the texture any more (see release), not when the node that started it goes.
	 */
	startTextureLoad(context, tex, claim, id = -1) {
		const load = { controller: new AbortController(), promise: null, payload: null };
		const { signal } = load.controller;
		const [start, end] = this.textureRange(tex);
		// A request that fails ends the load before anything that waits for it is told, so that the part that
		// tries again finds no load under way
		const forget = () => {
			if (this.textureLoads.get(tex) === load) this.textureLoads.delete(tex);
		};
		const failing = (read) =>
			read.catch((error) => {
				forget();
				throw error;
			});
		let bytes;
		if (id < 0) {
			bytes = failing(claim.run(signal, () => this.source.read(start, end, { signal })));
		} else {
			const payload = this.payloadRange(id);
			const both = failing(claim.run(signal, () => readParts(this.source, payload[0], end, [payload, [start, end]], { signal })));
			load.payload = both.then(([first]) => first);
			bytes = both.then(([, second]) => second);
		}
		load.promise = this.loadTexture(context, tex, bytes, signal).finally(forget);
		load.promise.catch(() => {}); // the parts that wait for it report its failure
		this.textureLoads.set(tex, load);
		return load;
	}

	/**
	 * Puts texture `tex` on the GPU. When `signal` is aborted no node waits for it any more (see release): it stops
	 * there, also between the end of the request and the upload. The texture may have been asked for again
	 * since, by another load that uploads it.
	 */
	async loadTexture(context, tex, bytesPromise, signal) {
		const bytes = new Uint8Array(await bytesPromise);
		if (signal.aborted) return;
		checkTexture(bytes, tex);
		let image;
		try {
			image = await decodeImage(bytes);
		} catch (cause) {
			throw new Bm3dError(ErrorCode.CORRUPT_TEXTURE, `texture ${tex} could not be decoded by the browser`, { cause });
		}
		if (signal.aborted) return;
		if (textureHasAlpha(bytes)) this.hasCutout = true;
		this.texids[tex] = uploadTexture(context.gl, image);
	}

	/** Drops node `id`: stops its requests and frees what it holds on the GPU. */
	release(context, id) {
		if (this.status[id] === ABSENT) return;
		const gl = context.gl;
		const load = this.loads[id];
		if (load) {
			load.controller.abort();
			load.claim.drop();
			this.loads[id] = null;
			context.pending--;
		}
		this.status[id] = ABSENT;
		// The last node on its way of a model with nothing to draw (given up, or dropped) lets the others start: the
		// views that waited for it are told. Its requests gave their slots back before, and those views may have
		// listed their nodes again since and been held back once more: nothing else would tell them
		if (load && !this.waitsForFirstNode && !this.hasReadyNode) context.wakeRefused();
		this.generation[id]++;
		context.cacheSize -= this.nsize[id];
		gl.deleteBuffer(this.vbo[id]);
		gl.deleteBuffer(this.ibo[id]);
		this.vbo[id] = this.ibo[id] = null;

		if (!this.hasUvs) return;
		const tex = this.textureOf(id);
		if (--this.texref[tex] > 0) return;
		const loading = this.textureLoads.get(tex);
		if (loading) {
			// No node waits for the texture: its load is of no use. A node that asks for it later starts another
			loading.controller.abort();
			this.textureLoads.delete(tex);
		}
		if (this.texids[tex]) {
			gl.deleteTexture(this.texids[tex]);
			this.texids[tex] = null;
		}
	}

	/** Drops every node. */
	flush(context) {
		for (let i = 0; i < this.nodeCount; i++) this.release(context, i);
	}
}
