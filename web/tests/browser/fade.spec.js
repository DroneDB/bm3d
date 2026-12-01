// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The fade between levels of detail, in a headless Chromium (see fade-page.js for the page). The clock of the
// viewer is a number the test sets, so that a frame can be taken at a chosen time of a fade: during it, no pixel
// that is covered before and after the fade may show the background; after it, the pixels are those of a viewer
// without a fade, for the material of the viewer, for materials of the caller and for a ShaderMaterial.

import { expect, test } from '@playwright/test';

import { startServer } from '../support/server.js';
import { bayerIndex } from '../../src/fade.js';
import { openBm3d } from '../../src/format.js';
import { bufferSource } from '../../src/source.js';
import { relayout, textureBytes } from '../support/relayout.js';
import { LAYOUT } from '../support/writer.js';
import { FADE_PAGE } from './fade-page.js';
import { siteFiles } from './site.js';

let server;
test.beforeAll(async () => {
	const files = { '/': { data: FADE_PAGE, type: 'text/html' }, ...siteFiles() };
	// The terrain (a model of several nodes) with the texture of the cutout on every node
	const cutout = files['/models/cutout.bm3d'].data;
	const holes = textureBytes(cutout, await openBm3d(bufferSource(cutout)), 0);
	files['/models/cutout-terrain.bm3d'] = { data: await relayout(files['/models/terrain.bm3d'].data, LAYOUT.INTERLEAVED, () => holes) };
	server = await startServer((path) => files[path] || null);
});
test.afterAll(() => server.close());

const MATRIX = Array.from({ length: 8 }, (_, y) => Array.from({ length: 8 }, (_, x) => bayerIndex(x, y)));

// From a camera at 0.8 radii the terrain fills the frame; the nodes it needs have errors of about 1500 (the root),
// 49, 35, 25 and 3 pixels: targets between them select the levels one after the other
const LEVELS = [1e9, 40, 30, 10, 2];
const CLOSE = 0.8;

/** Opens the page for a model and returns the errors it reports; the model has loaded when this returns. */
async function open(page, model, params = {}) {
	const errors = [];
	page.on('pageerror', (error) => errors.push(error.message));
	page.on('console', (message) => message.type() === 'error' && errors.push(message.text()));
	const query = new URLSearchParams({ model: `/models/${model}.bm3d`, view: 'top', ...params });
	await page.goto(`${server.url}/?${query}`);
	await page.waitForFunction(() => window.__state.loaded, undefined, { timeout: 30000 });
	return errors;
}

/**
 * The terrain with every node its view needs loaded, drawn without a fade as the shot `full`, and the coarsest level
 * alone as the shot `before`. The page is left with the fade turned on, for the test to drive.
 */
async function prepare(page, distance = CLOSE) {
	await page.evaluate(async ({ distance, levels }) => {
		const f = window.__fade;
		f.setFade(0);
		f.look(distance);
		f.targetError(levels.at(-1));
		await f.settle(0);
		f.shot('full');
		f.targetError(levels[0]);
		f.frame(0);
		f.shot('before');
		f.setFade(300);
	}, { distance, levels: LEVELS });
	expect(await page.evaluate(() => window.__fade.covered('full'))).toBeGreaterThan(100000);
	expect(await page.evaluate(() => window.__fade.covered('before'))).toBeGreaterThan(100000);
}

/** Draws a frame at `now` with the target error `target` (when given) and keeps it as the shot `name`. */
const frame = (page, name, now, target) =>
	page.evaluate(({ name, now, target }) => {
		const f = window.__fade;
		if (target !== undefined) f.targetError(target);
		f.frame(now);
		f.shot(name);
		return { fading: f.fading(), selected: f.selected().join('') };
	}, { name, now, target });

const holes = (page, name) => page.evaluate((name) => window.__fade.holes(name, 'before', 'full'), name);
const differing = (page, a, b) => page.evaluate(({ a, b }) => window.__fade.differing(a, b), { a, b });

/** Draws a frame of `view` at `now`, with the material `override` for the scene, and keeps it as the shot `name`. */
const frameOf = (page, name, now, view, override) =>
	page.evaluate(({ name, now, view, override }) => {
		window.__fade.frame(now, view, override);
		window.__fade.shot(name);
		return window.__fade.fading();
	}, { name, now, view, override });

/** The pixels of the shot `name` that are not those of the shots `over` and `under` in the pattern of `value`. */
const pattern = (page, name, over, under, value) =>
	page.evaluate(({ name, over, under, value, matrix }) => window.__fade.pattern(name, over, under, value, matrix), { name, over, under, value, matrix: MATRIX });

const MATERIALS = ['auto', 'standard', 'custom', 'transparent', 'hub'];

for (const material of MATERIALS) {
	test(`no pixel covered before and after a fade shows the background, with levels that fade one after the other (${material})`, async ({ page }) => {
		const errors = await open(page, 'terrain', { material, fade: '300' });
		await prepare(page);
		expect(await page.evaluate(() => window.__fade.hasFadeUniforms())).toBe(false); // not drawn with a fade yet

		// each level is selected 100 ms after the one above, which is still at 0.33: three levels fade at once
		const steps = [
			[0, LEVELS[1]], [60, undefined],
			[100, LEVELS[2]], [160, undefined],
			[200, LEVELS[3]], [260, undefined],
			[300, LEVELS[4]], [360, undefined], [450, undefined], [550, undefined],
		];
		const fading = [];
		for (const [now, target] of steps) {
			const result = await frame(page, `f${now}`, now, target);
			expect(await holes(page, `f${now}`), `${material} at ${now}`).toBe(0);
			fading.push(result.fading);
		}
		expect(await page.evaluate(() => window.__fade.hasFadeUniforms())).toBe(true);
		// the fade went on, and is over after the last node has had its time
		expect(fading.slice(0, 9).every(Boolean)).toBe(true);
		const end = await frame(page, 'end', 1000);
		expect(end.fading).toBe(false);
		expect(await differing(page, 'end', 'full'), `${material} after the fade`).toBe(0);
		// in between, the frames are neither the coarse model nor the fine one
		expect(await differing(page, 'f160', 'before')).toBeGreaterThan(0);
		expect(await differing(page, 'f160', 'full')).toBeGreaterThan(0);
		expect(await differing(page, 'f360', 'full')).toBeGreaterThan(0);
		expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
		expect(errors).toEqual([]);
		expect(await page.evaluate(() => window.__state.errors)).toEqual([]);
	});
}

test('no pixel covered before and after a fade shows the background, with all the levels selected at once, and with a logarithmic depth buffer', async ({ page }) => {
	for (const logdepth of ['0', '1']) {
		const errors = await open(page, 'terrain', { fade: '300', logdepth });
		await prepare(page);
		for (const [now, target] of [[0, LEVELS.at(-1)], [37, undefined], [75, undefined], [150, undefined], [225, undefined], [299, undefined]]) {
			await frame(page, `f${now}`, now, target);
			expect(await holes(page, `f${now}`), `logdepth ${logdepth} at ${now}`).toBe(0);
		}
		expect(await differing(page, 'f150', 'full')).toBeGreaterThan(0);
		const end = await frame(page, 'end', 300);
		expect(end.fading).toBe(false);
		expect(await differing(page, 'end', 'full')).toBe(0);
		expect(errors).toEqual([]);
		await page.close();
		page = await page.context().newPage();
	}
});

test('draws a node at the pixels whose threshold in the 8 x 8 Bayer matrix is below its value, and its parent at the others', async ({ page }) => {
	const errors = await open(page, 'terrain', { fade: '300' });
	await prepare(page);
	// the root and the level below it: the second level, once it is whole, is the shot `over`
	await frame(page, 'over', 0, LEVELS[1]);
	await frame(page, 'over', 300);
	expect((await frame(page, 'over', 1000)).fading).toBe(false);
	await page.evaluate(() => window.__fade.setFade(0));
	await page.evaluate(() => { window.__fade.frame(0); window.__fade.shot('over'); window.__fade.setFade(300); });
	// started again at 1000, with its value at 0.25, 0.5 and 0.75
	await page.evaluate(() => { window.__fade.targetError(1e9); window.__fade.frame(1000); window.__fade.targetError(40); });
	for (const [now, value] of [[1000, 0], [1075, 0.25], [1150, 0.5], [1225, 0.75], [1300, 1]]) {
		await frame(page, 'step', now);
		expect(await pattern(page, 'step', 'over', 'before', value), `value ${value}`).toBe(0);
	}
	expect(errors).toEqual([]);
});

test('gives the screenshots of a viewer without a fade after the fade, for each material, and draws a ShaderMaterial as without a fade', async ({ page }) => {
	for (const material of [...MATERIALS, 'shader']) {
		const errors = await open(page, 'terrain', { material, fade: '300' });
		await prepare(page);
		const shader = material === 'shader';
		let different = 0;
		for (const [index, target] of LEVELS.slice(1).entries()) {
			// the same view without a fade, then with one, at the start of the fade and in the middle of it
			await page.evaluate(() => window.__fade.setFade(0));
			await frame(page, 'plain', 0, target);
			await page.evaluate(() => window.__fade.setFade(300));
			await frame(page, 'coarse', 0, LEVELS[0]); // (the nodes that are drawn when the fade is turned on do not fade)
			await frame(page, 'start', 0, target);
			await frame(page, 'middle', 150);
			if (shader) {
				expect(await differing(page, 'start', 'plain'), `shader ${target}`).toBe(0);
				expect(await differing(page, 'middle', 'plain'), `shader ${target}`).toBe(0);
			} else if (index === 0) {
				different = await differing(page, 'middle', 'plain');
			}
			await frame(page, 'over', 1000);
			expect(await differing(page, 'over', 'plain'), `${material} ${target}`).toBe(0);
		}
		expect(await page.evaluate(() => window.__fade.hasFadeUniforms())).toBe(!shader);
		if (!shader) expect(different).toBeGreaterThan(0);
		expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
		expect(errors, material).toEqual([]);
		await page.close();
		page = await page.context().newPage();
	}
});

test('does not dither another mesh that is drawn with the material of the model, right after it', async ({ page }) => {
	for (const material of ['standard', 'auto']) {
		const errors = await open(page, 'terrain', { material, fade: '300', box: '1' });
		await prepare(page);
		await page.evaluate(() => window.__fade.setFade(0));
		await frame(page, 'plain', 0, LEVELS[1]);
		await page.evaluate(() => window.__fade.setFade(300));
		await frame(page, 'coarse', 0, LEVELS[0]);
		await frame(page, 'start', 0, LEVELS[1]);
		const { fading } = await frame(page, 'middle', 150);
		expect(fading).toBe(true);
		// the box fills the middle of the canvas, whatever the model does around it
		const inBox = (a, b) => page.evaluate(({ a, b }) => window.__fade.differingIn(a, b, 170, 120, 230, 180), { a, b });
		expect(await inBox('plain', 'middle'), material).toBe(0);
		expect(await inBox('plain', 'start'), material).toBe(0);
		expect(await differing(page, 'plain', 'middle')).toBeGreaterThan(0);
		expect(errors).toEqual([]);
		await page.close();
		page = await page.context().newPage();
	}
});

test('draws the same pixels with `fade: 0` as without the option', async ({ page, browser }) => {
	const hashes = [];
	for (const params of [{}, { fade: '0' }]) {
		for (const material of ['auto', 'standard']) {
			const own = await browser.newPage();
			await open(own, 'terrain', { material, ...params });
			const hash = await own.evaluate(async () => {
				const f = window.__fade;
				f.look(0.8);
				await f.settle(0);
				f.shot('plain');
				return [f.hash('plain'), f.covered('plain'), f.fading()];
			});
			expect(hash[1]).toBeGreaterThan(100000);
			expect(hash[2]).toBe(false);
			hashes.push(hash.slice(0, 2).join(' '));
			await own.close();
		}
	}
	expect(hashes[0]).toBe(hashes[2]);
	expect(hashes[1]).toBe(hashes[3]);
	await page.close();
});

test('draws a cutout and a model of one node as without a fade', async ({ page }) => {
	for (const model of ['cutout', 'sphere']) {
		const errors = await open(page, model, { fade: '300' });
		await page.evaluate(async () => {
			const f = window.__fade;
			f.setFade(0);
			f.look(2.5);
			await f.settle(0);
			f.shot('plain');
			f.setFade(300);
			f.frame(0);
			f.shot('start');
			f.frame(1000);
			f.shot('over');
		});
		expect(await page.evaluate(() => window.__fade.covered('plain'))).toBeGreaterThan(1000);
		expect(await differing(page, 'start', 'plain')).toBe(0); // one node: it is the coarsest, whole from the start
		expect(await differing(page, 'over', 'plain')).toBe(0);
		expect(await page.evaluate(() => window.__fade.hasFadeUniforms())).toBe(true);
		expect(errors).toEqual([]);
		await page.close();
		page = await page.context().newPage();
	}
});

test('keeps the nodes that are drawn when the fade is turned on, and fades in those that are drawn later', async ({ page }) => {
	const errors = await open(page, 'terrain');
	await prepare(page);
	await page.evaluate(() => window.__fade.setFade(0));
	await frame(page, 'plain', 0, LEVELS[2]);
	await page.evaluate(() => window.__fade.setFade(300));
	for (const now of [10, 160]) {
		expect((await frame(page, 'on', now)).fading).toBe(false);
		expect(await differing(page, 'on', 'plain')).toBe(0);
	}
	expect((await frame(page, 'start', 200, LEVELS.at(-1))).fading).toBe(true);
	expect(await differing(page, 'start', 'plain')).toBe(0); // at 0 nothing of the finer nodes shows
	await frame(page, 'middle', 350);
	expect(await differing(page, 'middle', 'plain')).toBeGreaterThan(0);
	expect(await differing(page, 'middle', 'full')).toBeGreaterThan(0);
	expect((await frame(page, 'end', 500)).fading).toBe(false);
	expect(await differing(page, 'end', 'full')).toBe(0);
	expect(errors).toEqual([]);
});

for (const [name, views] of [['two cameras, one after the other in each frame', ['main', 'inset']], ['an array of cameras', ['split']], ['an array of cameras and a camera', ['split', 'main']]]) {
	test(`fades in each view and ends, for an object drawn by ${name}`, async ({ page }) => {
		const errors = await open(page, 'terrain');
		const selections = await page.evaluate(async ({ views, levels }) => {
			const f = window.__fade;
			f.look(0.8, 'main');
			f.look(1.1, 'inset');
			f.look(8, 'split');
			f.targetError(levels.at(-1));
			await f.settle(0, views);
			const instance = f.object.geometry.instance;
			const render = instance.render;
			const seen = []; // what each camera selects
			instance.render = (camera) => { render.call(instance, camera); seen.push(f.selected().join('')); };
			for (const view of views) { f.frame(0, view); f.shot(`${view} full`); }
			delete instance.render;
			f.targetError(levels[0]);
			f.setFade(300);
			for (const view of views) { f.frame(0, view); f.shot(`${view} before`); }
			f.targetError(levels.at(-1));
			return seen;
		}, { views, levels: LEVELS });
		expect(new Set(selections).size, selections.join(' ')).toBe(selections.length); // each other nodes
		for (const now of [0, 100, 200, 299]) {
			for (const view of views) {
				expect(await frameOf(page, 'now', now, view), `${view} at ${now}`).toBe(true);
				expect(await page.evaluate((view) => window.__fade.holes('now', `${view} before`, `${view} full`), view), `${view} at ${now}`).toBe(0);
				if (now === 100) expect(await differing(page, 'now', `${view} before`), view).toBeGreaterThan(0);
				if (now === 100) expect(await differing(page, 'now', `${view} full`), view).toBeGreaterThan(0);
			}
		}
		for (const now of [300, 316]) {
			let fading;
			for (const view of views) {
				fading = await frameOf(page, 'end', now, view);
				expect(await differing(page, 'end', `${view} full`), `${view} at ${now}`).toBe(0);
			}
			expect(fading).toBe(false);
		}
		expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
		expect(errors).toEqual([]);
	});
}

test('dithers the passes that draw the scene with one material, and the fade goes on after one that cannot', async ({ page }) => {
	const errors = await open(page, 'terrain');
	await prepare(page);
	for (const override of ['normal', 'depth']) {
		await page.evaluate(() => window.__fade.setFade(0));
		await frame(page, 'plain', 0, LEVELS[0]);
		await frameOf(page, 'under', 0, 'main', override);
		await frame(page, 'plain', 0, LEVELS[1]);
		await frameOf(page, 'over', 0, 'main', override);
		expect(await differing(page, 'over', 'under'), override).toBeGreaterThan(1000);
		await page.evaluate(() => window.__fade.setFade(300));
		await frame(page, 'coarse', 0, LEVELS[0]);
		for (const [now, value] of [[0, 0], [75, 0.25], [225, 0.75], [300, 1]]) {
			await frame(page, 'colour', now, LEVELS[1]);
			expect(await frameOf(page, 'pass', now, 'main', override)).toBe(value < 1);
			expect(await pattern(page, 'pass', 'over', 'under', value), `${override} at ${value}`).toBe(0);
		}
	}
	await frame(page, 'coarse', 400, LEVELS[0]);
	await frame(page, 'colour', 400, LEVELS[1]);
	await frameOf(page, 'plain', 400, 'main', 'shader');
	for (const now of [500, 600]) {
		await frame(page, 'colour', now);
		expect(await frameOf(page, 'pass', now, 'main', 'shader')).toBe(true); // a ShaderMaterial as the last pass
		expect(await differing(page, 'pass', 'plain')).toBe(0); // draws as with a fade of 0
	}
	await frame(page, 'colour', 700);
	expect(await frameOf(page, 'pass', 700, 'main', 'shader')).toBe(false);
	expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
	expect(errors).toEqual([]);
});

test('fades a model of several nodes whose textures cut texels out, with the alpha test', async ({ page }) => {
	for (const material of ['auto', 'standard']) {
		const errors = await open(page, 'cutout-terrain', { material });
		// a material of the caller sets its own alpha test
		if (material === 'standard') await page.evaluate(() => { window.__fade.object.material.alphaTest = 0.5; });
		await page.evaluate(async ({ distance, levels }) => {
			const f = window.__fade;
			f.look(distance);
			f.targetError(levels[3]);
			await f.settle(0);
			f.shot('full');
			f.targetError(levels[0]);
			f.frame(0);
			f.shot('before');
			f.setFade(300);
			f.frame(0);
		}, { distance: CLOSE, levels: LEVELS });
		// there is something to see through the holes of both levels
		for (const name of ['full', 'before']) {
			const covered = await page.evaluate((name) => window.__fade.covered(name), name);
			expect(covered, name).toBeGreaterThan(10000);
			expect(covered, name).toBeLessThan(110000);
		}
		expect((await frame(page, 'step', 0, LEVELS[3])).selected).toMatch(/1.*1.*1/);
		for (const [now, value] of [[0, 0], [75, 0.25], [150, 0.5], [225, 0.75], [300, 1]]) {
			const { fading } = await frame(page, 'step', now);
			expect(fading).toBe(value < 1);
			expect(await holes(page, 'step'), `${material} at ${value}`).toBe(0);
			expect(await pattern(page, 'step', 'full', 'before', value), `${material} at ${value}`).toBe(0);
		}
		expect(await page.evaluate(() => window.__fade.object.material.alphaTest)).toBe(0.5);
		expect(await differing(page, 'step', 'full')).toBe(0);
		expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
		expect(errors).toEqual([]);
		await page.close();
		page = await page.context().newPage();
	}
});

for (const change of ['chain', 'clone', 'replace']) {
	test(`keeps the fade and its programs when the callback of a material is changed later (${change})`, async ({ page }) => {
		const errors = await open(page, 'terrain', { material: 'standard' });
		await prepare(page);
		await frame(page, 'coarse', 0, LEVELS[0]); // the material has the code of the fade now
		await page.evaluate((change) => {
			const f = window.__fade;
			const first = f.object.material;
			const second = f.object.material.clone();
			if (change === 'clone') {
				// the callbacks of two hooked materials, on clones of them
				f.materials.tint(first, '1.0, 0.2, 0.2');
				f.materials.tint(second, '0.2, 1.0, 0.2');
			}
			for (const material of [first, second]) { f.object.material = material; f.frame(0); }
			if (change === 'chain') {
				f.materials.chain(first, '1.0, 0.2, 0.2');
				f.materials.chain(second, '1.0, 0.2, 0.2');
				f.materials.chain(second, '0.2, 1.0, 1.0');
			}
			if (change === 'replace') {
				f.materials.tint(first, '1.0, 0.2, 0.2');
				f.materials.tint(second, '0.2, 1.0, 0.2');
			}
			window.__pair = change === 'clone' ? [first, second].map(f.materials.clone) : [first, second];
		}, change);
		// what each draws without a fade, and then during one, one after the other in each frame
		const use = (i) => page.evaluate((i) => { window.__fade.object.material = window.__pair[i]; }, i);
		await page.evaluate(() => window.__fade.setFade(0));
		for (const i of [0, 1]) {
			await use(i);
			await frame(page, `under ${i}`, 0, LEVELS[0]);
			await frame(page, `over ${i}`, 0, LEVELS[1]);
			expect(await page.evaluate((name) => window.__fade.covered(name), `over ${i}`)).toBeGreaterThan(100000);
		}
		expect(await differing(page, 'over 0', 'over 1')).toBeGreaterThan(50000);
		await page.evaluate(() => window.__fade.setFade(300));
		await frame(page, 'coarse', 0, LEVELS[0]);
		for (const [now, value] of [[0, 0], [150, 0.5], [300, 1]]) {
			for (const i of [0, 1]) {
				await use(i);
				await frame(page, 'step', now, LEVELS[1]);
				expect(await page.evaluate(() => window.__fade.hasFadeUniforms()), `material ${i}`).toBe(true);
				expect(await pattern(page, 'step', `over ${i}`, `under ${i}`, value), `material ${i} at ${value}`).toBe(0);
			}
		}
		expect(await page.evaluate(() => window.__fade.glError())).toBe(0);
		expect(errors).toEqual([]);
	});
}

test('calls onUpdate for each frame of a fade, with a host that draws at once in onUpdate, and stops when the fade is over', async ({ page }) => {
	const errors = await open(page, 'terrain', { fade: '300', host: 'update' });
	await prepare(page);
	const counts = () => page.evaluate(() => ({ updates: window.__fade.updates(), frames: window.__fade.fadingFrames() }));
	const before = await counts();
	const started = Date.now();
	await page.evaluate(() => {
		window.__fade.useRealClock();
		window.__fade.targetError(2);
		window.__fade.frame(); // the host's first frame: the nodes are selected now
	});
	await page.waitForFunction(() => !window.__fade.fading(), undefined, { timeout: 20000 });
	const elapsed = Date.now() - started;
	const during = await counts();
	const frames = during.frames - before.frames;
	expect(elapsed).toBeGreaterThanOrEqual(250);
	expect(frames).toBeGreaterThanOrEqual(3);
	expect(during.updates - before.updates).toBe(frames); // one for each frame of the fade
	// the host drew the last step in onUpdate: it equals the view without a fade, and nothing is called after it
	await page.evaluate(() => window.__fade.shot('end'));
	expect(await differing(page, 'end', 'full')).toBe(0);
	await page.waitForTimeout(300);
	expect(await counts()).toEqual(during);
	expect(errors).toEqual([]);
});

test('does not call onUpdate after the model is disposed', async ({ page }) => {
	const errors = await open(page, 'terrain', { fade: '5000', host: 'update' });
	await prepare(page);
	await page.evaluate(() => {
		window.__fade.useRealClock();
		window.__fade.targetError(2);
		window.__fade.frame();
	});
	await page.waitForFunction(() => window.__fade.updates() >= 3);
	await page.evaluate(() => window.__fade.dispose());
	const after = await page.evaluate(() => window.__fade.updates());
	await page.waitForTimeout(300);
	expect(await page.evaluate(() => window.__fade.updates())).toBeLessThanOrEqual(after + 1);
	expect(errors).toEqual([]);
});
