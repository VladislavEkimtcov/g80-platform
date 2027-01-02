# Fast graphics on the 9.2" head unit (SGX535 & Cairo)

How to keep animated apps, visualizers, screensavers, and heavy raster views smooth and responsive on the 2015–2020 Genesis / G80 9.2-inch head unit (1280×720, Intel Atom + PowerVR SGX535 via EMGD).

> **Credit:** The GLES2 fill-rate measurements, low-res FBO pattern, and double-buffered strip-caching technique documented here were pioneered and published by **[OpenDH](https://github.com/Open-DH/OpenDH)** (see their [`screensavers/`](https://github.com/Open-DH/OpenDH/tree/main/screensavers) source and [`docs/COMPATIBILITY.md`](https://github.com/Open-DH/OpenDH/blob/main/docs/COMPATIBILITY.md)). Their screensaver source is licensed under **MPL-2.0**; if you implement these patterns in an MIT-licensed `g80-platform` or `g80-app-*` repository, write clean-room code rather than copying MPL-2.0 files.

---

## 1. Why this matters

Our existing platform and apps (`g80-platform`, `g80-app-surround`, `g80-app-diag`, etc.) draw on the CPU with **Cairo + X11/XShm**, which starts in milliseconds and is easy to test headless. CarPlay and Android Auto display video on the dedicated **EMGD hardware overlay plane**.

When an app *does* need per-frame shaders, particle effects, blurred ambient backdrops, or smoothly panning/rotating raster maps, the head unit's **PowerVR SGX535** is heavily **fill-rate limited** at 1280×720 — and QEMU's software GLES2 stand-in cannot predict real SGX535 frame times.

### Measured SGX535 baselines (from OpenDH)

OpenDH measured these unoptimized, **full-screen 1280×720** OpenGL ES 2.0 passes on a parked US 2015 Genesis DH (`--demo`, earlier builds *before* adding low-res FBOs and strip caching):

| Scene | What it draws | Measured FPS | Takeaway |
|---|---|---:|---|
| Space (`ss_space`) | Single-fetch opaque background pass + crisp stars/clock | **57 fps** | A full-screen opaque texture blit with no shader math is cheap |
| River (`ss_river`) | Opaque strip with two `exp()`s per pixel + 1,800 particles/lines | **24 fps** | Even modest per-pixel math across 1280×720 blows a 60 fps budget |
| Aurora (`ss_aurora`) | Three translucent curtains (~0.9–1.1× screen area) + sky + 600 stars | **13 fps** *(16 fps w/ 2 ribbons)* | One full-screen translucent layer costs **~9.4 ms** |
| Topo (`ss_topo`) | Opaque full-screen contour pass with 2 bilinear fetches per pixel + trail | **7.5 fps** *(~130 ms)* / **23 fps** *(half size)* | Heavy per-pixel shaders need downscaling **and** caching |

*Evidence note:* OpenDH added the low-res FBO and strip-cache optimizations below to their published source *after* those car runs. As of January 2027, the optimized builds have not yet been re-measured on a car.

---

## 2. Three core techniques

### Pattern A: Low-res FBO + single-fetch opaque blit + crisp overlay

Do not evaluate smooth gradients, noise, blur, glow, or translucent curtains at 1280×720.

1. Render the soft/costly layer into a small offscreen framebuffer object (FBO):
   - **1/8 scale** (`160×90`) for very smooth gradients/glows (OpenDH `ss_river` default `bgdiv=8` — **64× fewer fragments**).
   - **1/4 scale** (`320×180`) for soft translucent ribbons/aurora/clouds (OpenDH `ss_aurora` default `rdiv=4` — **16× fewer fragments**).
2. Bind the panel framebuffer (`0`) and blit the texture **opaque** with a single bilinear fetch and zero arithmetic:
   ```glsl
   // fragment shader: one fetch, no blending, no math
   precision mediump float;
   uniform sampler2D u_tex;
   varying vec2 v_uv;
   void main() {
       gl_FragColor = texture2D(u_tex, v_uv);
   }
   ```
3. Draw anything that needs sharp edges — particles, stars, silhouettes, UI chrome, gauges, and text — directly on the full **1280×720** framebuffer afterward.

> **Fallback:** If FBO creation or `glCheckFramebufferStatus` fails, fall back cleanly to drawing directly to the panel so the app still runs.

### Pattern B: Double-buffered time-sliced strip caching + affine UV reprojection

When a full-screen procedural or raster layer changes slowly (e.g., a scrolling topographic map, radar layer, or complex background) and is too slow even at reduced resolution, **amortize it across frames** while keeping motion smooth at full frame rate.

```mermaid
flowchart LR
    Back["Back FBO (1.2x panel @ 67% res)<br/>1/12 horizontal strip via glScissor<br/>camera frozen at start of build"] -->|swap when strip 12 finishes| Front["Front FBO (complete)"]
    Front -->|single-fetch opaque blit<br/>4 corners warped by affine camera delta| Panel["1280x720 Panel"]
    Overlay["Full-res crisp overlays<br/>(route, car mark, text, UI)"] --> Panel
```

Key details (matching OpenDH's `ss_topo` design):

1. **Overscan the cache slightly** (e.g., `MAP_K = 1.2×` panel width and height) at reduced resolution (e.g., `67%`, giving `~1029×578` for a 1280×720 panel) so panning, zooming, and slight rotation between refreshes don't expose empty edges.
2. **Ping-pong two FBOs** (`rt[0]`, `rt[1]`):
   - Snapshot the live camera `(x, y, heading, scale)` when `strip == 0`.
   - Each frame, bind the **back** FBO, enable `GL_SCISSOR_TEST`, and render **only one horizontal band** `[y0, y1)` out of `N` (e.g., `N = 12`).
   - Disable scissor and swap `front`/`back` when `strip == N`.
3. **Time-slice the very first build too.** A single frame that takes 130 ms delays reverse-camera detection, `HOME`, and hard-key handling. Leave the screen black (or show a cheap placeholder) for the first `N` frames rather than building the whole target in one shot.
4. **Warp the 4 corner UVs every frame.** Because 2D pan + rotate + uniform zoom is affine, computing the texture coordinates of the four screen corners relative to the frozen camera `cf` keeps motion silky-smooth at the full display rate while the cached raster updates every `N` frames:
   ```c
   // Map screen corner (px, py) in clip space [-1, 1] through live camera `now`
   // into world space, then back into cached camera `cf`'s texture space [0, 1].
   // Adjust `pivot_y` if the focal point is off-center (e.g., car marker at -0.45).
   static void corner_uv(cam_t now, cam_t cf, double aspect, double overscan,
                         double pivot_y, double px, double py, float uv[2]) {
       double cn = cos(now.hd), sn = sin(now.hd);
       double sx = px * aspect * now.scale;
       double sy = (py - pivot_y) * now.scale;
       double wx = sx * cn + sy * sn + now.x;
       double wy = -sx * sn + sy * cn + now.y;

       double dx = wx - cf.x, dy = wy - cf.y;
       double cc = cos(cf.hd), sc = sin(cf.hd);
       double qx = (dx * cc - dy * sc) / (cf.scale * aspect);
       double qy = (dx * sc + dy * cc) / cf.scale + pivot_y;

       uv[0] = (float)(qx / overscan * 0.5 + 0.5);
       uv[1] = (float)(qy / overscan * 0.5 + 0.5);
   }
   ```
5. **Draw dynamic overlays at full res** (route line, markers, labels, needles) after the blit.

### Pattern C: Runtime tuning knobs + real-car frame logging

Because host GPUs and QEMU software GLES2 do not reflect SGX535 fill rate:

- Log `fps`, `jank` count (frames over budget), and `worst_ms` periodically (e.g., every 5 s).
- Expose simple config or CLI knobs (divisor `bgdiv` / `rdiv`, cache scale `mapres`, strip count `mapstrips`, layer count) so one parked car run lets you dial in the quality/fps sweet spot without rebuilding.

---

## 3. Applying the same ideas to CPU / Cairo apps today

You don't need GLES2 to benefit from these exact rules in existing `g80-platform` / `g80-app-*` apps:

- **Low-res ambient backdrops (`g80-app-surround`, media views):** To tint or blur album art as a full-screen background, downsample and blur at `160×90` (64× fewer pixels than 1280×720), then upscale once per track change before compositing crisp covers and text via `XShmPutImage`.
- **Static cache + dirty-strip updates (`g80-app-diag`, dashboards):** Keep bezels, grids, and static backgrounds in an offscreen Cairo surface and redraw/upload only the changed vertical/horizontal strips (e.g., new graph column, moving meter needle, progress bar).
- **Time-slice expensive startup prep:** If a fullscreen app has to render or blur a large asset on entry, split it into chunks across ticks rather than blocking the event loop.

---

## 4. Cairo vs GLES2 & hand-over safety

- **Default to Cairo + XShm** for UI-heavy apps, menus, lists, and diagnostics (fast startup, tiny binaries, full headless testability).
- **Opt into GLES2** only for apps that genuinely need continuous shaders, particle fields, rotating/zooming raster layers, or high-fps visualizers.
- **Avoid full-screen translucent layers** on SGX535 — keep the base pass opaque and limit alpha blending to small, crisp overlays.
- **Never block the safety/hand-over loop:** check the reverse camera window (`AppCamera`), `HOME`, hard keys, and stop requests **between every frame**. If a single frame takes >30 ms, cut resolution or slice more strips.
- **Video overlay rule:** If an app ever shares the screen with a hardware-decoded video overlay, stop the decoder *before* unmapping its window — the overlay plane outlives X window visibility.
