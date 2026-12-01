// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The files the pages of the browser tests are served with: three.js, the built viewer and its decoder, and
// the fixtures.

import { readFileSync } from 'node:fs';

const read = (path) => readFileSync(new URL(path, import.meta.url));

/** The static files of a test site, by path; a test adds its page and whatever else it needs. */
export function siteFiles() {
	return {
		'/three/three.module.js': { data: read('../../node_modules/three/build/three.module.js'), type: 'text/javascript' },
		'/three/three.core.js': { data: read('../../node_modules/three/build/three.core.js'), type: 'text/javascript' },
		'/dist/bm3d-viewer.js': { data: read('../../dist/bm3d-viewer.js'), type: 'text/javascript' },
		'/dist/bm3d-viewer.min.js': { data: read('../../dist/bm3d-viewer.min.js'), type: 'text/javascript' },
		'/dist/corto-worker.js': { data: read('../../dist/corto-worker.js'), type: 'text/javascript' },
		'/dist/corto.wasm': { data: read('../../dist/corto.wasm'), type: 'application/wasm' },
		'/models/terrain.bm3d': { data: read('../fixtures/terrain.bm3d') },
		'/models/sphere.bm3d': { data: read('../fixtures/sphere.bm3d') },
		'/models/cutout.bm3d': { data: read('../fixtures/cutout.bm3d') },
	};
}
