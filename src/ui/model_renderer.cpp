#include "model_renderer.h"

namespace ct::ui {
GLuint model_shader(GLenum type, const char *source) {
    const GLuint result = glCreateShader(type);
    glShaderSource(result, 1, &source, nullptr);
    glCompileShader(result);
    GLint status = 0;
    glGetShaderiv(result, GL_COMPILE_STATUS, &status);
    if (!status) {
        char log[2048]{};
        glGetShaderInfoLog(result, sizeof(log), nullptr, log);
        glDeleteShader(result);
        throw std::runtime_error(std::string("shader compilation: ") + log);
    }
    return result;
}

ModelRenderer::~ModelRenderer() {
    if (current) {
        glDeleteFramebuffers(1, &framebuffer);
        glDeleteRenderbuffers(1, &depth);
        glDeleteTextures(1, &texture);
        glDeleteTextures(2, appearance_textures);
        glDeleteBuffers(1, &buffer);
        glDeleteBuffers(1, &indices);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(program);
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (context != EGL_NO_CONTEXT)
        eglDestroyContext(display, context);
    if (surface != EGL_NO_SURFACE)
        eglDestroySurface(display, surface);
    if (display != EGL_NO_DISPLAY)
        eglTerminate(display);
    eglReleaseThread();
}

void ModelRenderer::initialize(const IndexedMesh &mesh, bool stereo, const Surface *appearance) {
    const auto &vertices = mesh.vertices;
    if (vertices.empty())
        throw std::runtime_error("controller mesh is empty");
    stereo_canvas = stereo;
    ct::Point lower{vertices.front().position[0], vertices.front().position[1],
                    vertices.front().position[2]},
        upper = lower;
    for (const auto &vertex : vertices)
        for (int i = 0; i < 3; ++i) {
            lower[i] = std::min(lower[i], vertex.position[i]);
            upper[i] = std::max(upper[i], vertex.position[i]);
        }
    for (int i = 0; i < 3; ++i)
        mesh_center[i] = (lower[i] + upper[i]) / 2;
    for (const auto &vertex : vertices) {
        float squared = 0;
        for (int i = 0; i < 3; ++i) {
            const auto delta = vertex.position[i] - mesh_center[i];
            squared += delta * delta;
        }
        mesh_radius = std::max(mesh_radius, std::sqrt(squared));
    }
    display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr) ||
        !eglBindAPI(EGL_OPENGL_API))
        throw std::runtime_error("surfaceless EGL OpenGL is unavailable");
    const EGLint attributes[] = {EGL_SURFACE_TYPE,
                                 EGL_PBUFFER_BIT,
                                 EGL_RENDERABLE_TYPE,
                                 EGL_OPENGL_BIT,
                                 EGL_RED_SIZE,
                                 8,
                                 EGL_GREEN_SIZE,
                                 8,
                                 EGL_BLUE_SIZE,
                                 8,
                                 EGL_ALPHA_SIZE,
                                 8,
                                 EGL_NONE};
    EGLConfig config{};
    EGLint found = 0;
    if (!eglChooseConfig(display, attributes, &config, 1, &found) || found != 1)
        throw std::runtime_error("no EGL RGBA configuration");
    const EGLint surface_attributes[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    surface = eglCreatePbufferSurface(display, config, surface_attributes);
    const EGLint context_attributes[] = {EGL_CONTEXT_MAJOR_VERSION,
                                         3,
                                         EGL_CONTEXT_MINOR_VERSION,
                                         3,
                                         EGL_CONTEXT_OPENGL_PROFILE_MASK,
                                         EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
                                         EGL_NONE};
    context = eglCreateContext(display, config, EGL_NO_CONTEXT, context_attributes);
    if (surface == EGL_NO_SURFACE || context == EGL_NO_CONTEXT ||
        !eglMakeCurrent(display, surface, surface, context))
        throw std::runtime_error("cannot create the off-screen OpenGL context");
    current = true;
    const char *vertex_source = R"(#version 330 core
            layout(location=0) in vec3 position;
            layout(location=1) in vec3 normal;
            layout(location=2) in vec2 coordinates;
            layout(location=3) in float part;
            layout(location=4) in float touchpad;
            uniform mat4 mvp;
            uniform mat4 model;
            uniform mat4 button_pose[20];
            out vec3 n;
            out vec3 p;
            out vec2 uv;
            out vec2 pad_surface;
            flat out int pad;
            void main() {
                mat4 component = button_pose[int(part)];
                vec4 vertex = component * vec4(position,1);
                gl_Position = mvp * vertex; n = mat3(model) * mat3(component) * normal;
                p = (model * vertex).xyz; uv = coordinates;
                pad_surface = position.xz; pad = int(touchpad);
            })";
    const char *fragment_source = R"(#version 330 core
            in vec3 n;
            in vec3 p;
            in vec2 uv;
            in vec2 pad_surface;
            flat in int pad;
            uniform bool has_appearance;
            uniform sampler2D base_color;
            uniform sampler2D normal_map;
            uniform mat3x2 pad_mapping[2];
            uniform vec4 pad_contact[2];
            out vec4 color;
            void main() {
                vec3 normal = normalize(n);
                vec3 linear;
                if (!has_appearance) {
                    float light = .3+.7*max(dot(normal,normalize(vec3(.4,.8,1))),0);
                    linear = vec3(.13320851,.17261063,.21763764)*pow(light,2.2);
                } else {
                    vec3 base = texture(base_color,uv).rgb;
                    vec3 detail = texture(normal_map,uv).rgb;
                    vec3 dp1=dFdx(p), dp2=dFdy(p); vec2 duv1=dFdx(uv), duv2=dFdy(uv);
                    float determinant=duv1.x*duv2.y-duv1.y*duv2.x;
                    if (abs(determinant)>1e-12) {
                        vec3 tangent=(dp1*duv2.y-dp2*duv1.y)/determinant;
                        tangent=normalize(tangent-normal*dot(normal,tangent));
                        vec3 bitangent=normalize(cross(normal,tangent));
                        if (dot(bitangent,(-dp1*duv2.x+dp2*duv1.x)/determinant)<0) bitangent=-bitangent;
                        normal=normalize(mat3(tangent,bitangent,normal)*(detail*2-1));
                    }
                    float light=.48+.28*max(dot(normal,normalize(vec3(-.3,.85,.4))),0)
                                   +.08*max(dot(normal,normalize(vec3(.8,.3,-.5))),0);
                    linear=base*light;
                }
                if (pad > 0) {
                    vec4 contact = pad_contact[pad-1];
                    if (contact.z > 0) {
                        vec2 center = pad_mapping[pad-1]*vec3(1,contact.xy);
                        vec2 delta = pad_surface-center;
                        float spot = exp(-3*dot(delta,delta)/(.006*.006));
                        const vec3 blue = vec3(.00658496,.35374098,1);
                        linear += blue*.10*smoothstep(0.,1.,contact.z)*spot;
                    }
                }
                color=vec4(pow(max(linear,vec3(0)),vec3(1/2.2)),1);
            })";
    const GLuint vertex_shader = model_shader(GL_VERTEX_SHADER, vertex_source);
    GLuint fragment_shader = 0;
    try {
        fragment_shader = model_shader(GL_FRAGMENT_SHADER, fragment_source);
    } catch (...) {
        glDeleteShader(vertex_shader);
        throw;
    }
    program = glCreateProgram();
    glAttachShader(program, vertex_shader);
    glAttachShader(program, fragment_shader);
    glLinkProgram(program);
    glDeleteShader(vertex_shader);
    glDeleteShader(fragment_shader);
    GLint status = 0;
    glGetProgramiv(program, GL_LINK_STATUS, &status);
    if (!status)
        throw std::runtime_error("model shader link failed");
    mvp_uniform = glGetUniformLocation(program, "mvp");
    model_uniform = glGetUniformLocation(program, "model");
    button_pose_uniform = glGetUniformLocation(program, "button_pose[0]");
    if (mvp_uniform < 0 || model_uniform < 0 || button_pose_uniform < 0)
        throw std::runtime_error("button animation uniform is unavailable");
    pad_contact_uniform = glGetUniformLocation(program, "pad_contact[0]");
    const auto pad_mapping_uniform = glGetUniformLocation(program, "pad_mapping[0]");
    if (pad_contact_uniform < 0 || pad_mapping_uniform < 0)
        throw std::runtime_error("touchpad glow uniforms are unavailable");
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferData(GL_ARRAY_BUFFER, vertices.size() * sizeof(Vertex), vertices.data(),
                 GL_STATIC_DRAW);
    count = static_cast<GLsizei>(vertices.size());
    if (!mesh.indices.empty()) {
        glGenBuffers(1, &indices);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, mesh.indices.size() * sizeof(uint16_t),
                     mesh.indices.data(), GL_STATIC_DRAW);
        count = static_cast<GLsizei>(mesh.indices.size());
    }
    for (GLuint i = 0; i < 2; ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                              reinterpret_cast<void *>(i == 0 ? offsetof(Vertex, position)
                                                              : offsetof(Vertex, normal)));
    }
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                          reinterpret_cast<void *>(offsetof(Vertex, uv)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 1, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(Vertex),
                          reinterpret_cast<void *>(offsetof(Vertex, part)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 1, GL_UNSIGNED_BYTE, GL_FALSE, sizeof(Vertex),
                          reinterpret_cast<void *>(offsetof(Vertex, touchpad)));
    glUseProgram(program);
    glUniformMatrix3x2fv(pad_mapping_uniform, buttons.pad_mapping.size(), GL_FALSE,
                         buttons.pad_mapping[0].data());
    glUniform1i(glGetUniformLocation(program, "has_appearance"), appearance != nullptr);
    if (appearance) {
        glGenTextures(2, appearance_textures);
        const std::vector<unsigned char> *images[2] = {&appearance->color, &appearance->normal};
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        for (int i = 0; i < 2; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, appearance_textures[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, i ? GL_RGB8 : GL_SRGB8, appearance->width,
                         appearance->height, 0, GL_RGB, GL_UNSIGNED_BYTE, images[i]->data());
            glGenerateMipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glUniform1i(glGetUniformLocation(program, i ? "normal_map" : "base_color"), i);
        }
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glActiveTexture(GL_TEXTURE0);
    }
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, stereo ? 2 * Size : Size, Size);
    glGenTextures(1, &texture);
    glGenFramebuffers(1, &framebuffer);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, stereo ? 2 * Size : Size, Size, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        glGetError() != GL_NO_ERROR)
        throw std::runtime_error("model framebuffer creation failed");
}

void ModelRenderer::begin_frame(const Matrix &model) {
    frame_model = model;
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUseProgram(program);
    glBindVertexArray(vao);
    for (int i = 0; i < 2; ++i)
        if (appearance_textures[i]) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, appearance_textures[i]);
        }
    glActiveTexture(GL_TEXTURE0);
    glUniformMatrix4fv(model_uniform, 1, GL_FALSE, model.data());
    glUniformMatrix4fv(button_pose_uniform, buttons.poses.size(), GL_FALSE,
                       buttons.poses[0].data());
    glUniform4fv(pad_contact_uniform, touchpads.contacts.size(), touchpads.contacts[0].data());
}

void ModelRenderer::render_eye(const Matrix &projection, const Matrix &view, int eye) {
    glViewport(stereo_canvas ? eye * Size : 0, 0, Size, Size);
    const auto mvp = multiply(projection, multiply(view, frame_model));
    glUniformMatrix4fv(mvp_uniform, 1, GL_FALSE, mvp.data());
    if (indices)
        glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, nullptr);
    else
        glDrawArrays(GL_TRIANGLES, 0, count);
}

void ModelRenderer::end_frame() {
    glFlush();
    if (glGetError() != GL_NO_ERROR)
        throw std::runtime_error("model drawing failed");
}

void ModelRenderer::render(const Matrix &projection, const Matrix &view, const Matrix &model) {
    begin_frame(model);
    render_eye(projection, view, 0);
    end_frame();
}
} // namespace ct::ui
