// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The code of the fade in the materials: what is added to the shaders of three.js's own materials, how the
// caller's onBeforeCompile and program key are kept, that a material is hooked once, and that the materials
// the viewer cannot change are left alone.

import { afterEach, describe, expect, it } from 'vitest';
import {
	MeshBasicMaterial,
	MeshDepthMaterial,
	MeshLambertMaterial,
	MeshMatcapMaterial,
	MeshNormalMaterial,
	MeshPhongMaterial,
	MeshPhysicalMaterial,
	MeshStandardMaterial,
	MeshToonMaterial,
	RawShaderMaterial,
	ShaderLib,
	ShaderMaterial,
} from 'three';

import { Bm3dObject } from '../src/bm3d-object.js';
import { addFade, canFade, fadeUniformLocations, hookMaterial } from '../src/fade-material.js';
import { fakeGl } from './support/fake-gl.js';
import { model } from './support/models.js';
import { startServer } from './support/server.js';

/** What three.js hands to onBeforeCompile for a material of the library: its fragment shader before the includes are resolved. */
const shaderOf = (name) => ({ uniforms: {}, vertexShader: ShaderLib[name].vertexShader, fragmentShader: ShaderLib[name].fragmentShader });

describe('the code that is added to the shaders of three.js', () => {
	const NAMES = ['basic', 'lambert', 'phong', 'standard', 'physical', 'toon', 'matcap', 'normal'];

	it('declares the two uniforms and the matrix, and discards after the colour is computed, in each built-in material', () => {
		for (const name of NAMES) {
			const shader = shaderOf(name);
			const original = shader.fragmentShader;
			addFade(shader);
			const code = shader.fragmentShader;
			expect(code, name).toContain('uniform float bm3dFade;');
			expect(code, name).toContain('uniform float bm3dFadeChild;');
			expect(shader.uniforms.bm3dFade, name).toEqual({ value: 1 });
			expect(shader.uniforms.bm3dFadeChild, name).toEqual({ value: 0 });
			// the declarations come before main, the test of the pixels is the last thing in it
			expect(code.indexOf('uniform float bm3dFade;'), name).toBeLessThan(code.search(/void main\(\) \{/));
			expect(code.indexOf('discard;'), name).toBeGreaterThan(code.indexOf('#include <dithering_fragment>'));
			// nothing else of the shader is changed
			expect(code.replace(/uniform float bm3dFade;[\s\S]*?(?=void main)/, '').replace(/\nif \( bm3dFade[\s\S]*?\n\}/, ''), name).toBe(original);
		}
	});

	it('puts the test at the start of main when the shader has no dithering line, and leaves a shader without main alone', () => {
		const shader = { uniforms: {}, fragmentShader: 'varying vec3 v;\nvoid main() {\n  gl_FragColor = vec4(v, 1.0);\n}\n' };
		addFade(shader);
		expect(shader.fragmentShader).toMatch(/void main\(\) \{\nif \( bm3dFade < 1\.0/);
		expect(shader.fragmentShader).toContain('uniform float bm3dFade;');

		const none = { uniforms: {}, fragmentShader: 'void helper() {}' };
		addFade(none);
		expect(none.fragmentShader).toBe('void helper() {}');
		expect(none.uniforms).toEqual({});
	});

	it('is neutral at the values a material starts with: nothing is discarded at 1 and 0', () => {
		const shader = shaderOf('basic');
		addFade(shader);
		// the test is skipped at 1 and 0
		expect(shader.fragmentShader).toContain('if ( bm3dFade < 1.0 || bm3dFadeChild > 0.0 )');
		expect(shader.fragmentShader).toContain('if ( bm3dThreshold >= bm3dFade || bm3dThreshold < bm3dFadeChild ) discard;');
	});
});

describe('hooking a material', () => {
	const BUILT_IN = [MeshBasicMaterial, MeshLambertMaterial, MeshPhongMaterial, MeshStandardMaterial, MeshPhysicalMaterial, MeshToonMaterial, MeshMatcapMaterial, MeshNormalMaterial];

	it('is done for each material of three.js that has a shader the viewer can change, and not for a ShaderMaterial', () => {
		for (const Material of BUILT_IN) expect(canFade(new Material()), Material.name).toBe(true);
		expect(canFade(new ShaderMaterial())).toBe(false);
		expect(canFade(new RawShaderMaterial())).toBe(false);
		expect(canFade({ isMaterial: true })).toBe(false); // not a material that can compile
		expect(canFade(null)).toBe(false);
		expect(canFade(undefined)).toBe(false);
		expect(canFade(new MeshDepthMaterial())).toBe(true);
	});

	it('makes the material compile again once, however often it is hooked', () => {
		const material = new MeshStandardMaterial();
		const version = material.version;
		for (let i = 0; i < 5; i++) hookMaterial(material);
		expect(material.version).toBe(version + 1);
	});

	it('leaves a ShaderMaterial and a RawShaderMaterial as they are', () => {
		for (const Material of [ShaderMaterial, RawShaderMaterial]) {
			const material = new Material();
			const { onBeforeCompile, customProgramCacheKey, version } = material;
			hookMaterial(material);
			expect(material.onBeforeCompile).toBe(onBeforeCompile);
			expect(material.customProgramCacheKey).toBe(customProgramCacheKey);
			expect(material.version).toBe(version);
		}
	});

	it('calls the onBeforeCompile of the caller first, and adds the code of the fade to what it made', () => {
		const material = new MeshPhongMaterial();
		const order = [];
		material.onBeforeCompile = (shader) => {
			order.push('caller');
			shader.fragmentShader = shader.fragmentShader.replace('void main() {', 'uniform vec3 callers;\nvoid main() {\n  // the caller was here');
			shader.uniforms.callers = { value: [1, 2, 3] };
		};
		hookMaterial(material);
		const shader = shaderOf('phong');
		material.onBeforeCompile(shader, {});
		expect(order).toEqual(['caller']);
		expect(shader.fragmentShader).toContain('// the caller was here');
		expect(shader.fragmentShader).toContain('uniform float bm3dFade;');
		expect(Object.keys(shader.uniforms).sort()).toEqual(['bm3dFade', 'bm3dFadeChild', 'callers']);
	});

	it('gives two materials with different onBeforeCompile different program keys, as they have without the viewer', () => {
		const make = (text) => {
			const material = new MeshStandardMaterial();
			material.onBeforeCompile = new Function('shader', `shader.fragmentShader += '// ${text}';`);
			return material;
		};
		const one = make('one');
		const two = make('two');
		const three = new MeshStandardMaterial();
		const before = [one, two, three].map((m) => m.customProgramCacheKey());
		expect(new Set(before).size).toBe(3);
		[one, two, three].forEach(hookMaterial);
		const after = [one, two, three].map((m) => m.customProgramCacheKey());
		expect(new Set(after).size).toBe(3);
		expect(after[0]).toContain(before[0]);
		expect(after[0]).toContain('bm3d-fade');
		// two materials with the same code share a program, as they do without the viewer
		const same = [make('one'), make('one')];
		same.forEach(hookMaterial);
		expect(same[0].customProgramCacheKey()).toBe(same[1].customProgramCacheKey());
	});

	it('keeps a program key of the caller, and adds to it', () => {
		const material = new MeshLambertMaterial();
		let variant = 'a';
		material.customProgramCacheKey = () => `mine-${variant}`;
		hookMaterial(material);
		expect(material.customProgramCacheKey()).toBe('mine-a|bm3d-fade');
		variant = 'b';
		expect(material.customProgramCacheKey()).toBe('mine-b|bm3d-fade');
	});

	it('hooks again a material whose onBeforeCompile the caller replaced', () => {
		const material = new MeshBasicMaterial();
		hookMaterial(material);
		const version = material.version;
		material.onBeforeCompile = (shader) => {
			shader.fragmentShader += '\n// new';
		};
		hookMaterial(material);
		expect(material.version).toBe(version + 1);
		const shader = shaderOf('basic');
		material.onBeforeCompile(shader, {});
		expect(shader.fragmentShader).toContain('// new');
		expect(shader.fragmentShader).toContain('uniform float bm3dFade;');
	});
});

describe('the locations of the uniforms', () => {
	it('are found once for a program, and are none for a program that lacks one of the uniforms', () => {
		const lookups = [];
		const gl = fakeGl({ returns: { getUniformLocation: (program, name) => (program.without === name ? null : (lookups.push(name), { name })) } });
		const program = {};
		expect(fadeUniformLocations(gl, program)).toEqual({ fade: { name: 'bm3dFade' }, child: { name: 'bm3dFadeChild' } });
		fadeUniformLocations(gl, program);
		expect(lookups).toEqual(['bm3dFade', 'bm3dFadeChild']);
		expect(fadeUniformLocations(gl, { without: 'bm3dFade' })).toBeNull();
		expect(fadeUniformLocations(gl, { without: 'bm3dFadeChild' })).toBeNull();
		expect(fadeUniformLocations(gl, null)).toBeNull();
		expect(fadeUniformLocations(gl, 0)).toBeNull();
	});
});

const servers = [];
async function loadObject(options, material, program = {}) {
	const server = await startServer(() => ({ data: model({ textures: false }) }));
	servers.push(server);
	const gl = fakeGl({ returns: { getParameter: () => program, getUniformLocation: (p, name) => (p.without === name ? null : { name }), getAttribLocation: 0 } });
	const renderer = {
		getContext: () => gl,
		getSize: (target) => target.set(800, 800),
		getDrawingBufferSize: (target) => target.set(800, 800),
		info: { render: { frame: 1 } },
	};
	const object = await new Promise((resolve, reject) => new Bm3dObject(`${server.url}/m.bm3d`, resolve, null, renderer, material, { onError: reject, ...options }));
	return { object, renderer, gl };
}
afterEach(async () => {
	await Promise.all(servers.splice(0).map((server) => server.close()));
});

describe('the fade option of a Bm3dObject', () => {
	it('is 0 by default, and takes a number of ms; anything else is no fade', async () => {
		expect((await loadObject({})).object.fade).toBe(0);
		expect((await loadObject({ fade: 300 })).object.fade).toBe(300);
		for (const value of [-5, NaN, Infinity, '300', null, undefined, {}]) expect((await loadObject({ fade: value })).object.fade, String(value)).toBe(0);
		const { object } = await loadObject({ fade: 100 });
		object.fade = 250;
		expect(object.geometry.instance.fade).toBe(250);
		object.fade = -1;
		expect(object.fade).toBe(0);
		object.dispose();
		expect(object.fade).toBe(0);
		expect(object.fading).toBe(false);
	});

	it('puts the code of the fade on the material in use when a frame is drawn, also when the application changes it later', async () => {
		const { object } = await loadObject({ fade: 300 });
		object.onBeforeRender();
		const first = object.material;
		expect(first.customProgramCacheKey()).toContain('bm3d-fade');
		// the Hub makes its own material after the constructor, in onLoad
		const replaced = new MeshStandardMaterial();
		object.material = replaced;
		object.onBeforeRender();
		expect(replaced.customProgramCacheKey()).toContain('bm3d-fade');
		const version = replaced.version;
		for (let i = 0; i < 10; i++) object.onBeforeRender(); // frames: no new compile
		expect(replaced.version).toBe(version);
	});

	it('does not touch any material when there is no fade, and leaves a ShaderMaterial as it is', async () => {
		const plain = await loadObject({});
		const key = plain.object.material.customProgramCacheKey();
		plain.object.onBeforeRender();
		expect(plain.object.material.customProgramCacheKey()).toBe(key);

		const shader = new ShaderMaterial();
		const { object } = await loadObject({ fade: 300 }, shader);
		const version = shader.version;
		object.onBeforeRender();
		expect(shader.version).toBe(version);
		expect(shader.onBeforeCompile).toBe(ShaderMaterial.prototype.onBeforeCompile);
	});

	it('finds the uniforms in the program in use at the end of the frame, and has none for a program without them', async () => {
		const program = {};
		const { object, renderer } = await loadObject({ fade: 300 }, undefined, program);
		const camera = { projectionMatrix: { elements: new Float32Array(16).map((_, i) => (i % 5 === 0 ? 1 : 0)) } };
		object.modelViewMatrix.identity();
		object.onAfterRender(renderer, null, camera, object.geometry, object.material);
		expect(object.geometry.instance.fadeUniforms).toEqual({ fade: { name: 'bm3dFade' }, child: { name: 'bm3dFadeChild' } });

		const { object: shaded, renderer: otherRenderer } = await loadObject({ fade: 300 }, undefined, { without: 'bm3dFade' });
		shaded.modelViewMatrix.identity();
		shaded.onAfterRender(otherRenderer, null, camera, shaded.geometry, shaded.material);
		expect(shaded.geometry.instance.fadeUniforms).toBeNull();

		const { object: off, renderer: offRenderer } = await loadObject({}, undefined, {});
		off.modelViewMatrix.identity();
		off.onAfterRender(offRenderer, null, camera, off.geometry, off.material);
		expect(off.geometry.instance.fadeUniforms).toBeNull();
	});
});
