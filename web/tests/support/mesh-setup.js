// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// A mesh of a test model on a server, as far as the requests of its nodes are concerned: the decoder
// and the browser's image decoder are stubs (the payloads of the test models are not corto streams),
// the WebGL context records what it is told.

import { afterAll, afterEach, beforeAll } from 'vitest';

import { getContext } from '../../src/context.js';
import { Bm3dMesh, READY } from '../../src/mesh.js';
import { fakeGl } from './fake-gl.js';
import { model } from './models.js';
import { startServer } from './server.js';
import { LAYOUT } from './writer.js';

const servers = [];

/** Call once at the top of a test file: the stand-in for the browser's Image, and the servers closed after each test. */
export function useMeshSetup() {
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
	afterEach(async () => {
		await Promise.all(servers.splice(0).map((server) => server.close()));
	});
}

/** A decoder that answers every node with an empty model and keeps the bytes it was given. */
export function stubDecoder({ fail = () => null } = {}) {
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
export async function setupMesh({ layout = LAYOUT.INTERLEAVED, decoder = stubDecoder(), fetch, cache, bytes = model({ layout }), mesh: tweak, server: running, serverOptions } = {}) {
	const server = running || (await startServer((path) => (path === '/model.bm3d' ? { data: bytes } : null), serverOptions));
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

export const rangeOf = (from, to) => `bytes=${from}-${to - 1}`;

/** The range of the payload of node `id` and the range that holds it and its texture. */
export function spans(mesh, id) {
	const [from, to] = mesh.payloadRange(id);
	const [, textureEnd] = mesh.textureRange(mesh.textureOf(id));
	return { payload: rangeOf(from, to), both: rangeOf(from, textureEnd), texture: rangeOf(...mesh.textureRange(mesh.textureOf(id))) };
}

