// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The same model in the other layout of the data area, or with other textures: a file of real nodes (a fixture,
// whose payloads the decoder reads) written again with the textures after their nodes, or all at the end.

import { openBm3d } from '../../src/format.js';
import { bufferSource } from '../../src/source.js';
import { buildBm3d } from './writer.js';

const NO_TEXTURE = 0xffffffff;

/** The bytes of texture `i` of the file `bytes`, whose index is `index`. */
export function textureBytes(bytes, index, i) {
	const { offset, length } = index.textures;
	return bytes.slice(offset[i], offset[i] + length[i]);
}

/**
 * The file `bytes` with its data area in `layout` (LAYOUT of writer.js), and each texture replaced by what
 * `retexture` gives for its bytes and number; everything else is as it was.
 */
export async function relayout(bytes, layout, retexture = (texture) => texture) {
	const index = await openBm3d(bufferSource(bytes));
	const { nodes, patches, sink } = index;
	const nodeSpecs = [];
	for (let i = 0; i < sink; i++) {
		const first = nodes.firstPatch[i];
		const last = nodes.firstPatch[i + 1];
		const nodePatches = [];
		for (let p = first; p < last; p++) {
			const texture = patches[p * 3 + 2];
			nodePatches.push({ node: patches[p * 3] === sink ? -1 : patches[p * 3], triangleOffset: patches[p * 3 + 1], texture: texture === NO_TEXTURE ? undefined : texture });
		}
		nodeSpecs.push({
			payload: bytes.slice(nodes.payloadOffset[i], nodes.payloadOffset[i] + nodes.payloadLength[i]),
			error: nodes.error[i],
			vertexCount: nodes.vertexCount[i],
			faceCount: nodes.faceCount[i],
			cone: Array.from(nodes.cone.subarray(i * 4, i * 4 + 4)),
			sphere: Array.from(nodes.spheres.subarray(i * 5, i * 5 + 4)),
			tightRadius: nodes.spheres[i * 5 + 4],
			patches: nodePatches,
		});
	}
	return buildBm3d({
		nodes: nodeSpecs,
		textures: Array.from(index.textures.offset, (_, i) => retexture(textureBytes(bytes, index, i), i)),
		normals: index.hasNormals,
		colors: index.hasColors,
		sphere: index.sphere,
		metadata: bytes.slice(index.metadataOffset, index.metadataOffset + index.metadataLength),
		layout,
	});
}
