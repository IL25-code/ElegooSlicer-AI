// SPDX-License-Identifier: AGPL-3.0-only
// GLCanvas3D::render_offscreen, the one capture method AISlicer adds to the canvas
// (docs/plan/spikes/preview-capture.md). It is a member so it can reuse the private _render_scene();
// the body lives here to keep the upstream diff to one declaration.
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

bool GLCanvas3D::render_offscreen(unsigned int w, unsigned int h, std::vector<unsigned char>& rgba)
{
    if (m_canvas == nullptr || m_in_render || w == 0 || h == 0)
        return false;
    // The same preconditions _render_frame() checks before drawing.
    if (!_is_shown_on_screen() || !_set_current() || !wxGetApp().init_opengl() || (!is_initialized() && !init()) ||
        !m_bed.build_volume().valid())
        return false;

    m_in_render = true;
    ++s_frames_in_progress;
    Slic3r::ScopeGuard in_render_guard([this]() {
        m_in_render = false;
        --s_frames_in_progress;
        // The scene cache now holds the offscreen frame and the screen shows an older one: draw anew.
        m_scene_cache.invalidate();
        m_presented_signature.reset();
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
        _render_scene(camera, Size(int(w), int(h), get_scale()));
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
