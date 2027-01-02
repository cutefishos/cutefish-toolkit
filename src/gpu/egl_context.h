// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <memory>
#include <thread>
#include <vector>

#include "include/core/SkRefCnt.h"

#include "ui/geometry.h"

class GrDirectContext;
struct wl_display;
struct wl_egl_window;

namespace cutefish::base {
class EventLoop;
class LoopHandle;
}

namespace cutefish::ui::gpu {

class ProgramCache;

// One GLES context and its Skia context, shared by every window. Windows
// make their own EGL surface current before drawing.
class EglContext
{
public:
    static std::unique_ptr<EglContext> create(wl_display* display);
    // Loads the driver and probes it on a thread of its own while the caller
    // goes on; the first call that needs the context waits for it there, and
    // exits the process when there is none.
    static std::unique_ptr<EglContext> createInBackground(wl_display* display, base::LoopHandle loop);
    // A GLES 3 context, or a GLES 2 one where the driver has no GLES 3, with
    // the config and the version it was made for.
    static EGLContext createNewestContext(EGLDisplay display, EGLint surfaceType, EGLConfig* config,
                                          EGLint* clientVersion);
    ~EglContext();

    EglContext(const EglContext&) = delete;
    EglContext& operator=(const EglContext&) = delete;

    GrDirectContext* skiaContext() const
    {
        waitUntilReady();
        return m_skiaContext.get();
    }
    EGLDisplay display() const
    {
        waitUntilReady();
        return m_display;
    }
    EGLConfig config() const
    {
        waitUntilReady();
        return m_config;
    }
    // The GLES major version of the context, 3 or 2; the config may take no
    // newer one.
    EGLint clientVersion() const
    {
        waitUntilReady();
        return m_clientVersion;
    }
    int stencilBits() const
    {
        waitUntilReady();
        return m_stencilBits;
    }

    // Swaps never wait for a frame callback: windows pace themselves.
    EGLSurface createSurface(wl_egl_window* window);
    void destroySurface(EGLSurface surface);
    bool makeCurrent(EGLSurface surface);
    // How many frames ago the current back buffer was presented, 0 when its
    // content is unknown.
    int bufferAge(EGLSurface surface) const;
    // The damage is in device pixels from the top left of a buffer this tall.
    bool swapBuffers(EGLSurface surface, const std::vector<Rect>& damage, int height);

private:
    EglContext() = default;

    bool initialize(wl_display* display);
    bool bindDrawingToBack(EGLSurface surface);
    void waitUntilReady() const
    {
        if (m_initializer.joinable())
            finishInitialization();
    }
    void finishInitialization() const;
    void armIdleTimer();

    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLConfig m_config = nullptr;
    EGLContext m_context = EGL_NO_CONTEXT;
    EGLint m_clientVersion = 0;
    void (*m_drawBuffers)(int count, const unsigned int* buffers) = nullptr;
    int m_stencilBits = 0;
    bool m_hasBufferAge = false;
    PFNEGLSWAPBUFFERSWITHDAMAGEKHRPROC m_swapBuffersWithDamage = nullptr;
    std::unique_ptr<ProgramCache> m_programCache;
    sk_sp<GrDirectContext> m_skiaContext;
    mutable std::thread m_initializer;
    bool m_initialized = false;
    // Armed by the first frame after a quiet spell, and checked when it
    // fires: a timer moved on every frame would cost a clock read in each
    // loop iteration.
    base::EventLoop* m_idleLoop = nullptr;
    int m_idleFd = -1;
    int m_idleWatch = 0;
    uint64_t m_frames = 0;
    uint64_t m_framesWhenArmed = 0;
    bool m_idleArmed = false;
};

} // namespace cutefish::ui::gpu
