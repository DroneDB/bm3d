// SPDX-License-Identifier: MIT
//
// Derived from html/js/nexus.js of Nexus (https://github.com/cnr-isti-vclab/nexus, commit
// d805432), modified by Digipa for bm3d-viewer.
// Nexus: Copyright (c) 2012-2020, Visual Computing Lab, ISTI - CNR. All rights reserved.
// MIT licence; the licence text is in the LICENSE file of this package.

// A view of a model: where the camera is, which nodes it wants (the traversal), and the drawing
// of the nodes that are on the GPU.

import { getContext } from './context.js';
import { FadeViews } from './fade.js';
import { matInv, matMul } from './math.js';
import { PriorityQueue } from './priority-queue.js';
import { ABSENT, Bm3dMesh, READY } from './mesh.js';

const MAX_BLOCKED = 3; // nodes that cannot be drawn after which no more are selected
const DRAW_BUDGET = 5 * (1 << 20); // vertices (about) drawn in a frame
const FRAME_INTERVAL = 16; // ms between the updates of a fade where there is no requestAnimationFrame

/** Calls `callback` before the next frame (in a browser), or soon. */
function nextFrame(callback) {
	return typeof requestAnimationFrame === 'function' ? requestAnimationFrame(callback) : setTimeout(callback, FRAME_INTERVAL);
}

export class Instance {
	constructor(gl) {
		this.gl = gl;
		this.onLoad = () => {};
		this.onUpdate = null;
		this.onError = null;
		this.drawBudget = DRAW_BUDGET;
		// The locations of the attributes in the shader program, set by the host before render()
		this.attributes = { position: 0, normal: 1, color: 2, uv: 3, map: 0 };
		this.mesh = null;
		this.selected = null;
		this.visitQueue = null;
		this.nblocked = 0;
		this.sameResolution = false;
		this.currentResolution = 0;
		// The fade between levels (see fade.js): its duration in ms (0: none), the clock and the scheduler it uses
		// (a test replaces them), and the views of the cameras
		this.fade = 0;
		this.clock = () => performance.now();
		this.schedule = nextFrame;
		this.fadeValues = null; // per node, the values of the frame being drawn, or null when it is drawn without fade
		this.fadeUniforms = null; // the locations of the uniforms of the fade in the program of the host, set before render()
		this.fadeViews = new FadeViews();
		this.updateScheduled = false;
	}

	/** Opens the model at `url`; `onLoad` is called when its index is known, `onError` when it cannot be opened. */
	open(url, options = {}) {
		const t = this;
		t.context = getContext(t.gl);

		t.modelMatrix = new Float32Array(16);
		t.viewMatrix = new Float32Array(16);
		t.projectionMatrix = new Float32Array(16);
		t.modelView = new Float32Array(16);
		t.modelViewInv = new Float32Array(16);
		t.modelViewProj = new Float32Array(16);
		t.modelViewProjInv = new Float32Array(16);
		t.planes = new Float32Array(24);
		t.viewport = new Float32Array(4);
		t.viewpoint = new Float32Array(4);

		// Instances of the same model on the same context share it
		t.mesh = t.context.meshes.find((m) => m.url === url) || null;
		if (!t.mesh) {
			t.mesh = new Bm3dMesh(url, options);
			t.context.meshes.push(t.mesh);
		}
		const fail = (error) => {
			const index = t.context.meshes.indexOf(t.mesh);
			if (index >= 0) t.context.meshes.splice(index, 1);
			if (t.onError) t.onError(error);
			else console.error(`bm3d: ${url} cannot be opened:`, error);
		};
		t.mesh.users++;
		t.mesh.ready.then(() => t.onLoad(), fail);
	}

	/** Stops showing the model; the last instance to go frees the model's nodes. */
	close() {
		const t = this;
		if (!t.mesh) return;
		t.context.refused.delete(t);
		if (--t.mesh.users === 0) {
			if (t.mesh.isReady) t.mesh.flush(t.context);
			const index = t.context.meshes.indexOf(t.mesh);
			if (index >= 0) t.context.meshes.splice(index, 1);
		}
		t.mesh = null;
		t.fadeViews = new FadeViews();
		t.fadeValues = null;
	}

	/** Whether the last frame of a camera was drawn with a fade that is not over. */
	get fading() {
		return this.fade > 0 && this.fadeViews.isFading(this.clock());
	}

	get isReady() {
		return !!this.mesh && this.mesh.isReady;
	}

	get datasetRadius() {
		return this.isReady ? this.mesh.sphere.radius : 1.0;
	}

	get datasetCenter() {
		return this.isReady ? this.mesh.sphere.center : [0, 0, 0];
	}

	updateView(viewport, projection, modelView) {
		const t = this;

		for (let i = 0; i < 16; i++) {
			t.projectionMatrix[i] = projection[i];
			t.modelView[i] = modelView[i];
		}
		for (let i = 0; i < 4; i++) t.viewport[i] = viewport[i];

		matMul(t.projectionMatrix, t.modelView, t.modelViewProj);
		matInv(t.modelViewProj, t.modelViewProjInv);

		matInv(t.modelView, t.modelViewInv);
		t.viewpoint[0] = t.modelViewInv[12];
		t.viewpoint[1] = t.modelViewInv[13];
		t.viewpoint[2] = t.modelViewInv[14];
		t.viewpoint[3] = 1.0;

		const m = t.modelViewProj;
		const mi = t.modelViewProjInv;
		const p = t.planes;

		// frustum planes Ax + By + Cz + D = 0
		p[0] = m[0] + m[3]; p[1] = m[4] + m[7]; p[2] = m[8] + m[11]; p[3] = m[12] + m[15]; // left
		p[4] = -m[0] + m[3]; p[5] = -m[4] + m[7]; p[6] = -m[8] + m[11]; p[7] = -m[12] + m[15]; // right
		p[8] = m[1] + m[3]; p[9] = m[5] + m[7]; p[10] = m[9] + m[11]; p[11] = m[13] + m[15]; // bottom
		p[12] = -m[1] + m[3]; p[13] = -m[5] + m[7]; p[14] = -m[9] + m[11]; p[15] = -m[13] + m[15]; // top
		p[16] = -m[2] + m[3]; p[17] = -m[6] + m[7]; p[18] = -m[10] + m[11]; p[19] = -m[14] + m[15]; // near
		p[20] = -m[2] + m[3]; p[21] = -m[6] + m[7]; p[22] = -m[10] + m[11]; p[23] = -m[14] + m[15]; // far

		// normalise the planes to get also correct distances
		for (let i = 0; i < 24; i += 4) {
			const l = Math.sqrt(p[i] * p[i] + p[i + 1] * p[i + 1] + p[i + 2] * p[i + 2]);
			p[i] /= l; p[i + 1] /= l; p[i + 2] /= l; p[i + 3] /= l;
		}

		// the side is M'(1,0,0,1) - M'(-1,0,0,1), and they lie on the planes
		const r3 = mi[3] + mi[15];
		const r0 = (mi[0] + mi[12]) / r3;
		const r1 = (mi[1] + mi[13]) / r3;
		const r2 = (mi[2] + mi[14]) / r3;

		const l3 = -mi[3] + mi[15];
		const l0 = (-mi[0] + mi[12]) / l3 - r0;
		const l1 = (-mi[1] + mi[13]) / l3 - r1;
		const l2 = (-mi[2] + mi[14]) / l3 - r2;

		const side = Math.sqrt(l0 * l0 + l1 * l1 + l2 * l2);

		// the centre of the scene is M'*(0, 0, 0, 1)
		const c0 = mi[12] / mi[15] - t.viewpoint[0];
		const c1 = mi[13] / mi[15] - t.viewpoint[1];
		const c2 = mi[14] / mi[15] - t.viewpoint[2];
		const dist = Math.sqrt(c0 * c0 + c1 * c1 + c2 * c2);

		// The length of a pixel at distance 1, in the pixels of the viewport it is given
		const resolution = (2 * side / dist) / t.viewport[2];
		t.sameResolution = t.currentResolution === resolution;
		t.currentResolution = resolution;
	}

	traversal() {
		const t = this;
		const mesh = t.mesh;
		const n = mesh.nodeCount;

		if (t.sameResolution && t.selected !== null && t.currentError === t.context.currentError) {
			// Nothing to do when the view and the target error did not change, every node chosen is there
			// and none is waited for
			let allOk = true;
			for (let i = 0; i < n; i++) {
				if (t.selected[i] && mesh.status[i] === ABSENT) {
					allOk = false;
					break;
				}
			}
			if (allOk && !t.nblocked) return;
		}

		t.selected = new Uint8Array(n);
		t.visited = new Uint8Array(n);
		t.blocked = new Uint8Array(n);
		t.stranded = new Uint8Array(n);

		t.visitQueue = new PriorityQueue(n);
		for (let i = 0; i < mesh.rootCount; i++) t.insertNode(i);

		t.currentError = t.context.currentError;
		t.drawSize = 0;
		t.nblocked = 0;
		t.listed = 0;

		let wantedSize = 0; // what the nodes that are wanted and not here would add to drawSize
		while (t.visitQueue.size && t.nblocked < MAX_BLOCKED) {
			const error = t.visitQueue.error[0];
			const node = t.visitQueue.pop();
			t.listNode(node, error);
			const selected = t.expandNode(node, error);
			const blocked = t.blocked[node] || !selected;

			if (blocked) t.nblocked++;
			else t.selected[node] = 1;
			if (mesh.status[node] !== READY && !t.stranded[node]) wantedSize += t.sizeInDrawing(node);
			t.insertChildren(node, blocked);
		}
		t.listBeyond(wantedSize);
	}

	/**
	 * The selection stops at a few nodes that cannot be drawn. What can be loaded meanwhile is not limited by it: from
	 * there the nodes are only listed, in the same order, the largest error first (so a node comes after its
	 * parents), until there are enough candidates for one update of the cache. It stops also when the nodes that are
	 * drawn and those that are wanted fill the drawing (`wantedSize` is what the latter add to it so far): the rest
	 * could not be drawn. Nothing of the selection changes: not `selected`, nor `drawSize`, nor `nblocked`.
	 */
	listBeyond(wantedSize) {
		const t = this;
		const limit = t.context.limits.nodesPerUpdate;
		while (t.visitQueue.size && t.listed < limit && t.drawSize + wantedSize <= t.drawBudget) {
			const error = t.visitQueue.error[0];
			const node = t.visitQueue.pop();
			t.listNode(node, error);
			if (!t.stranded[node]) wantedSize += t.sizeInDrawing(node);
			t.insertChildren(node, true);
		}
	}

	/** Makes `node` a candidate for loading if it is wanted, absent and can be loaded, and there are not enough of them. */
	listNode(node, error) {
		const t = this;
		const { mesh } = t;
		if (mesh.status[node] !== ABSENT || t.stranded[node]) return;
		if (!mesh.isAvailable(node)) {
			// Nothing below a node that cannot be loaded can be drawn
			t.stranded[node] = 1;
			return;
		}
		if (t.listed >= t.context.limits.nodesPerUpdate) return;
		t.context.candidates.push({ id: node, instance: t, mesh, frame: t.context.frame, error });
		t.listed++;
	}

	insertNode(node) {
		const t = this;
		t.visited[node] = 1;

		const error = t.nodeError(node);
		if (node > 0 && error < t.currentError) return;

		const { errors, frames } = t.mesh;
		if (frames[node] !== t.context.frame || errors[node] < error) {
			errors[node] = error;
			frames[node] = t.context.frame;
		}
		t.visitQueue.push(node, error);
	}

	insertChildren(node, block) {
		const t = this;
		const { firstPatch, patches, sink } = t.mesh;
		for (let i = firstPatch[node]; i < firstPatch[node + 1]; ++i) {
			const child = patches[i * 3];
			if (child === sink) return;
			if (block) t.blocked[child] = 1;
			if (t.stranded[node]) t.stranded[child] = 1;
			if (!t.visited[child]) t.insertNode(child);
		}
	}

	expandNode(node, error) {
		const t = this;
		if (node > 0 && error < t.currentError) return false;
		if (t.drawSize > t.drawBudget) return false;
		if (t.mesh.status[node] !== READY) return false;

		t.drawSize += t.sizeInDrawing(node);
		return true;
	}

	/** What `node` adds to the vertices that are drawn, when it is selected. */
	sizeInDrawing(node) {
		const sp = this.mesh.spheres;
		const off = node * 5;
		// The expanded radius; half of the new faces are added (and the vertices are used, so twice the faces)
		return this.isVisible(sp[off], sp[off + 1], sp[off + 2], sp[off + 3]) ? this.mesh.vertexCounts[node] * 0.8 : 0;
	}

	/** The error of node `n` in pixels, as seen from the viewpoint; `tight` for the radius of its own geometry. */
	nodeError(n, tight) {
		const t = this;
		const spheres = t.mesh.spheres;
		const b = t.viewpoint;
		const off = n * 5;
		const cx = spheres[off];
		const cy = spheres[off + 1];
		const cz = spheres[off + 2];
		const r = tight ? spheres[off + 4] : spheres[off + 3];
		const d0 = b[0] - cx;
		const d1 = b[1] - cy;
		const d2 = b[2] - cz;
		let dist = Math.sqrt(d0 * d0 + d1 * d1 + d2 * d2) - r;
		if (dist < 0.1) dist = 0.1;

		// the resolution is how long a pixel is at distance 1
		let error = t.mesh.geometricError[n] / (t.currentResolution * dist);

		if (!t.isVisible(cx, cy, cz, spheres[off + 4])) error /= 1000.0;
		return error;
	}

	isVisible(x, y, z, r) {
		const p = this.planes;
		for (let i = 0; i < 24; i += 4) {
			if (p[i] * x + p[i + 1] * y + p[i + 2] * z + p[i + 3] + r < 0) return false; // the plane is ax+by+cz+d = 0
		}
		return true;
	}

	/**
	 * The values of the fade for this frame of `camera` (see fade.js). They are kept up to date whenever `fade` is on,
	 * also for a program that cannot show them, so that a material that gets the code later does not start a
	 * fade of the whole model; they are used to draw only for a program that has the uniforms.
	 */
	updateFade(camera) {
		const t = this;
		const shown = t.fadeUniforms !== null;
		const values = t.fadeViews.update(camera, t.mesh, t.selected, t.clock(), t.fade, shown);
		t.fadeValues = shown ? values : null;
	}

	/**
	 * While a fade is going on, `onUpdate` is called for every frame, before the next one is drawn: the host that
	 * draws when it is told to draws the next step. Never from inside render(): a host that draws at once
	 * in `onUpdate` would call render() again from it.
	 */
	scheduleUpdate() {
		const t = this;
		if (!t.fading || !t.onUpdate || t.updateScheduled) return;
		t.updateScheduled = true;
		t.schedule(() => {
			t.updateScheduled = false;
			// (not when the host has drawn the end of it meanwhile)
			if (t.mesh && t.onUpdate && t.fadeViews.unfinished.size > 0) t.onUpdate();
		});
	}

	renderNodes() {
		const t = this;
		const m = t.mesh;
		const gl = t.gl;
		const attr = t.attributes;
		const values = t.fadeValues;
		const uniforms = t.fadeUniforms;

		const vertexEnabled = gl.getVertexAttrib(attr.position, gl.VERTEX_ATTRIB_ARRAY_ENABLED);
		const normalEnabled = attr.normal >= 0 ? gl.getVertexAttrib(attr.normal, gl.VERTEX_ATTRIB_ARRAY_ENABLED) : false;
		const colorEnabled = attr.color >= 0 ? gl.getVertexAttrib(attr.color, gl.VERTEX_ATTRIB_ARRAY_ENABLED) : false;
		const uvEnabled = attr.uv >= 0 ? gl.getVertexAttrib(attr.uv, gl.VERTEX_ATTRIB_ARRAY_ENABLED) : false;

		let rendered = 0;
		let lastTexture = -1;
		// What the program of the host holds for the two uniforms of the fade: the neutral values, which it has
		// before the first draw call and gets back after the last one
		let fadeSet = 1;
		let childSet = 0;

		t.realError = 0.0;
		try {
			for (let n = 0; n < m.nodeCount; n++) {
				if (!t.selected[n]) continue;

				// The patches of node n are drawn at the pixels from the value of the child (0 when the child is not
				// selected) to its own value. Without a fade a patch is drawn when its child is not selected.
				const own = values ? values[n] : 1;
				const below = (child) => (t.selected[child] ? (values ? values[child] : 1) : 0);

				// A node whose patches are all drawn by their children has nothing to draw
				let skip = true;
				for (let p = m.firstPatch[n]; p < m.firstPatch[n + 1]; p++) {
					if (below(m.patches[p * 3]) < own) {
						skip = false;
						break;
					}
				}
				if (skip) continue;

				const sp = m.spheres;
				const off = n * 5;
				if (!t.isVisible(sp[off], sp[off + 1], sp[off + 2], sp[off + 4])) continue; // the tight radius

				t.realError = Math.max(t.nodeError(n, true), t.realError);

				gl.bindBuffer(gl.ARRAY_BUFFER, m.vbo[n]);
				gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ibo[n]);

				gl.vertexAttribPointer(attr.position, 3, gl.FLOAT, false, 12, 0);
				gl.enableVertexAttribArray(attr.position);

				// The vertex buffer holds the arrays one after the other (uploadNode)
				const nv = m.vertexCounts[n];
				let offset = nv * 12;
				if (m.hasUvs) {
					if (attr.uv >= 0) {
						gl.vertexAttribPointer(attr.uv, 2, gl.FLOAT, false, 8, offset);
						gl.enableVertexAttribArray(attr.uv);
					}
					offset += nv * 8;
				}
				if (m.hasColors) {
					if (attr.color >= 0) {
						gl.vertexAttribPointer(attr.color, 4, gl.UNSIGNED_BYTE, true, 4, offset);
						gl.enableVertexAttribArray(attr.color);
					}
					offset += nv * 4;
				}
				if (m.hasNormals && attr.normal >= 0) {
					gl.vertexAttribPointer(attr.normal, 3, gl.SHORT, true, 6, offset);
					gl.enableVertexAttribArray(attr.normal);
				}

				// Draw the triangle ranges of the patches that are drawn (some pixels of them, with a fade), joining
				// neighbouring ranges that are drawn alike
				const draw = (start, end, from) => {
					if (end <= start) return;
					if (m.hasUvs) {
						const texid = m.textureOf(n);
						if (texid !== lastTexture) {
							gl.activeTexture(gl.TEXTURE0 + attr.map);
							gl.bindTexture(gl.TEXTURE_2D, m.texids[texid]);
							lastTexture = texid;
						}
					}
					if (values && (own !== fadeSet || from !== childSet)) {
						gl.uniform1f(uniforms.fade, own);
						gl.uniform1f(uniforms.child, from);
						fadeSet = own;
						childSet = from;
					}
					gl.drawElements(gl.TRIANGLES, (end - start) * 3, gl.UNSIGNED_SHORT, start * 6);
					rendered += end - start;
				};
				let start = 0; // where the patch being looked at starts in the triangle list
				let runStart = 0;
				let runEnd = 0;
				let runFrom = 0;
				let running = false;
				for (let p = m.firstPatch[n]; p < m.firstPatch[n + 1]; ++p) {
					const from = below(m.patches[p * 3]);
					const end = m.patches[p * 3 + 1];
					if (from >= own) {
						// drawn by the child (or by a parent, for a node that is not drawn at this pixel yet)
						if (running) draw(runStart, runEnd, runFrom);
						running = false;
					} else if (running && from === runFrom) {
						runEnd = end;
					} else {
						if (running) draw(runStart, runEnd, runFrom);
						runStart = start;
						runEnd = end;
						runFrom = from;
						running = true;
					}
					start = end;
				}
				if (running) draw(runStart, runEnd, runFrom);
			}
		} finally {
			// The program of the host is used by other objects, and three.js believes it holds the values it sent
			if (fadeSet !== 1 || childSet !== 0) {
				gl.uniform1f(uniforms.fade, 1);
				gl.uniform1f(uniforms.child, 0);
			}
		}

		t.context.rendered += rendered;
		t.context.realError = Math.max(t.context.realError, t.realError);

		if (!vertexEnabled) gl.disableVertexAttribArray(attr.position);
		if (!normalEnabled && attr.normal >= 0) gl.disableVertexAttribArray(attr.normal);
		if (!colorEnabled && attr.color >= 0) gl.disableVertexAttribArray(attr.color);
		if (!uvEnabled && attr.uv >= 0) gl.disableVertexAttribArray(attr.uv);

		gl.bindBuffer(gl.ARRAY_BUFFER, null);
		gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, null);
	}

	/** Draws the view that updateView set; `camera` is the object that tells the views of the model from each other. */
	render(camera = this) {
		if (!this.isReady) return;
		this.traversal();
		this.updateFade(camera);
		this.renderNodes();
		this.scheduleUpdate();
	}
}
