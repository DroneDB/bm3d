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

	it('is not done for a material that cannot be changed, which draws as without a fade', () => {
		const callback = () => {};
		const frozen = Object.freeze(new MeshStandardMaterial());
		const sealed = Object.seal(new MeshStandardMaterial());
		const getter = Object.defineProperty(new MeshStandardMaterial(), 'onBeforeCompile', { get: () => callback });
		const constant = Object.defineProperty(new MeshStandardMaterial(), 'onBeforeCompile', { value: callback });
		// one that makes a new function of what it is given, and would never be hooked
		const wrapping = Object.defineProperty(new MeshStandardMaterial(), 'onBeforeCompile', { get: () => () => {}, set() {} });
		const key = Object.defineProperty(new MeshStandardMaterial(), 'customProgramCacheKey', { get: () => () => 'mine' });
		for (const [name, material] of Object.entries({ frozen, sealed, getter, constant, wrapping, key })) {
			expect(canFade(material), name).toBe(false);
			const { version } = material;
			expect(() => [1, 2].forEach(() => hookMaterial(material)), name).not.toThrow();
			expect(material.version, name).toBe(version);
		}
		// a class of the caller with a method of its own is as any other
		class Own extends MeshStandardMaterial {
			onBeforeCompile() {}
			customProgramCacheKey() {
				return 'own';
			}
		}
		const own = new Own();
		hookMaterial(own);
		expect(own.customProgramCacheKey()).toBe('own|bm3d-fade');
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

describe('a material whose callbacks the caller changes after it was hooked', () => {
	const occurrences = (text, part) => text.split(part).length - 1;
	/** Compiles `material` as three.js does, and checks that the code of the fade is there, once. */
	function compile(material, name = 'standard') {
		const shader = shaderOf(name);
		material.onBeforeCompile(shader, {});
		for (const part of ['uniform float bm3dFade;', 'uniform float bm3dFadeChild;', 'float bm3dBayer( vec2 pixel ) {', 'float bm3dThreshold =']) expect(occurrences(shader.fragmentShader, part), part).toBe(1);
		expect(Object.keys(shader.uniforms)).toEqual(['bm3dFade', 'bm3dFadeChild']);
		return shader.fragmentShader;
	}
	const tint = (text) => new Function('shader', `shader.fragmentShader += '// ${text}';`);
	function hooked(callback, key) {
		const material = new MeshStandardMaterial();
		if (callback) material.onBeforeCompile = callback;
		if (key) material.customProgramCacheKey = key;
		hookMaterial(material);
		return material;
	}
	const keys = (...materials) => materials.map((m) => m.customProgramCacheKey());

	it('has the code of the fade once when the caller chains its callback', () => {
		const material = hooked(tint('first'));
		const version = material.version;
		const [before] = keys(material);
		for (const text of ['second', 'third']) {
			const previous = material.onBeforeCompile;
			material.onBeforeCompile = (shader, renderer) => {
				previous(shader, renderer);
				tint(text)(shader);
			};
			hookMaterial(material);
			hookMaterial(material);
		}
		expect(material.version).toBe(version + 2);
		const code = compile(material);
		for (const text of ['first', 'second', 'third']) expect(occurrences(code, `// ${text}`)).toBe(1);
		expect(keys(material)[0]).not.toBe(before);
		expect(keys(material)[0]).toContain('bm3d-fade');
	});

	it('has the code of the fade, and the key of its own callback, when the caller copies it to a clone', () => {
		const sources = [hooked(tint('red')), hooked(tint('green')), hooked()];
		const clones = sources.map((source) => {
			const clone = source.clone();
			clone.onBeforeCompile = source.onBeforeCompile;
			return clone;
		});
		// before the viewer draws with them, as when another object is drawn first
		expect(keys(...clones)).toEqual(keys(...sources));
		expect(new Set([...keys(...clones), ...keys(new MeshStandardMaterial())]).size).toBe(4);
		const versions = clones.map((clone) => clone.version);
		clones.forEach(hookMaterial);
		clones.forEach(hookMaterial);
		expect(clones.map((clone) => clone.version)).toEqual(versions.map((version) => version + 1));
		expect(keys(...clones)).toEqual(keys(...sources)); // they are the same programs
		expect(new Set(keys(...clones)).size).toBe(3);
		expect(occurrences(compile(clones[0]), '// red')).toBe(1);

		// the key of the caller is copied too
		let variant = 'a';
		const keyed = hooked(tint('red'), () => `mine-${variant}`);
		const clone = keyed.clone();
		clone.onBeforeCompile = keyed.onBeforeCompile;
		clone.customProgramCacheKey = keyed.customProgramCacheKey;
		hookMaterial(clone);
		variant = 'b';
		expect(keys(clone, keyed)).toEqual(['mine-b|bm3d-fade', 'mine-b|bm3d-fade']);
	});

	it('has the key of the new callback when the caller replaces it, on two materials', () => {
		const materials = [hooked(), hooked()];
		materials[0].onBeforeCompile = tint('red');
		materials[1].onBeforeCompile = tint('green');
		// before the viewer draws with them again, their programs are not those with the fade
		expect(new Set([...keys(...materials), ...keys(hooked())]).size).toBe(3);
		const unhooked = keys(...materials);
		materials.forEach(hookMaterial);
		expect(new Set([...keys(...materials), ...unhooked, ...keys(hooked())]).size).toBe(5);
		expect(occurrences(compile(materials[0]), '// red')).toBe(1);
		expect(occurrences(compile(materials[1]), '// green')).toBe(1);
		// and as two materials that had those callbacks from the start
		expect(keys(...materials)).toEqual(keys(hooked(tint('red')), hooked(tint('green'))));
	});

	it('has the key of the caller with the mark when the caller sets or replaces it, and is compiled again', () => {
		const material = hooked();
		const version = material.version;
		material.customProgramCacheKey = () => 'one';
		hookMaterial(material);
		expect(keys(material)).toEqual(['one|bm3d-fade']);
		material.customProgramCacheKey = () => 'two';
		hookMaterial(material);
		hookMaterial(material);
		expect(keys(material)).toEqual(['two|bm3d-fade']);
		expect(material.version).toBe(version + 2);
		// a callback without the code of the fade is not the program with it
		material.onBeforeCompile = tint('red');
		expect(keys(material)).toEqual(['two']);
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

/** The hook of three.js before it draws the object with `material`: its own, or the overrideMaterial of the scene. */
const beforeRender = (object, material = object.material) => object.onBeforeRender(null, null, null, object.geometry, material, null);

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
		beforeRender(object);
		const first = object.material;
		expect(first.customProgramCacheKey()).toContain('bm3d-fade');
		// the Hub makes its own material after the constructor, in onLoad
		const replaced = new MeshStandardMaterial();
		object.material = replaced;
		beforeRender(object);
		expect(replaced.customProgramCacheKey()).toContain('bm3d-fade');
		const version = replaced.version;
		for (let i = 0; i < 10; i++) beforeRender(object); // frames: no new compile
		expect(replaced.version).toBe(version);
	});

	it('puts the code of the fade on the overrideMaterial of a pass, and only when there is a fade', async () => {
		const depth = new MeshDepthMaterial();
		const { object } = await loadObject({ fade: 300 });
		beforeRender(object, depth);
		expect(depth.customProgramCacheKey()).toContain('bm3d-fade');
		const shader = shaderOf('depth');
		depth.onBeforeCompile(shader, {});
		expect(shader.fragmentShader).toContain('uniform float bm3dFade;');
		expect(object.material.customProgramCacheKey()).not.toContain('bm3d-fade'); // not drawn with yet

		const plain = new MeshNormalMaterial();
		const { object: still } = await loadObject({});
		beforeRender(still, plain);
		expect(plain.customProgramCacheKey()).not.toContain('bm3d-fade');

		const own = new ShaderMaterial();
		beforeRender(object, own);
		expect(own.onBeforeCompile).toBe(ShaderMaterial.prototype.onBeforeCompile);
	});

	it('does not touch any material when there is no fade, and leaves a ShaderMaterial as it is', async () => {
		const plain = await loadObject({});
		const key = plain.object.material.customProgramCacheKey();
		beforeRender(plain.object);
		expect(plain.object.material.customProgramCacheKey()).toBe(key);

		const shader = new ShaderMaterial();
		const { object } = await loadObject({ fade: 300 }, shader);
		const version = shader.version;
		beforeRender(object);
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
