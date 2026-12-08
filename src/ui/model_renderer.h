#pragma once
#ifndef GL_GLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES 1
#endif
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include "button_animation.h"
#include "touchpad_glow.h"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ct::ui {
GLuint model_shader(GLenum type, const char *source);

struct ModelRenderer {
    static constexpr int Size = 1024;
    ModelRenderer() = default;
    ModelRenderer(const ModelRenderer &) = delete;
    ModelRenderer &operator=(const ModelRenderer &) = delete;
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLSurface surface = EGL_NO_SURFACE;
    EGLContext context = EGL_NO_CONTEXT;
    GLuint program = 0, vao = 0, buffer = 0, indices = 0, depth = 0;
    GLuint texture = 0, framebuffer = 0;
    GLuint appearance_textures[2]{};
    GLsizei count = 0;
    bool current = false;
    bool stereo_canvas = false;
    ct::Point mesh_center{};
    float mesh_radius = 0;
    ButtonAnimation buttons;
    TouchpadGlow touchpads;
    Matrix frame_model{};
    GLint mvp_uniform = -1, model_uniform = -1, button_pose_uniform = -1;
    GLint pad_contact_uniform = -1;

    ~ModelRenderer();
    void initialize(const IndexedMesh &mesh, bool stereo = false,
                    const Surface *appearance = nullptr);
    void begin_frame(const Matrix &model);
    void render_eye(const Matrix &projection, const Matrix &view, int eye);
    void end_frame();
    void render(const Matrix &projection, const Matrix &view, const Matrix &model);
};
} // namespace ct::ui
