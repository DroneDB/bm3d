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

/** Adds the code of the fade to the shader that three.js is about to compile (`shader` of onBeforeCompile). */
export function addFade(shader) {
	if (!MAIN.test(shader.fragmentShader)) return;
	let code = shader.fragmentShader;
	if (code.includes(DITHERING)) code = code.replace(DITHERING, () => `${DITHERING}\n${DISCARD}`);
	else code = code.replace(MAIN, (main) => `${main}\n${DISCARD}`);
	shader.fragmentShader = code.replace(MAIN, (main) => `${DECLARATIONS}${main}`);
	shader.uniforms[FADE] = { value: 1 };
	shader.uniforms[FADE_CHILD] = { value: 0 };
}

const hooks = new WeakMap(); // material -> the onBeforeCompile the viewer put on it

/** Whether the viewer can add the fade to `material`: it is one of three.js's own, with a shader it can change. */
export function canFade(material) {
	return Boolean(material) && material.isMaterial === true && !material.isShaderMaterial && typeof material.onBeforeCompile === 'function';
}

/**
 * Makes `material` draw with the fade code: its onBeforeCompile calls the caller's and then adds the code,
 * and the key that tells three.js which programs are the same is the caller's with a mark added (three.js
 * takes the source of onBeforeCompile for it, which would be the same for every material the viewer hooks).
 * Done once for a material (and again if the caller replaced onBeforeCompile afterwards): the material is
 * compiled again then, and not otherwise.
 */
export function hookMaterial(material) {
	if (!canFade(material)) return;
	const hook = hooks.get(material);
	if (hook && hook === material.onBeforeCompile) return;

	const callerCompile = material.onBeforeCompile;
	const callerKey = material.customProgramCacheKey;
	const defaultKey = callerKey === Material.prototype.customProgramCacheKey;
	const callerCode = callerCompile.toString();
	const compile = function (shader, renderer) {
		callerCompile.call(this, shader, renderer);
		addFade(shader);
	};
	material.onBeforeCompile = compile;
	material.customProgramCacheKey = function () {
		return `${defaultKey ? callerCode : callerKey.call(this)}|bm3d-fade`;
	};
	hooks.set(material, compile);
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
