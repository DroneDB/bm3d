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
import { FADE_PAGE } from './fade-page.js';
import { siteFiles } from './site.js';

let server;
test.beforeAll(async () => {
	const files = { '/': { data: FADE_PAGE, type: 'text/html' }, ...siteFiles() };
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
		const wrong = await page.evaluate(({ value, matrix }) => window.__fade.pattern('step', 'over', 'before', value, matrix), { value, matrix: MATRIX });
		expect(wrong, `value ${value}`).toBe(0);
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

test('calls onUpdate for each frame of a fade, with a host that draws at once in onUpdate, and stops when the fade is over', async ({ page }) => {
	const errors = await open(page, 'terrain', { fade: '300', host: 'update' });
	await prepare(page);
	const before = await page.evaluate(() => window.__fade.updates());
	const started = Date.now();
	await page.evaluate(() => {
		window.__fade.useRealClock();
		window.__fade.targetError(2);
		window.__fade.frame(); // the host's first frame: the nodes are selected now
	});
	await page.waitForFunction(() => !window.__fade.fading(), undefined, { timeout: 20000 });
	const elapsed = Date.now() - started;
	const updates = (await page.evaluate(() => window.__fade.updates())) - before;
	expect(elapsed).toBeGreaterThanOrEqual(250);
	expect(updates).toBeGreaterThanOrEqual(3);
	// the host drew the last step in onUpdate: it equals the view without a fade, and nothing is called after it
	await page.evaluate(() => window.__fade.shot('end'));
	expect(await differing(page, 'end', 'full')).toBe(0);
	await page.waitForTimeout(300);
	expect((await page.evaluate(() => window.__fade.updates())) - before).toBeLessThanOrEqual(updates + 1);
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
