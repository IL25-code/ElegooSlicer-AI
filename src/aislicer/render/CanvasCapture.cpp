// SPDX-License-Identifier: AGPL-3.0-only
// GLCanvas3D::render_offscreen, the one capture method AISlicer adds to the canvas
// (docs/plan/spikes/preview-capture.md). It is a member so it can call the private _render_* passes;
// the body lives here to keep the upstream diff to one declaration. ElegooSlicer's render() has no
// separate _render_scene(), so the scene part of render() is repeated below (without picking,
// overlays, SSAO and FXAA): keep it in step with GLCanvas3D::render().
// Synced with GLCanvas3D::render() body hash: f17c305e4569 (ElegooSlicer 1.5.3.5; scripts/check_upstream_hooks.py
// fails when render() changes, docs/plan/upstream-merge.md says what to compare).
#include <cstddef>
#include <slic3r/GUI/GLCanvas3D.hpp>

#include <libslic3r/Utils.hpp>
#include <slic3r/GUI/3DScene.hpp>
#include <slic3r/GUI/Camera.hpp>
#include <slic3r/GUI/GUI_App.hpp>
#include <slic3r/GUI/Plater.hpp>

#include <glad/gl.h>
#include <wx/glcanvas.h>

#include <vector>

namespace Slic3r::GUI {

// The scene passes of GLCanvas3D::render() (ElegooSlicer 1.5.3), in its order.
void GLCanvas3D::render_scene_for_capture(const Camera& camera, const Size& cnv_size)
{
    glsafe(::glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT));
    _render_background();

    bool                   only_current = false, only_body = false, no_partplate = false;
    bool                   show_grid    = true;
    GLGizmosManager::EType gizmo_type   = m_gizmos.get_current_type();
    if (!m_main_toolbar.is_enabled())
        only_current = true;
    else if (gizmo_type == GLGizmosManager::FdmSupports || gizmo_type == GLGizmosManager::Seam ||
             gizmo_type == GLGizmosManager::MmSegmentation || gizmo_type == GLGizmosManager::FuzzySkin)
        no_partplate = true;
    else if (gizmo_type == GLGizmosManager::BrimEars && !camera.is_looking_downward())
        show_grid = false;

    const int hover_id = m_hover_plate_idxs.size() > 0 ? m_hover_plate_idxs.front() : -1;
    if (m_canvas_type == ECanvasType::CanvasView3D) {
        if (!no_partplate) {
            _render_bed(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), m_show_world_axes);
            _render_platelist(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), only_current, only_body,
                              hover_id, true, show_grid);
        }
        _render_cast_shadows_on_plate(camera.get_view_matrix(), camera.get_projection_matrix());
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_sla_slices();
        _render_selection();
        _render_objects(GLVolumeCollection::ERenderType::Transparent, !m_gizmos.is_running());
    } else if (m_canvas_type == ECanvasType::CanvasPreview && m_render_preview) {
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_sla_slices();
        _render_selection();
        _render_bed(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), m_show_world_axes);
        _render_platelist(camera.get_view_matrix(), camera.get_projection_matrix(), !camera.is_looking_downward(), only_current, true, hover_id);
        _render_gcode(cnv_size.get_width(), cnv_size.get_height());
    } else if (m_canvas_type == ECanvasType::CanvasAssembleView) {
        _render_objects(GLVolumeCollection::ERenderType::Opaque, !m_gizmos.is_running());
        _render_selection();
        _render_plane();
        _render_objects(GLVolumeCollection::ERenderType::Transparent, !m_gizmos.is_running());
    }
    _render_sequential_clearance();
    _render_selection_sidebar_hints();
    _render_current_gizmo();
}

bool GLCanvas3D::render_offscreen(unsigned int w, unsigned int h, std::vector<unsigned char>& rgba)
{
    if (m_canvas == nullptr || m_in_render || w == 0 || h == 0)
        return false;
    // The same preconditions _render_frame() checks before drawing.
    if (!_is_shown_on_screen() || !_set_current() || !wxGetApp().init_opengl() || (!is_initialized() && !init()) ||
        !m_bed.build_volume().valid())
        return false;

    m_in_render = true;
    Slic3r::ScopeGuard in_render_guard([this]() {
        m_in_render = false;
        // The camera viewport is the capture's now: draw the screen anew.
        m_dirty = true;
    });

    GLuint fbo = 0, color = 0, depth = 0;
    glsafe(::glGenFramebuffers(1, &fbo));
    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, fbo));
    glsafe(::glGenRenderbuffers(1, &color));
    glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, color));
    glsafe(::glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, w, h));
    glsafe(::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color));
    glsafe(::glGenRenderbuffers(1, &depth));
    glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, depth));
    glsafe(::glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h));
    glsafe(::glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth));
    const GLenum draw_buffers[] = {GL_COLOR_ATTACHMENT0};
    glsafe(::glDrawBuffers(1, draw_buffers));

    const bool complete = ::glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        // The toolpath renderer reads the plater camera, not an argument, so the capture uses it too.
        Camera& camera = wxGetApp().plater()->get_camera();
        camera.set_viewport(0, 0, w, h);
        camera.apply_viewport();
        camera.apply_projection(_max_bounding_box(true, true, true));
        render_scene_for_capture(camera, Size(int(w), int(h), get_scale()));
        rgba.assign(size_t(w) * h * 4, 0);
        glsafe(::glPixelStorei(GL_PACK_ALIGNMENT, 1));
        glsafe(::glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data()));
    }

    glsafe(::glBindFramebuffer(GL_FRAMEBUFFER, 0));
    glsafe(::glBindRenderbuffer(GL_RENDERBUFFER, 0));
    glsafe(::glDeleteRenderbuffers(1, &depth));
    glsafe(::glDeleteRenderbuffers(1, &color));
    glsafe(::glDeleteFramebuffers(1, &fbo));
    return complete;
}

} // namespace Slic3r::GUI
