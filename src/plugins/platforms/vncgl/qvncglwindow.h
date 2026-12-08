// Copyright (C) 2026 Signal Slot, Inc.
// SPDX-License-Identifier: LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only

#ifndef QVNCGLWINDOW_H
#define QVNCGLWINDOW_H

#include <qpa/qplatformwindow.h>
#include <QtGui/QImage>
#include <QtGui/private/qt_egl_p.h>

QT_BEGIN_NAMESPACE

class QVncGlScreen;

// Each window renders into its own EGL pbuffer. After every swap the
// pbuffer is read back into image(), and the screen composites the
// images of all visible windows in stacking order into the framebuffer
// that is served over VNC.
class QVncGlWindow : public QPlatformWindow
{
public:
    QVncGlWindow(QWindow *window, QVncGlScreen *screen);
    ~QVncGlWindow() override;

    void setGeometry(const QRect &rect) override;
    void setVisible(bool visible) override;
    void raise() override;
    void lower() override;
    WId winId() const override { return m_winId; }
    // There is no other client to take input from: grabs always succeed.
    bool setKeyboardGrabEnabled(bool) override { return true; }
    bool setMouseGrabEnabled(bool) override { return true; }
    void propagateSizeHints() override {}

    EGLSurface surface();
    // Reads the window's pbuffer, which must be current, into image().
    void readBack();
    const QImage &image() const { return m_image; }
    bool isShown() const { return m_visible; }
    bool isOpaque() const;

private:
    friend class QVncGlScreen;
    void destroySurface();
    // A top-level window of type Qt::Window without a transient parent: it
    // sets the size of the screen, the others keep their own geometry.
    bool isMainType() const;

    QVncGlScreen *m_screen = nullptr;
    WId m_winId = 0;
    EGLSurface m_surface = EGL_NO_SURFACE;
    QSize m_surfaceSize;
    QImage m_image;
    QImage m_readback;
    bool m_visible = false;
};

QT_END_NAMESPACE

#endif // QVNCGLWINDOW_H
