// Copyright (C) 2026 Signal Slot, Inc.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "qvncglwindow.h"
#include "qvncglscreen.h"

#include <qpa/qwindowsysteminterface.h>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOpenGLFunctions>
#include <QtGui/QSurface>

QT_BEGIN_NAMESPACE

QVncGlWindow::QVncGlWindow(QWindow *window, QVncGlScreen *screen)
    : QPlatformWindow(window)
    , m_screen(screen)
{
    static int serialNo = 0;
    m_winId = ++serialNo;
    if (window)
        window->setSurfaceType(QSurface::OpenGLSurface);
    if (m_screen)
        m_screen->addWindow(this);
    setGeometry(window->geometry());
}

QVncGlWindow::~QVncGlWindow()
{
    if (m_screen)
        m_screen->removeWindow(this);
    destroySurface();
}

bool QVncGlWindow::isMainType() const
{
    return window()->type() == Qt::Window && !window()->transientParent();
}

bool QVncGlWindow::isOpaque() const
{
    return !window()->requestedFormat().hasAlpha();
}

void QVncGlWindow::setGeometry(const QRect &rect)
{
    if (!m_screen)
        return;
    const QRect old = geometry();
    QRect target = rect;
    if (m_screen->primaryWindow() == this) {
        m_screen->resize(rect.size());
        target = m_screen->geometry();
    } else if (target.isEmpty()) {
        target.setSize(target.size().expandedTo(QSize(1, 1)));
    }
    QPlatformWindow::setGeometry(target);
    QWindowSystemInterface::handleGeometryChange(window(), target);
    if (m_visible && old != target)
        m_screen->composite(QRegion(old) + target);
}

void QVncGlWindow::setVisible(bool visible)
{
    if (!m_screen || visible == m_visible)
        return;
    m_visible = visible;
    if (visible) {
        if (!m_screen->primaryWindow() && isMainType()) {
            m_screen->setPrimaryWindow(this);
            setGeometry(geometry());
        }
        m_screen->raiseWindow(this);
        m_screen->composite(geometry());
        QPlatformWindow::setVisible(true); // expose: the window paints itself
        QPlatformWindow::requestActivateWindow();
    } else {
        QWindowSystemInterface::handleExposeEvent(window(), QRegion());
        m_screen->composite(geometry());
        // Give the keyboard back to the window that is now on top.
        if (QWindow *top = m_screen->topWindow())
            QWindowSystemInterface::handleFocusWindowChanged(top);
    }
}

void QVncGlWindow::raise()
{
    if (!m_screen)
        return;
    m_screen->raiseWindow(this);
    if (m_visible)
        m_screen->composite(geometry());
}

void QVncGlWindow::lower()
{
    if (!m_screen)
        return;
    m_screen->lowerWindow(this);
    if (m_visible)
        m_screen->composite(geometry());
}

EGLSurface QVncGlWindow::surface()
{
    const QSize size = geometry().size().expandedTo(QSize(1, 1));
    if (m_surface != EGL_NO_SURFACE && size == m_surfaceSize)
        return m_surface;
    destroySurface();
    const EGLint attribs[] = { EGL_WIDTH, size.width(), EGL_HEIGHT, size.height(), EGL_NONE };
    m_surface = eglCreatePbufferSurface(m_screen->eglDisplay(), m_screen->eglConfig(), attribs);
    if (m_surface == EGL_NO_SURFACE)
        qWarning("vncgl: Failed to create EGL pbuffer surface for a window");
    m_surfaceSize = size;
    return m_surface;
}

void QVncGlWindow::destroySurface()
{
    if (m_surface == EGL_NO_SURFACE)
        return;
    // A surface that is still current is freed when it stops being current.
    eglDestroySurface(m_screen->eglDisplay(), m_surface);
    m_surface = EGL_NO_SURFACE;
}

void QVncGlWindow::readBack()
{
    QOpenGLContext *context = QOpenGLContext::currentContext();
    if (!context || m_surfaceSize.isEmpty())
        return;
    QOpenGLFunctions *f = context->functions();
    const QSize size = m_surfaceSize;
    if (m_readback.size() != size)
        m_readback = QImage(size, QImage::Format_RGBA8888);
    GLint bound = 0;
    f->glGetIntegerv(GL_FRAMEBUFFER_BINDING, &bound);
    if (bound != 0)
        f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
    f->glPixelStorei(GL_PACK_ALIGNMENT, 4);
    f->glReadPixels(0, 0, size.width(), size.height(), GL_RGBA, GL_UNSIGNED_BYTE,
                    m_readback.bits());
    if (bound != 0)
        f->glBindFramebuffer(GL_FRAMEBUFFER, GLuint(bound));
    QImage image = m_readback.flipped(Qt::Vertical).convertToFormat(
            isOpaque() ? QImage::Format_RGB32 : QImage::Format_ARGB32_Premultiplied);
    m_screen->setWindowImage(this, std::move(image));
}

QT_END_NAMESPACE
