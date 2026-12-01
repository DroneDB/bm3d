// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Digipa
//
// The page of the fade tests. It draws one model with three.js and gives the test control of time and of
// the frames: the clock of the viewer is a number the test sets, a frame is drawn when the test says, and
// the test compares the pixels of the frames in the page (the canvas is read there: nothing is lost in a
// screenshot). The background is a colour no model has, so that a pixel that shows it is a hole.
//
// Query: model, material (auto, standard, custom, shader, transparent, hub), view (top or oblique), distance
// (of the camera, in radii), fade (ms), logdepth (1), host (update: draw in onUpdate, as the README says),
// box (1: a box in front of the model, drawn after it, with the material of the model).
//
// The model is drawn by the camera of a view: 'main', 'inset' (a camera of its own), or 'split' (an ArrayCamera, as
// a headset has: two cameras side by side in one frame).

export const BACKGROUND = [255, 0, 255];

export const FADE_PAGE = `<!doctype html>
<meta charset="utf-8">
<script type="importmap">{ "imports": { "three": "/three/three.module.js" } }</script>
<body style="margin:0"><script type="module">
import * as THREE from 'three';

const query = new URLSearchParams(location.search);
const state = (window.__state = { loaded: false, updates: 0, fadingFrames: 0, errors: [] });
const { Bm3dObject, setTargetError } = await import('/dist/bm3d-viewer.js');

const WIDTH = 400, HEIGHT = 300;
const renderer = new THREE.WebGLRenderer({ preserveDrawingBuffer: true, logarithmicDepthBuffer: query.get('logdepth') === '1' });
renderer.setSize(WIDTH, HEIGHT);
document.body.append(renderer.domElement);
const gl = renderer.getContext();
const scene = new THREE.Scene();
scene.background = new THREE.Color().setRGB(${BACKGROUND[0] / 255}, ${BACKGROUND[1] / 255}, ${BACKGROUND[2] / 255}, THREE.SRGBColorSpace);
scene.add(new THREE.AmbientLight(0xffffff, 1.2), new THREE.DirectionalLight(0xffffff, 2));
const perspective = (width) => new THREE.PerspectiveCamera(40, width / HEIGHT, 0.01, 100);
const half = (x) => Object.assign(perspective(WIDTH / 2), { viewport: new THREE.Vector4(x, 0, WIDTH / 2, HEIGHT) });
const eyes = [half(0), half(WIDTH / 2)];
const cameras = { main: perspective(WIDTH), inset: perspective(WIDTH), split: new THREE.ArrayCamera(eyes) };

const white = () => new THREE.DataTexture(new Uint8Array([255, 255, 255, 255]), 1, 1, THREE.RGBAFormat);
const placeholder = white();
placeholder.needsUpdate = true;
const materials = {
	auto: () => undefined,
	// a material of the caller, with a map for the textures of the nodes
	standard: () => new THREE.MeshStandardMaterial({ map: placeholder, side: THREE.DoubleSide, vertexColors: true }),
	// a material of the caller whose shader the caller changes
	custom: () => {
		const material = new THREE.MeshPhongMaterial({ map: placeholder, side: THREE.DoubleSide, vertexColors: true });
		material.onBeforeCompile = (shader) => {
			shader.fragmentShader = shader.fragmentShader.replace('#include <dithering_fragment>', '#include <dithering_fragment>\\n gl_FragColor.rgb *= vec3(1.0, 0.8, 0.6);');
		};
		return material;
	},
	transparent: () => new THREE.MeshBasicMaterial({ map: placeholder, side: THREE.DoubleSide, vertexColors: true, transparent: true }),
	shader: () => new THREE.ShaderMaterial({
		side: THREE.DoubleSide,
		vertexShader: 'varying vec3 vPosition; void main() { vPosition = position; gl_Position = projectionMatrix * modelViewMatrix * vec4(position, 1.0); }',
		fragmentShader: 'varying vec3 vPosition; void main() { gl_FragColor = vec4(fract(vPosition * 3.0), 1.0); }',
	}),
};
// For the passes of a post-processing: the scene with one material for everything
const overrides = {
	normal: new THREE.MeshNormalMaterial({ side: THREE.DoubleSide }),
	depth: new THREE.MeshDepthMaterial({ side: THREE.DoubleSide }),
	shader: materials.shader(),
};
const kind = query.get('material') || 'auto';
const hub = kind === 'hub';
const frame = (view = 'main', override = null) => {
	scene.overrideMaterial = override && overrides[override];
	renderer.render(scene, cameras[view]);
	scene.overrideMaterial = null;
	if (object && object.fading) state.fadingFrames++;
};
/** A callback that multiplies the colour by \`rgb\`, for onBeforeCompile. */
const tint = (rgb) => new Function('shader', 'shader.fragmentShader = shader.fragmentShader.replace("#include <dithering_fragment>", "#include <dithering_fragment>\\\\n gl_FragColor.rgb *= vec3(' + rgb + ');");');

const options = { onError: (error) => state.errors.push(String(error)) };
if (query.get('fade')) options.fade = Number(query.get('fade'));
const onUpdate = () => {
	state.updates++;
	if (query.get('host') === 'update') frame();
};
const object = new Bm3dObject(query.get('model'), (o) => {
	if (hub) o.material = materials.standard(); // as the Hub: a material of its own, set once the model has loaded
	if (query.get('box')) {
		// Another mesh with the material the model draws with: it is drawn right after the model and must not show a fade
		const { center, radius } = o.geometry.boundingSphere;
		const box = new THREE.Mesh(new THREE.BoxGeometry(radius * 0.1, radius * 0.1, radius * 0.1), o.material);
		box.position.set(center.x, center.y, center.z + radius * 0.5);
		box.renderOrder = 1;
		scene.add(box);
	}
	state.loaded = true;
}, onUpdate, renderer, hub ? undefined : materials[kind](), options);
scene.add(object);
const instance = () => object.geometry.instance;

const readPixels = () => {
	const canvas = document.createElement('canvas');
	canvas.width = WIDTH;
	canvas.height = HEIGHT;
	const context = canvas.getContext('2d');
	context.drawImage(renderer.domElement, 0, 0);
	return context.getImageData(0, 0, WIDTH, HEIGHT).data;
};
const isBackground = (data, i) => data[i] === ${BACKGROUND[0]} && data[i + 1] === ${BACKGROUND[1]} && data[i + 2] === ${BACKGROUND[2]};
const shots = {};
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

window.__fade = {
	object,
	/** Puts the camera of \`view\` at \`distance\` radii from the centre of the model, looking at it. */
	look(distance, view = 'main') {
		const { center, radius } = object.geometry.boundingSphere;
		if (view === 'split') {
			// one eye at the distance, the other one nearer: they need other nodes
			eyes.forEach((eye, i) => {
				eye.position.set(center.x + (i - 0.5) * 0.1 * radius, center.y, center.z + radius * distance / (i + 1));
				eye.updateMatrixWorld();
			});
			cameras.split.position.copy(eyes[0].position);
			cameras.split.updateMatrixWorld();
			cameras.split.projectionMatrix.copy(cameras.main.projectionMatrix);
			return;
		}
		const camera = cameras[view];
		if (query.get('view') === 'oblique') {
			camera.position.set(center.x + radius * 0.8 * distance / 2.5, center.y - radius * 2.2 * distance / 2.5, center.z + radius * 1.6 * distance / 2.5);
			camera.up.set(0, 0, 1);
		} else {
			camera.position.set(center.x, center.y, center.z + radius * distance);
			camera.up.set(0, 1, 0);
		}
		camera.lookAt(center);
		camera.updateMatrixWorld();
	},
	setFade: (ms) => { object.fade = ms; },
	targetError: (pixels) => setTargetError(gl, pixels),
	/**
	 * Draws one frame of \`view\` with the clock of the viewer at \`now\` ms (with the clock it has, when \`now\` is not given),
	 * with a material for the whole scene when \`override\` names one.
	 */
	frame(now, view, override) {
		if (now !== undefined) instance().clock = () => now;
		frame(view, override);
	},
	/** The material of the model gets callbacks, or is replaced by a clone, as an application does it. */
	materials: {
		tint: (material, rgb) => { material.onBeforeCompile = tint(rgb); material.needsUpdate = true; },
		chain: (material, rgb) => {
			const previous = material.onBeforeCompile;
			material.onBeforeCompile = (shader, gl) => { previous(shader, gl); tint(rgb)(shader); };
			material.customProgramCacheKey = () => rgb; // two callbacks of the same text that do not do the same
			material.needsUpdate = true;
		},
		clone: (material) => Object.assign(material.clone(), { onBeforeCompile: material.onBeforeCompile }),
	},
	/** Draws frames at \`now\` until the nodes the view needs are all on the GPU and nothing is loading. */
	async settle(now, views = ['main']) {
		let last = -1, stable = 0;
		for (let i = 0; i < 300 && stable < 5; i++) {
			views.forEach((view) => this.frame(now, view));
			await sleep(20);
			const ready = Array.from(instance().mesh.status).filter((s) => s === 1).length;
			stable = ready === last && instance().context.pending === 0 ? stable + 1 : 0;
			last = ready;
		}
		views.forEach((view) => this.frame(now, view));
		return last;
	},
	shot(name) { shots[name] = readPixels().slice(); },
	/** A hash of the bytes of a shot, to compare pages. */
	hash(name) {
		let hash = 2166136261;
		for (const byte of shots[name]) hash = Math.imul(hash ^ byte, 16777619) >>> 0;
		return hash;
	},
	/** The number of pixels that are not the background in a shot. */
	covered(name) {
		let count = 0;
		for (let i = 0; i < shots[name].length; i += 4) if (!isBackground(shots[name], i)) count++;
		return count;
	},
	/** The number of pixels that are not the same in two shots. */
	differing(a, b) {
		let count = 0;
		for (let i = 0; i < shots[a].length; i += 4) if (shots[a][i] !== shots[b][i] || shots[a][i + 1] !== shots[b][i + 1] || shots[a][i + 2] !== shots[b][i + 2]) count++;
		return count;
	},
	/** The pixels that show the background in \`frame\` though they are covered in \`before\` and in \`after\`. */
	holes(frameName, before, after) {
		let count = 0;
		for (let i = 0; i < shots[frameName].length; i += 4) {
			if (isBackground(shots[frameName], i) && !isBackground(shots[before], i) && !isBackground(shots[after], i)) count++;
		}
		return count;
	},
	/** The errors (in pixels) of the nodes the last frames looked at, largest first, for the nodes that were visited. */
	errors() {
		const { mesh } = instance();
		return Array.from(mesh.errors.subarray(0, mesh.sink)).map((error, id) => ({ id, error })).sort((a, b) => b.error - a.error);
	},
	/**
	 * The pixels where \`shot\` is not what a fade at \`value\` makes of the shots \`over\` (at the pixels whose threshold is below
	 * \`value\`) and \`under\` (at the others). \`matrix\` is the 8 x 8 matrix of the thresholds, rows from the bottom of the canvas up.
	 */
	pattern(name, over, under, value, matrix) {
		let wrong = 0;
		for (let row = 0; row < HEIGHT; row++) {
			for (let x = 0; x < WIDTH; x++) {
				const bottomUp = HEIGHT - 1 - row;
				const source = matrix[bottomUp % 8][x % 8] / 64 < value ? shots[over] : shots[under];
				const i = (row * WIDTH + x) * 4;
				if (shots[name][i] !== source[i] || shots[name][i + 1] !== source[i + 1] || shots[name][i + 2] !== source[i + 2]) wrong++;
			}
		}
		return wrong;
	},
	/** The number of pixels that are not the same in two shots, in the rectangle from (x0, y0) to (x1, y1), the top left of the canvas first. */
	differingIn(a, b, x0, y0, x1, y1) {
		let count = 0;
		for (let y = y0; y < y1; y++) {
			for (let x = x0; x < x1; x++) {
				const i = (y * WIDTH + x) * 4;
				if (shots[a][i] !== shots[b][i] || shots[a][i + 1] !== shots[b][i + 1] || shots[a][i + 2] !== shots[b][i + 2]) count++;
			}
		}
		return count;
	},
	selected: () => Array.from(instance().selected || []),
	/** The clock of the viewer goes back to the page's. */
	useRealClock() {
		instance().clock = () => performance.now();
	},
	dispose: () => object.dispose(),
	fading: () => object.fading,
	hasFadeUniforms: () => instance().fadeUniforms !== null,
	pending: () => instance().context.pending,
	updates: () => state.updates,
	/** The frames that were drawn while the model fades. */
	fadingFrames: () => state.fadingFrames,
	glError: () => gl.getError(),
	sleep,
};
</script>`;
