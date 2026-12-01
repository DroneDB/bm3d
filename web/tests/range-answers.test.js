// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// What a node does with the answers a server may give to its one request for the payload and the
// texture: the whole file with a 200, fewer or more bytes than asked, a 416, a body that breaks off.
// None of them may put a node on the GPU or leave a request, a slot or a texture load behind; the
// same node is then read when the server answers again as it should.

import { describe, expect, it } from 'vitest';

import { ABSENT, READY } from '../src/mesh.js';
import { setupMesh as setup, useMeshSetup } from './support/mesh-setup.js';
import { LAYOUT } from './support/writer.js';

useMeshSetup();

const HEADER = 'bytes=0-127';

/** The answers to the first `bad` requests for a part of the file other than its header, made from the real answer. */
function badAnswers(bad, make) {
	const state = { left: bad, seen: 0, armed: false };
	const fetchFn = async (url, init) => {
		const real = await fetch(url, init);
		if (!state.armed || init.headers.Range === HEADER || state.left === 0) return real;
		state.left--;
		state.seen++;
		return make(real, init);
	};
	return { state, fetch: fetchFn };
}

const bytesOf = async (response) => new Uint8Array(await response.arrayBuffer());

const answers = {
	'the whole file with a 200': async (real) => new Response(await real.clone().arrayBuffer().then((b) => new Uint8Array(b.byteLength + 500)), { status: 200 }),
	'one byte less than asked': async (real) => new Response((await bytesOf(real)).slice(0, -1), { status: 206, headers: real.headers }),
	'one byte more than asked': async (real) => {
		const body = await bytesOf(real);
		const longer = new Uint8Array(body.length + 1);
		longer.set(body);
		return new Response(longer, { status: 206, headers: real.headers });
	},
	'an empty body with a 206': async (real) => new Response(new Uint8Array(0), { status: 206, headers: real.headers }),
	'a 416': async () => new Response(null, { status: 416, headers: { 'Content-Range': 'bytes */1' } }),
	'a 500': async () => new Response('broken', { status: 500 }),
	'a body that breaks off': async (real) => {
		const body = await bytesOf(real);
		const stream = new ReadableStream({
			start(controller) {
				controller.enqueue(body.slice(0, body.length >> 1));
				controller.error(new TypeError('network error'));
			},
		});
		return new Response(stream, { status: 206, headers: real.headers });
	},
};

describe.each(Object.keys(answers))('a node of one request answered with %s', (name) => {
	for (const layout of [LAYOUT.INTERLEAVED, LAYOUT.SEPARATE]) {
		it(`is not shown and leaves nothing behind (${layout === LAYOUT.INTERLEAVED ? 'new' : 'old'} layout)`, async () => {
			const bad = badAnswers(100, answers[name]);
			const { mesh, context, instance, gl, errors, settled, ranges } = await setup({ layout, fetch: bad.fetch });
			bad.state.armed = true;
			const done = settled(1);
			mesh.request(context, 1, instance);
			await done;
			expect(bad.state.seen).toBeGreaterThan(0);
			expect(mesh.status[1]).toBe(ABSENT);
			expect(errors.length).toBe(1);
			expect(errors[0].node).toBe(1);
			expect(gl.calls.filter((c) => c.name === 'createTexture').length).toBe(0);
			expect(context.pending).toBe(0);
			expect(context.cacheSize).toBe(0);
			expect(mesh.textureLoads.size).toBe(0);
			expect(ranges().length).toBeGreaterThan(0);
		});
	}

	it('is read when the server answers as it should the next time', async () => {
		const bad = badAnswers(1, answers[name]);
		const { mesh, context, instance, errors, settled } = await setup({ fetch: bad.fetch });
		bad.state.armed = true;
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		if (mesh.status[1] !== READY) {
			// the failure was given up: it is asked again later, and this time the answer is the right one
			expect(errors.length).toBe(1);
			mesh.failedUntil[1] = 0;
			const again = settled(1);
			mesh.request(context, 1, instance);
			await again;
		}
		expect(mesh.status[1]).toBe(READY);
		expect(context.pending).toBe(0);
	});
});

describe('the cache of a model', () => {
	it('does not keep the bytes of an answer that was not the bytes asked for', async () => {
		const stored = new Map();
		const cache = {
			async get(key) { return stored.get(key); },
			async put(key, url, fileKey, bytes) { stored.set(key, bytes); },
			async evict() {},
		};
		const bad = badAnswers(100, answers['one byte less than asked']);
		const { mesh, context, instance, settled } = await setup({ fetch: bad.fetch, cache });
		bad.state.armed = true;
		const done = settled(1);
		mesh.request(context, 1, instance);
		await done;
		expect([...stored.keys()].some((key) => /#\d+-\d+$/.test(key))).toBe(true);
		const [from, to] = mesh.payloadRange(1);
		const [, textureEnd] = mesh.textureRange(mesh.textureOf(1));
		for (const key of stored.keys()) {
			expect(key.endsWith(`#${from}-${textureEnd}`) || key.endsWith(`#${from}-${to}`), String(key)).toBe(false);
		}
		for (const [key, value] of stored) {
			const [, range] = String(key).split('#');
			if (!range) continue;
			const [from, to] = range.split('-').map(Number);
			expect(value.byteLength, String(key)).toBe(to - from);
		}
	});
});
