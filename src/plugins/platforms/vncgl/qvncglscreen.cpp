// Copyright (C) 2026 Signal Slot, Inc.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#include "qvncglscreen.h"
#include "qvncgl_p.h"
#include "qvncglwindow.h"

#include <QtCore/QRegularExpression>
#include <QtCore/QDebug>
#include <QtGui/QPainter>
#include <QtGui/QWindow>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOpenGLFunctions>
#include <QtGui/QSurfaceFormat>
#include <QtGui/private/qeglconvenience_p.h>
#include <QtGui/private/qeglplatformcontext_p.h>
#include <qpa/qwindowsysteminterface.h>

QT_BEGIN_NAMESPACE

using namespace Qt::StringLiterals;

class QVncGlEglContext : public QEGLPlatformContext
{
public:
    QVncGlEglContext(QVncGlScreen *screen, const QSurfaceFormat &format,
                   QPlatformOpenGLContext *share, EGLDisplay display, EGLConfig config)
        : QEGLPlatformContext(format, share, display, &config)
        , m_screen(screen)
    {
    }

    static QVncGlWindow *windowOf(QPlatformSurface *surface)
    {
        if (!surface || surface->surface()->surfaceClass() != QSurface::Window)
            return nullptr;
        return static_cast<QVncGlWindow *>(surface);
    }

    EGLSurface eglSurfaceForPlatformSurface(QPlatformSurface *surface) override
    {
        if (QVncGlWindow *window = windowOf(surface))
            return window->surface();
        return m_screen->surface();
    }

    void swapBuffers(QPlatformSurface *surface) override
    {
        if (QVncGlWindow *window = windowOf(surface)) {
            const EGLSurface eglSurface = window->surface();
            if (eglGetCurrentSurface(EGL_DRAW) != eglSurface)
                eglMakeCurrent(eglDisplay(), eglSurface, eglSurface, eglContext());
            window->readBack();
        }
        QEGLPlatformContext::swapBuffers(surface);
    }

private:
    QVncGlScreen *m_screen = nullptr;
};

QVncGlScreen::QVncGlScreen(const QStringList &args)
    : mArgs(args)
{
}

QVncGlScreen::~QVncGlScreen()
{
    delete dirty;
#if QT_CONFIG(cursor)
    delete clientCursor;
    clientCursor = nullptr;
#endif
    if (m_surface != EGL_NO_SURFACE)
        eglDestroySurface(m_display, m_surface);
    if (m_display != EGL_NO_DISPLAY)
        eglTerminate(m_display);
}

bool QVncGlScreen::initialize()
{
    m_geometry = QRect(0, 0, 1024, 768);
    m_physicalSize = QSizeF(m_geometry.width() / 96.0 * 25.4,
                            m_geometry.height() / 96.0 * 25.4);

    QRegularExpression sizeRx("size=(\\d+)x(\\d+)"_L1);
    QRegularExpression mmSizeRx("mmsize=(?<width>(\\d*\\.)?\\d+)x(?<height>(\\d*\\.)?\\d+)"_L1);

    for (const QString &arg : mArgs) {
        QRegularExpressionMatch match;
        if (arg.contains(sizeRx, &match)) {
            m_geometry.setSize(QSize(match.captured(1).toInt(), match.captured(2).toInt()));
        } else if (arg.contains(mmSizeRx, &match)) {
            m_physicalSize = QSizeF(match.captured("width").toDouble(),
                                    match.captured("height").toDouble());
        }
    }

    if (!initializeEgl())
        return false;

    resizeFramebuffer();
    delete dirty;
    dirty = new QVncGlDirtyMapOptimized<quint32>(this);
    dirty->reset();
    return true;
}

void QVncGlScreen::resize(const QSize &size)
{
    if (size.isEmpty() || size == m_geometry.size())
        return;

    m_geometry = QRect(QPoint(0, 0), size);
    m_physicalSize = QSizeF(size.width() / 96.0 * 25.4,
                            size.height() / 96.0 * 25.4);

    resizeFramebuffer();
    delete dirty;
    dirty = new QVncGlDirtyMapOptimized<quint32>(this);
    dirty->reset();

    composite(m_geometry);

    if (QScreen *s = screen())
        QWindowSystemInterface::handleScreenGeometryChange(s, m_geometry, m_geometry);
}

bool QVncGlScreen::initializeEgl()
{
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        qWarning("vncgl: Failed to bind OpenGL ES API");
        return false;
    }

    m_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (m_display == EGL_NO_DISPLAY) {
        qWarning("vncgl: Failed to obtain EGL display");
        return false;
    }

    EGLint major = 0;
    EGLint minor = 0;
    if (!eglInitialize(m_display, &major, &minor)) {
        qWarning("vncgl: Failed to initialize EGL display");
        return false;
    }

    const EGLint configAttribs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8,
        EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8,
        EGL_ALPHA_SIZE, 8,
        EGL_DEPTH_SIZE, 24,
        EGL_STENCIL_SIZE, 8,
        EGL_NONE
    };

    EGLint numConfigs = 0;
    if (!eglChooseConfig(m_display, configAttribs, &m_config, 1, &numConfigs) || numConfigs == 0) {
        qWarning("vncgl: Failed to choose EGL config");
        return false;
    }

    // Windows have pbuffers of their own; this one only serves surfaces
    // that are not windows.
    const EGLint pbufferAttribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };

    m_surface = eglCreatePbufferSurface(m_display, m_config, pbufferAttribs);
    if (m_surface == EGL_NO_SURFACE) {
        qWarning("vncgl: Failed to create EGL pbuffer surface");
        return false;
    }

    return true;
}

void QVncGlScreen::resizeFramebuffer()
{
    const QSize size = m_geometry.size();
    if (size.isEmpty())
        return;
    m_framebuffer = QImage(size, QImage::Format_ARGB32);
    m_framebuffer.fill(Qt::black);
}

QPlatformOpenGLContext *QVncGlScreen::createPlatformOpenGLContext(QOpenGLContext *context) const
{
    QSurfaceFormat format = context ? context->format() : QSurfaceFormat();
    format.setRenderableType(QSurfaceFormat::OpenGLES);
    format.setVersion(2, 0);
    return new QVncGlEglContext(const_cast<QVncGlScreen *>(this), format,
                              context ? context->shareHandle() : nullptr,
                              m_display, m_config);
}

void QVncGlScreen::addWindow(QVncGlWindow *window)
{
    QMutexLocker lock(&m_mutex);
    m_windows.append(window);
}

void QVncGlScreen::removeWindow(QVncGlWindow *window)
{
    QRect area;
    {
        QMutexLocker lock(&m_mutex);
        m_windows.removeAll(window);
        if (m_primary == window)
            m_primary = nullptr;
        if (window->isShown())
            area = window->geometry();
    }
    if (!area.isEmpty())
        composite(area);
}

void QVncGlScreen::raiseWindow(QVncGlWindow *window)
{
    QMutexLocker lock(&m_mutex);
    m_windows.removeAll(window);
    m_windows.append(window);
}

void QVncGlScreen::lowerWindow(QVncGlWindow *window)
{
    QMutexLocker lock(&m_mutex);
    m_windows.removeAll(window);
    m_windows.prepend(window);
}

QWindow *QVncGlScreen::topWindow() const
{
    QMutexLocker lock(&m_mutex);
    for (auto it = m_windows.crbegin(); it != m_windows.crend(); ++it) {
        if ((*it)->isShown())
            return (*it)->window();
    }
    return nullptr;
}

QWindow *QVncGlScreen::topLevelAt(const QPoint &point) const
{
    QMutexLocker lock(&m_mutex);
    for (auto it = m_windows.crbegin(); it != m_windows.crend(); ++it) {
        if ((*it)->isShown() && (*it)->geometry().contains(point))
            return (*it)->window();
    }
    return nullptr;
}

void QVncGlScreen::setWindowImage(QVncGlWindow *window, QImage image)
{
    QRect area;
    {
        QMutexLocker lock(&m_mutex);
        window->m_image = std::move(image);
        if (window->isShown())
            area = window->geometry();
    }
    if (!area.isEmpty())
        composite(area);
}

void QVncGlScreen::composite(const QRegion &region)
{
    QMutexLocker lock(&m_mutex);
    const QRegion area = region & m_geometry;
    if (area.isEmpty() || m_framebuffer.isNull())
        return;
    {
        QPainter painter(&m_framebuffer);
        painter.setClipRegion(area);
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(m_geometry, Qt::black);
        for (QVncGlWindow *window : std::as_const(m_windows)) {
            if (!window->isShown() || window->m_image.isNull())
                continue;
            painter.setCompositionMode(window->isOpaque() ? QPainter::CompositionMode_Source
                                                          : QPainter::CompositionMode_SourceOver);
            painter.drawImage(window->geometry().topLeft() - m_geometry.topLeft(), window->m_image);
        }
    }
    dirtyRegion += area;
    if (vncServer)
        vncServer->setDirty();
}

void QVncGlScreen::enableClientCursor(QVncGlClient *client)
{
#if QT_CONFIG(cursor)
    if (!clientCursor)
        clientCursor = new QVncGlClientCursor();
    clientCursor->addClient(client);
#else
    Q_UNUSED(client);
#endif
}

void QVncGlScreen::disableClientCursor(QVncGlClient *client)
{
#if QT_CONFIG(cursor)
    if (!clientCursor)
        return;
    const uint count = clientCursor->removeClient(client);
    if (count == 0) {
        delete clientCursor;
        clientCursor = nullptr;
    }
#else
    Q_UNUSED(client);
#endif
}

QT_END_NAMESPACE
