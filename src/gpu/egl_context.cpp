// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include "gpu/egl_context.h"

#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <sys/epoll.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <vector>
#include <wayland-egl.h>

#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"

#include "base/event_loop.h"
#include "gpu/gl_interface.h"
#include "gpu/program_cache.h"

namespace cutefish::ui::gpu {

// How long after the last frame a window counts as idle.
static constexpr auto kIdleDelay = std::chrono::seconds(5);

// One config with alpha serves every window: popups are translucent around
// their rounded body, and opaque windows say so with their opaque region.
static EGLConfig chooseConfig(EGLDisplay display, EGLint surfaceType, EGLint renderableType)
{
    const EGLint attributes[] = {
        EGL_SURFACE_TYPE, surfaceType,
        EGL_RENDERABLE_TYPE, renderableType,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_STENCIL_SIZE, 8,
        EGL_NONE,
    };
    EGLint count = 0;
    if (!eglChooseConfig(display, attributes, nullptr, 0, &count) || count == 0)
        return nullptr;

    std::vector<EGLConfig> configs(count);
    if (!eglChooseConfig(display, attributes, configs.data(), count, &count) || count == 0)
        return nullptr;
    configs.resize(count);
    for (EGLConfig config : configs) {
        EGLint alpha = 0;
        EGLint red = 0;
        eglGetConfigAttrib(display, config, EGL_ALPHA_SIZE, &alpha);
        eglGetConfigAttrib(display, config, EGL_RED_SIZE, &red);
        if (alpha == 8 && red == 8)
            return config;
    }
    return configs.front();
}

// The driver binds every context made current without a surface to one
// framebuffer shared by the process and copies its draw buffer into the
// context, so a desktop OpenGL context of another thread (which draws to the
// front by default) can leave ours drawing to a front buffer that is never
// shown. A window surface is bound back to its back buffer explicitly.
bool EglContext::bindDrawingToBack(EGLSurface surface)
{
    if (!eglMakeCurrent(m_display, surface, surface, m_context))
        return false;
    if (m_drawBuffers) {
        const GLenum back = GL_BACK;
        m_drawBuffers(1, &back);
    }
    return true;
}

std::unique_ptr<EglContext> EglContext::create(wl_display* display)
{
    std::unique_ptr<EglContext> context(new EglContext);
    if (!context->initialize(display))
        return nullptr;
    return context;
}

std::unique_ptr<EglContext> EglContext::createInBackground(wl_display* display, base::LoopHandle loop)
{
    std::unique_ptr<EglContext> context(new EglContext);
    EglContext* self = context.get();
    self->m_initializer = std::thread([self, display, loop = std::move(loop)] {
        self->m_initialized = self->initialize(display);
        // The context is made current again on the thread that draws.
        if (self->m_initialized)
            eglMakeCurrent(self->m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglReleaseThread();
        // The driver's reads queue events for the loop's thread, which may
        // already sleep: wake it to dispatch them.
        loop.post([] {});
    });
    return context;
}

void EglContext::finishInitialization() const
{
    m_initializer.join();
    if (!m_initialized)
        std::exit(1);
    eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context);
}

EGLContext EglContext::createNewestContext(EGLDisplay display, EGLint surfaceType, EGLConfig* config,
                                           EGLint* clientVersion)
{
    for (const EGLint version : {3, 2}) {
        EGLConfig candidate = chooseConfig(display, surfaceType,
                                           version == 3 ? EGL_OPENGL_ES3_BIT : EGL_OPENGL_ES2_BIT);
        if (!candidate)
            continue;
        const EGLint attributes[] = {EGL_CONTEXT_CLIENT_VERSION, version, EGL_NONE};
        EGLContext context = eglCreateContext(display, candidate, EGL_NO_CONTEXT, attributes);
        if (context != EGL_NO_CONTEXT) {
            *config = candidate;
            *clientVersion = version;
            return context;
        }
    }
    return EGL_NO_CONTEXT;
}

bool EglContext::initialize(wl_display* display)
{
    m_display = eglGetPlatformDisplay(EGL_PLATFORM_WAYLAND_KHR, display, nullptr);
    if (m_display == EGL_NO_DISPLAY || !eglInitialize(m_display, nullptr, nullptr)) {
        fprintf(stderr, "cutefish-toolkit: cannot initialise EGL\n");
        return false;
    }
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        fprintf(stderr, "cutefish-toolkit: cannot bind the GLES API\n");
        return false;
    }
    m_context = createNewestContext(m_display, EGL_WINDOW_BIT, &m_config, &m_clientVersion);
    if (m_context == EGL_NO_CONTEXT) {
        fprintf(stderr, "cutefish-toolkit: no usable GLES 3 or GLES 2 window config and context (RGBA8, stencil 8)\n");
        return false;
    }
    eglGetConfigAttrib(m_display, m_config, EGL_STENCIL_SIZE, &m_stencilBits);

    const char* extensions = eglQueryString(m_display, EGL_EXTENSIONS);
    const auto hasExtension = [extensions](const char* name) {
        return extensions && std::strstr(extensions, name);
    };
    m_hasBufferAge = hasExtension("EGL_EXT_buffer_age");
    if (hasExtension("EGL_KHR_swap_buffers_with_damage")) {
        m_swapBuffersWithDamage = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(
            eglGetProcAddress("eglSwapBuffersWithDamageKHR"));
    } else if (hasExtension("EGL_EXT_swap_buffers_with_damage")) {
        m_swapBuffersWithDamage = reinterpret_cast<PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC>(
            eglGetProcAddress("eglSwapBuffersWithDamageEXT"));
    }

    // Skia needs a current context to probe the driver; no window exists yet.
    if (!eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context)) {
        fprintf(stderr, "cutefish-toolkit: cannot make the GLES %d context current\n", m_clientVersion);
        return false;
    }
    const auto glString = [](GLenum name) {
        const GLubyte* value = glGetString(name);
        return std::string(value ? reinterpret_cast<const char*>(value) : "");
    };
    // Core GLES 2 cannot name the buffer it draws to.
    if (m_clientVersion >= 3)
        m_drawBuffers = glDrawBuffers;
    else if (glString(GL_EXTENSIONS).find("GL_EXT_draw_buffers") != std::string::npos)
        m_drawBuffers = reinterpret_cast<PFNGLDRAWBUFFERSEXTPROC>(eglGetProcAddress("glDrawBuffersEXT"));
    m_programCache = std::make_unique<ProgramCache>(glString(GL_VENDOR) + "\n" + glString(GL_RENDERER) + "\n"
                                                    + glString(GL_VERSION));
    GrContextOptions options;
    options.fPersistentCache = m_programCache.get();
    m_skiaContext = GrDirectContexts::MakeGL(makeGLInterface(), options);
    if (!m_skiaContext) {
        fprintf(stderr, "cutefish-toolkit: Skia cannot use the GLES context\n");
        return false;
    }
    return true;
}

EglContext::~EglContext()
{
    if (m_idleWatch)
        m_idleLoop->unwatch(m_idleWatch);
    if (m_idleFd >= 0)
        close(m_idleFd);
    if (m_initializer.joinable())
        m_initializer.join();
    if (m_skiaContext) {
        eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context);
        m_skiaContext->abandonContext();
        m_skiaContext.reset();
    }
    if (m_display != EGL_NO_DISPLAY) {
        eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (m_context != EGL_NO_CONTEXT)
            eglDestroyContext(m_display, m_context);
        eglTerminate(m_display);
    }
}

EGLSurface EglContext::createSurface(wl_egl_window* window)
{
    waitUntilReady();
    EGLSurface surface = eglCreatePlatformWindowSurface(m_display, m_config, window, nullptr);
    if (surface == EGL_NO_SURFACE) {
        fprintf(stderr, "cutefish-toolkit: cannot create an EGL window surface\n");
        return surface;
    }
    if (!bindDrawingToBack(surface)) {
        eglDestroySurface(m_display, surface);
        return EGL_NO_SURFACE;
    }
    eglSwapInterval(m_display, 0);
    return surface;
}

void EglContext::destroySurface(EGLSurface surface)
{
    if (surface == EGL_NO_SURFACE)
        return;
    if (eglGetCurrentSurface(EGL_DRAW) == surface)
        eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context);
    eglDestroySurface(m_display, surface);
}

bool EglContext::makeCurrent(EGLSurface surface)
{
    waitUntilReady();
    if (eglGetCurrentSurface(EGL_DRAW) == surface && eglGetCurrentContext() == m_context)
        return true;
    return bindDrawingToBack(surface);
}

int EglContext::bufferAge(EGLSurface surface) const
{
    EGLint age = 0;
    if (!m_hasBufferAge || !eglQuerySurface(m_display, surface, EGL_BUFFER_AGE_EXT, &age))
        return 0;
    return age;
}

void EglContext::armIdleTimer()
{
    if (!m_idleLoop) {
        m_idleLoop = base::EventLoop::current();
        if (!m_idleLoop)
            return;
        m_idleFd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (m_idleFd < 0)
            return;
        m_idleWatch = m_idleLoop->watch(m_idleFd, EPOLLIN, [this](uint32_t) {
            uint64_t expirations;
            if (read(m_idleFd, &expirations, sizeof(expirations)) <= 0)
                return;
            m_idleArmed = false;
            if (m_frames != m_framesWhenArmed) {
                armIdleTimer();
                return;
            }
            // Drawing frees most of what it allocates, and the allocator
            // keeps those pages until it is asked.
            malloc_trim(0);
        });
    }
    if (!m_idleWatch)
        return;
    itimerspec spec{};
    spec.it_value.tv_sec = kIdleDelay.count();
    timerfd_settime(m_idleFd, 0, &spec, nullptr);
    m_idleArmed = true;
    m_framesWhenArmed = m_frames;
}

bool EglContext::swapBuffers(EGLSurface surface, const std::vector<Rect>& damage, int height)
{
    ++m_frames;
    if (!m_idleArmed)
        armIdleTimer();
    if (!m_swapBuffersWithDamage || damage.empty())
        return eglSwapBuffers(m_display, surface);
    // EGL counts rows from the bottom.
    std::vector<EGLint> rects;
    rects.reserve(damage.size() * 4);
    for (const Rect& rect : damage) {
        rects.push_back(rect.x);
        rects.push_back(height - rect.y - rect.height);
        rects.push_back(rect.width);
        rects.push_back(rect.height);
    }
    return m_swapBuffersWithDamage(m_display, surface, rects.data(), EGLint(damage.size()));
}

} // namespace cutefish::ui::gpu
