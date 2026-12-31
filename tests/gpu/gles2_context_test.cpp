// SPDX-FileCopyrightText: 2026 Reion Wong <reionwong@gmail.com>
// SPDX-License-Identifier: BSD-3-Clause

#include <gtest/gtest.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <cstdlib>

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"

#include "gpu/egl_context.h"
#include "gpu/gl_interface.h"

using namespace cutefish::ui;

namespace {

// A driver limited to GLES 2, with no surface.
class Gles2Driver : public testing::Test
{
protected:
    void SetUp() override
    {
        setenv("MESA_GLES_VERSION_OVERRIDE", "2.0", 1);
        m_display = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
        ASSERT_NE(m_display, EGL_NO_DISPLAY);
        ASSERT_TRUE(eglInitialize(m_display, nullptr, nullptr));
        ASSERT_TRUE(eglBindAPI(EGL_OPENGL_ES_API));
        m_context = gpu::EglContext::createNewestContext(m_display, EGL_PBUFFER_BIT, &m_config, &m_version);
        ASSERT_NE(m_context, EGL_NO_CONTEXT);
    }

    void TearDown() override
    {
        if (m_display == EGL_NO_DISPLAY)
            return;
        eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (m_context != EGL_NO_CONTEXT)
            eglDestroyContext(m_display, m_context);
        eglTerminate(m_display);
    }

    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLConfig m_config = nullptr;
    EGLContext m_context = EGL_NO_CONTEXT;
    EGLint m_version = 0;
};

} // namespace

TEST_F(Gles2Driver, FallsBackToGles2)
{
    EXPECT_EQ(m_version, 2);
}

// A subsurface makes its own context on the same config.
TEST_F(Gles2Driver, TheConfigTakesAnotherContextOfItsVersionOnly)
{
    const EGLint newer[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EXPECT_EQ(eglCreateContext(m_display, m_config, EGL_NO_CONTEXT, newer), EGL_NO_CONTEXT);

    const EGLint same[] = {EGL_CONTEXT_CLIENT_VERSION, m_version, EGL_NONE};
    EGLContext second = eglCreateContext(m_display, m_config, EGL_NO_CONTEXT, same);
    ASSERT_NE(second, EGL_NO_CONTEXT);
    eglDestroyContext(m_display, second);
}

TEST_F(Gles2Driver, SkiaDraws)
{
    ASSERT_TRUE(eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context));
    const sk_sp<GrDirectContext> context = GrDirectContexts::MakeGL(gpu::makeGLInterface());
    ASSERT_NE(context, nullptr);
    const SkImageInfo info = SkImageInfo::Make(8, 8, kRGBA_8888_SkColorType, kPremul_SkAlphaType);
    const sk_sp<SkSurface> surface = SkSurfaces::RenderTarget(context.get(), skgpu::Budgeted::kNo, info);
    ASSERT_NE(surface, nullptr);
    SkPaint paint;
    paint.setColor(SK_ColorGREEN);
    surface->getCanvas()->clear(SK_ColorTRANSPARENT);
    surface->getCanvas()->drawCircle(4, 4, 3, paint);

    uint8_t pixel[4] = {};
    ASSERT_TRUE(surface->readPixels(info.makeWH(1, 1), pixel, sizeof(pixel), 4, 4));
    EXPECT_EQ(pixel[0], 0);
    EXPECT_EQ(pixel[1], 255);
    EXPECT_EQ(pixel[2], 0);
    EXPECT_EQ(pixel[3], 255);
    EXPECT_EQ(glGetError(), GLenum(GL_NO_ERROR));
}
