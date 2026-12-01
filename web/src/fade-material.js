// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The shader side of the fade (see fade.js): the code that three.js's own materials get to discard the
// pixels a patch must not draw, and the uniforms the viewer sets for each draw call.
//
// The code needs two uniforms, `bm3dFade` (the value of the patch's node: the pixels with a threshold below
// it are drawn) and `bm3dFadeChild` (the value of the child: the pixels with a threshold below it are left to
// the child), and is neutral at 1 and 0, the values every material starts with and gets back after the viewer
// has drawn. The viewer sets them with gl.uniform1f for each draw call, bypassing three.js, which keeps the
// last value it sent for each uniform and would not send the neutral one again if the viewer did not
// put it back itself (Instance.renderNodes does, after the last draw call).
//
// A material that is not one of three.js's (ShaderMaterial, RawShaderMaterial), or whose shader the caller
// changed so that the code could not be added, has no such uniforms: its program draws as with a fade of 0.

import { Material } from 'three';

const FADE = 'bm3dFade';
const FADE_CHILD = 'bm3dFadeChild';

const MAIN = /void\s+main\s*\(\s*\)\s*\{/;
const DITHERING = '#include <dithering_fragment>';

// The Bayer matrix of bayerIndex in fade.js, with floats: GLSL ES 1.00 has no bit operations
const DECLARATIONS = `uniform float ${FADE};
uniform float ${FADE_CHILD};
float bm3dBayerStep( vec2 bits ) {
	return 2.0 * abs( bits.x - bits.y ) + bits.y;
}
float bm3dBayer( vec2 pixel ) {
	vec2 b0 = mod( pixel, 2.0 );
	vec2 b1 = mod( floor( pixel / 2.0 ), 2.0 );
	vec2 b2 = mod( floor( pixel / 4.0 ), 2.0 );
	return 16.0 * bm3dBayerStep( b0 ) + 4.0 * bm3dBayerStep( b1 ) + bm3dBayerStep( b2 );
}
`;

// After the last line of the shader that computes the colour: the pixels are discarded when everything else is
// known, so that the derivatives of the texture lookups are right in the pixels next to them
const DISCARD = `if ( ${FADE} < 1.0 || ${FADE_CHILD} > 0.0 ) {
	float bm3dThreshold = bm3dBayer( floor( gl_FragCoord.xy ) ) / 64.0;
	if ( bm3dThreshold >= ${FADE} || bm3dThreshold < ${FADE_CHILD} ) discard;
}`;

/**
 * Adds the code of the fade to the shader that three.js is about to compile (`shader` of onBeforeCompile). Each part
 * that is there already is left: a callback of the caller may call one of the viewer, or be a copy of one.
 */
export function addFade(shader) {
	if (!MAIN.test(shader.fragmentShader)) return;
	let code = shader.fragmentShader;
	if (!code.includes(DISCARD)) {
		if (code.includes(DITHERING)) code = code.replace(DITHERING, () => `${DITHERING}\n${DISCARD}`);
		else code = code.replace(MAIN, (main) => `${main}\n${DISCARD}`);
	}
	if (!code.includes(DECLARATIONS)) code = code.replace(MAIN, (main) => `${DECLARATIONS}${main}`);
	shader.fragmentShader = code;
	shader.uniforms[FADE] = { value: 1 };
	shader.uniforms[FADE_CHILD] = { value: 0 };
}

const KEY_MARK = '|bm3d-fade';
const added = new WeakSet(); // the functions the viewer put on materials: onBeforeCompile and customProgramCacheKey
const compiled = new WeakMap(); // material -> the onBeforeCompile and the customProgramCacheKey it was hooked with

/**
 * Whether what the viewer sets as `object[name]` is there afterwards. A property with a getter may give another value (or
 * has no setter), a constant or a frozen object does not take it.
 */
function canSet(object, name) {
	for (let holder = object; holder; holder = Object.getPrototypeOf(holder)) {
		const property = Object.getOwnPropertyDescriptor(holder, name);
		if (property) return property.writable === true && (holder === object || Object.isExtensible(object));
	}
	return Object.isExtensible(object);
}

/** Whether the viewer can add the fade to `material`: it is one of three.js's own, with a shader it can change. */
export function canFade(material) {
	return Boolean(material) && material.isMaterial === true && !material.isShaderMaterial && typeof material.onBeforeCompile === 'function' && ['onBeforeCompile', 'customProgramCacheKey', 'version'].every((name) => canSet(material, name));
}

/**
 * The onBeforeCompile that calls `caller`, the one of the material, and then adds the code of the fade. Three.js makes
 * the key that tells which programs are the same from the source text of onBeforeCompile, which would be
 * the same text for every material the viewer hooks: its text is the caller's with a mark added. So the key is right also where
 * the caller gives the function to another material.
 */
function withFade(caller) {
	const compile = function (shader, renderer) {
		caller.call(this, shader, renderer);
		addFade(shader);
	};
	compile.toString = () => caller.toString() + KEY_MARK;
	added.add(compile);
	return compile;
}

/** The program key of a caller that makes its own (`caller`), with the mark while the code of the fade is on the material. */
function markedKey(caller) {
	const key = function () {
		return caller.call(this) + (added.has(this.onBeforeCompile) ? KEY_MARK : '');
	};
	added.add(key);
	return key;
}

/**
 * Makes `material` draw with the code of the fade: its onBeforeCompile calls the caller's and then adds the code,
 * and its program key is the caller's with a mark. Done once for a material, and again when the caller has replaced one of the
 * two functions (by a new one, one that calls the viewer's, or the one of another material): the
 * material is compiled again then, and not otherwise.
 */
export function hookMaterial(material) {
	if (!canFade(material)) return;
	if (!added.has(material.onBeforeCompile)) material.onBeforeCompile = withFade(material.onBeforeCompile);
	const key = material.customProgramCacheKey;
	// The key of three.js itself is the text of onBeforeCompile
	if (key !== Material.prototype.customProgramCacheKey && !added.has(key)) material.customProgramCacheKey = markedKey(key);

	const { onBeforeCompile, customProgramCacheKey } = material;
	const last = compiled.get(material);
	if (last && last.onBeforeCompile === onBeforeCompile && last.customProgramCacheKey === customProgramCacheKey) return;
	compiled.set(material, { onBeforeCompile, customProgramCacheKey });
	material.needsUpdate = true;
}

const locations = new WeakMap(); // program -> { fade, child }, or null when it has no such uniforms

/** The locations of the two uniforms in `program`, or null when it has not got them (it draws with a fade of 0). */
export function fadeUniformLocations(gl, program) {
	if (!program || typeof program !== 'object') return null;
	let found = locations.get(program);
	if (found === undefined) {
		const fade = gl.getUniformLocation(program, FADE);
		const child = gl.getUniformLocation(program, FADE_CHILD);
		found = fade != null && child != null ? { fade, child } : null;
		locations.set(program, found);
	}
	return found;
}
