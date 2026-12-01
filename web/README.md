<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (C) 2026 Digipa -->

# bm3d-viewer

A [three.js](https://threejs.org) viewer for `.bm3d` models (the format is specified in
[docs/FORMAT.md](../docs/FORMAT.md)). It reads the small header and index of a file, then only the
nodes and textures the view needs, with HTTP Range requests, decodes them in a web worker
with a WebAssembly build of [corto](https://github.com/cnr-isti-vclab/corto), and draws them
refined as the camera comes closer. It derives from the JavaScript viewer of
[Nexus](https://github.com/cnr-isti-vclab/nexus) (see [NOTICE](NOTICE)).

The package is ES modules only. It is released as a tarball (`bm3d-viewer-<version>.tgz`) attached to
the GitHub release of bm3d, not on npm.

```
npm install three https://github.com/DroneDB/bm3d/releases/download/v1.0.0/bm3d-viewer-1.0.0.tgz
```

`three` (0.160 or later) is a peer dependency. The release lists the SHA-256 of the tarball in
`SHA256SUMS`.

## Use

```js
import * as THREE from 'three';
import { Bm3dObject } from 'bm3d-viewer';

const renderer = new THREE.WebGLRenderer();
const scene = new THREE.Scene();
scene.add(new THREE.AmbientLight(0xffffff, 1), new THREE.DirectionalLight(0xffffff, 2));
const camera = new THREE.PerspectiveCamera(40, innerWidth / innerHeight, 0.01, 1000);

const model = new Bm3dObject(
  'https://example.org/models/terrain.bm3d',
  (object) => {                    // the index has been read: the model can be framed
    const { center, radius } = object.geometry.boundingSphere;
    camera.position.set(center.x, center.y - 2 * radius, center.z + radius);
    camera.lookAt(center);
  },
  () => render(),                  // something changed (a node arrived): draw again
  renderer,
  undefined,                       // a material of your own, or undefined for the automatic one
  { decoderPath: '/assets/bm3d/', cache: true },
);
scene.add(model);

function render() { renderer.render(scene, camera); }
```

`Bm3dObject` is a `THREE.Mesh` with an empty placeholder geometry: its draw hook (`onAfterRender`)
chooses the nodes for the current camera, draws them with the shader program three.js chose for the
material, and asks for the nodes it lacks. Call `render()` again when `onUpdate` says a node has
arrived (or draw continuously). Without a `material`, the object makes a white Lambert material (basic
for a model without normals) that shows the vertex colours and the textures the file has, on both
sides of the triangles (`THREE.DoubleSide`): the winding of many meshes is not consistent, and an open
surface is seen from behind when the camera passes under it. A material of your own decides that with
its `side`.

While a node arrives the model does not pop: with the `fade` option (milliseconds) a node that replaces
patches of its parents appears pixel by pixel over that time (see [Fade](#fade-between-levels)).

A texture with an alpha channel cuts texels out (the leaves of a plant, a decal with holes: a material
with a mask in the model the file was built from). The material the object makes draws it with an
alpha test of `CUTOUT_ALPHA_TEST` (0.5, exported) once such a texture has arrived; it reads the vertex
colours as red, green and blue, so that the opacity of a material, which it does not blend, does not
cut the model out. `model.hasCutout` says whether a texture with a cutout has arrived: a material of
your own sets its `alphaTest` then. A viewer older than 1.1.3 draws such a model opaque.

`model.dispose()` frees what the model holds on the GPU. `model.flush()` drops the loaded nodes.
`model.computeBoundingBox()` gives the box around the finest nodes, and `raycast` works against the
coarsest level. `model.computePrincipalAxes()` gives the principal axes of the vertices of the coarsest
level once its node has arrived (`null` before; `onUpdate` says when): `{ center, axes, extents }`,
the axes as unit `[x, y, z]` from the longest extent to the shortest. The box and the bounding sphere
cannot tell a flat model (one quad, a planar drawing): its last extent is almost 0 and its last axis
is the normal of its plane, so a camera that frames it can look along that axis rather than along
the plane, where it sees nothing.

```js
const shape = model.computePrincipalAxes();
if (shape && shape.extents[2] < 0.02 * shape.extents[0]) {
  const [x, y, z] = shape.axes[2];
  // put the camera on the line through the centre along (x, y, z)
}
```

### Options (the sixth argument)

| Option | Meaning |
|---|---|
| `decoderPath` | The folder that holds `corto-worker.js` and `corto.wasm`, as a URL or a path (absolute, or relative to the page). Default: the folder the bundle was loaded from (found from `import.meta.url` when a decoder starts). The folder must be on the page's origin, since a worker cannot be started from another one. An application that bundles the viewer (webpack, Vite and the like copy the worker and the wasm file wherever they are told to, or not at all), or that serves them from elsewhere, sets it. |
| `cache` | `false` (default) or `true`: keep the index, the node payloads and the textures read from the server in IndexedDB, keyed by URL, format version and ETag of the file. A file whose server gives no readable ETag is not cached. A store of your own (see `src/cache.js`) can be passed instead of `true`. |
| `onError(error, node)` | Called when the model cannot be opened (no `node`), or when a node or texture fails (its number): a `Bm3dError`. Default: `console.error`. A node that fails is not asked for again (for good when its bytes are corrupt, after 10 seconds when the network failed). |
| `requestInit`, `fetch` | Options for every request (`credentials`, `headers`), or another `fetch`. |
| `fade` | Milliseconds a node takes to appear in place of the patches of its parents, by screen-door dithering (see [Fade](#fade-between-levels)). Default `0`: nodes appear at once, as in viewers before 1.4.0. A number of at least 0; anything else is `0`. `model.fade` reads and sets it at any time. |

`getTargetError(gl)`/`setTargetError(gl, pixels)` (default 2) and `getMaxCacheSize(gl)`/
`setMaxCacheSize(gl, bytes)` (default 512 MiB, an estimate of what the nodes occupy) tune the view
for all the models drawn on one WebGL context. A new target error applies to the next frame that is
drawn, without the camera moving.

### Requests

The viewer asks for a node as soon as the view needs it, the node with the largest error first, and keeps
at most 6 range requests for nodes open at the same time on one WebGL context (a browser keeps at most 6
connections to a host over HTTP/1.1, and the page makes other requests too). A node is one request when its
texture follows its payload in the file, as in the files bm3d 1.4.0 and later write: the viewer reads the payload,
the padding and the texture at once. In a file written by an older bm3d (all the payloads, then all the textures)
it is two, one for the geometry and one for the texture, as before; a texture that several nodes use is read once.
A node that needs two requests starts when two are free, and a request that is made again after a failure takes
a place like the others. The requests of a node that is dropped before it arrives are stopped; they count until
they are over. A view whose nodes waited for a place gets `onUpdate` when there is one, to draw again and ask for
them. The request for the header, the index and the metadata of a file are not counted.

With `cache: true` the cache keeps each payload and each texture under its own key, whichever way they were read: a
model that an older viewer stored is served from the cache without a request for a node, and so is a model that
this one stored.

### Fade between levels

With `fade` above 0 a node that has been loaded does not replace the patches of its parents at once: it appears over
`fade` milliseconds, in a pattern of pixels (the 8 x 8 Bayer matrix, repeated over the screen), while the patches of its
parents keep the other pixels. There is no blending, so no sorting and no change of the depth buffer, and a surface
has no hole while it changes (a node that appears while its parent is still appearing waits for it). A node
that stops being selected, or is dropped, goes at once, and one that comes back appears again. The nodes that are
drawn when `model.fade` is turned on stay as they are; those that are drawn later appear.

Each camera that draws the model (a split view, an inset, the eyes of a headset) has a fade of its own. A fade needs one
camera object for each view that stays: keep the camera from frame to frame, and do not move one camera between two
renders of a frame. (A single view may have a new camera in each frame: it starts from what the last one drew.) Views that
cannot be told from each other start the fade of each other's nodes again in each frame: after about 30 frames those nodes
are drawn without a fade.

The fade applies to the material the viewer makes, and to every material of three.js that you give it or set
on the object later (`MeshBasicMaterial`, `MeshStandardMaterial` and the others): the viewer adds a few lines to its
fragment shader with `onBeforeCompile`, after your own `onBeforeCompile`, and adds a mark to the key that
tells three.js which programs are the same (`customProgramCacheKey`, yours is kept), so the material is compiled
once more the first time the object draws with a `fade` above 0. You can replace or chain either function later, or copy
them to another material: the code is added once. The same goes for the `overrideMaterial` of a scene (a pass that
draws depths or normals). A `ShaderMaterial` or `RawShaderMaterial`, or a material whose two functions cannot be set (it
is frozen, or they are properties with a getter), is not changed: it draws as with a `fade` of 0, so a pass with one
shows the new nodes whole while the others still show a part of them. Once a fade is over every
material draws exactly as it does with a `fade` of 0.

While a fade is going on `onUpdate` is called for each frame (before the next one: draw again in it, and the fade
goes on), and `model.fading` is `true`: the last frame of a camera showed a fade that was not over, in one of its passes
at least. Nothing is called when it is over, or after `dispose()`. A camera that stops drawing the model in the
middle of a fade counts for one second more than the fade. An application that draws on every animation frame does not
need it.

### Metadata

```js
import { loadMetadata } from 'bm3d-viewer';
const metadata = await loadMetadata('https://example.org/models/terrain.bm3d');
// { generator: 'bm3d 1.2.0', buildOptions: {...}, source: { name, vertices, faces, bounds }, bm3dOrigin, ...extra keys }
```

`bm3dOrigin`, `[x, y, z]`, is there when the model was built around a point away from 0 (a projected
model, whose first vertex is far from 0): the position of a vertex in the input is the position of the
model plus the origin. The viewer draws the model around 0; a caller that places it in a map adds the
origin to the position of its object.

It reads the header and the metadata block only. The block is parsed only here; a file with a bad block
still opens.

### Errors

Every failure is a `Bm3dError` whose `code` is the name the format gives to it (`ErrorCode`):
`bad magic`, `unsupported version` (a newer format than this viewer reads: update the viewer),
`compression flag missing`, `out of range`, `bad index`, `value too large (JavaScript)` and the others of
section 11 of the format, and, found when a node or texture is used, `corrupt node` and `corrupt texture`.
`http error` is a failed request (a server that does not answer Range requests with `206` is refused), and
`decoder unavailable` a worker or `corto.wasm` that could not be started. `openBm3d(source)` and
`openUrl(url)` are exported for tools that read the format without drawing it.

## The server

The file is read with Range requests: the server answers `206` with `Content-Range`, and should send
`Accept-Ranges: bytes`, `Content-Length` and an `ETag`. For a file on another origin, the server
also needs CORS: `Access-Control-Allow-Origin`, `Access-Control-Allow-Headers: Range` (the request is
not simple) and `Access-Control-Expose-Headers: Content-Range, ETag`: the viewer needs the first to
learn the size of the file (without it, it asks with a HEAD request) and the second to cache it.
The MIME type of a `.bm3d` file is `application/vnd.dronedb.bm3d`.

## Files

`dist/` holds `bm3d-viewer.js` and `bm3d-viewer.min.js` (the same, minified),
`corto-worker.js` (a module worker) and `corto.wasm`. The two bundles import `three`, which the
application provides (`>= 0.160`; it is a peer dependency), and nothing else. `bm3d-viewer/corto-worker.js`
and `bm3d-viewer/corto.wasm` are exported so that a bundler can copy them.

## Build and test

```sh
cd web
npm ci
corto-wasm/docker-build.sh      # or, with emsdk (the version in corto-wasm/EMSDK_VERSION) active: corto-wasm/build.sh
npm run build                   # rollup: dist/
npm test                        # vitest, in node
npx playwright install chromium && npm run test:browser     # renders the fixtures in a headless Chromium
```

`corto.wasm` is built from `third_party/corto` (the patched copy bm3d builds its encoder from), with
the emsdk version pinned in `corto-wasm/EMSDK_VERSION`. The tests of the reader write their own files
from the specification (`tests/support/writer.js`), read the two fixtures of `tests/fixtures/`, and
every `.bm3d` file in `BM3D_GOLDEN_DIR` (by default `tests/golden/` of the repository) when it
exists.

## Licence

MIT (see [LICENSE](LICENSE) and [NOTICE](NOTICE)); the rest of the repository is GPL-3.0. three.js is not
part of the package.
