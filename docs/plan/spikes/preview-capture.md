# Spike: capturing the 3D view and the G-code preview

Question: how do `render.model` and `render.preview` get a PNG of a canvas, at a size the agent asks
for, without disturbing what the user sees?

## Constraints found in the source

- `GLCanvas3D::_render_frame` returns early when the canvas is not shown on screen, draws the scene
  only when it is dirty (`_can_reuse_cached_scene`), skips the swap when the overlay signature equals
  `m_presented_signature`, and draws ImGui overlays (legend, sliders, toolbars, notifications) on top
  of the scene.
- The scene itself is drawn by the private `_render_scene(camera, size)`, which ends by capturing the
  frame into `m_scene_cache`. The passes inside it that use their own framebuffers (FXAA, SSAO, the
  scene cache) save and restore the bound framebuffer (`GLTexture::copy_from_framebuffer`), so the
  scene can be drawn into a framebuffer object.
- `GCodeViewer` reads the plater camera (`wxGetApp().plater()->get_camera()`), not a camera argument,
  so a separate `Camera` object would frame the bed and the toolpaths differently.
- The existing thumbnail renderers (`render_thumbnail_framebuffer`) draw model volumes only, not
  toolpaths; the calibration toolpath thumbnail in `GCodeViewer.hpp` is commented out.

## Options

- **Front-buffer readback** after `render()`: no new API, but the image is the canvas size, includes
  every overlay, and on a real desktop an occluded window's front buffer has undefined pixels.
- **FBO capture through one new `GLCanvas3D` method** (chosen): any size up to 2048 x 2048, no
  overlays, works with the window covered, and the user's screen is not redrawn.

## Result

`GLCanvas3D::render_offscreen(w, h, rgba)` is declared in `GLCanvas3D.hpp` and defined in
`src/aislicer/render/CanvasCapture.cpp` (a member defined outside upstream sources). It checks the
same preconditions as `_render_frame`, binds a `w x h` RGBA8 + depth-stencil framebuffer, sets the
plater camera's viewport to it, calls `_render_scene`, reads the pixels and unbinds. Afterwards it
invalidates `m_scene_cache`, resets `m_presented_signature` and marks the canvas dirty, so the next
on-screen frame is drawn fresh instead of reusing the offscreen capture.

The tools (`src/aislicer/tools/RenderTools.cpp`) around it:

1. Select the needed tab (Prepare or Preview, through `MainFrame::select_tab` as a click would, so
   the tab bar and the canvas stay in step) in one UI call and draw in a second: the tab posts the
   canvas switch to the Plater, and the canvas must be shown to have a GL surface. The user's tab is
   selected again afterwards.
2. Save the plater camera, select the preset view, set the viewport to the image size, zoom to the
   plate's objects (`render.model`) or the toolpaths' bounding box (`render.preview`), draw, restore
   the camera.
3. For the preview, save and restore the view type and the visible layer range
   (`GCodeViewer::set_layers_z_range` also moves the GUI slider's range).
4. Encode with `GCodeThumbnails::compress_thumbnail` (PNG, rows bottom-up as read).

The preview needs toolpaths in the `GCodeViewer` (`has_data()`), which the Plater loads after slicing
while the preview tab is shown; `slice.start` switches to it as the Slice button does. Without data
the tool returns `PRECONDITION_FAILED`.

## Verified

Under Xvfb with Mesa llvmpipe (GL core profile), in the M1 end-to-end scenario
(`tests/aislicer-e2e`): a 20 mm cube sliced at 0.28 mm gives 72 layers. `render.preview` of layers
1-10 from the top (800 x 600) shows only the first 2.72 mm of toolpaths, all 72 layers render a
different picture, and `render.model` (iso, 1024 x 768) shows the cube on the bed. Each capture
takes 0.1-0.4 s. Afterwards the window still shows the user's camera and tab, with the tab bar and
the canvas in step, and no dialog was shown.
