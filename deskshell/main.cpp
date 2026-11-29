// deskshell: the PC desktop as its own Wayland compositor, apart from the
// phone's shell (Lomiri never sees it).
//
// The Qt Quick scene (Desktop.qml, a QtWayland compositor) is rendered off
// screen (QQuickRenderControl into an FBO, hybris EGL pbuffer context) and
// only while a streamer asks for frames. Apps connect with
// WAYLAND_DISPLAY=wayland-9 (DESKSHELL_SOCKET). The streamer (deskstream) talks to us over
// $XDG_RUNTIME_DIR/deskshell-control (protocol.h): it sends input, we hand
// it frames through shared memory.
//
// Test hook: touch $DESKSHELL_SHOT.req (default /tmp/deskshell.rgba.req)
// and the next frame is written there as raw RGBX, top-down.
#include <QGuiApplication>
#include <QStyleHints>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLExtraFunctions>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QtQml>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QSocketNotifier>
#include <QTimer>
#include <QVector2D>
#include <QWheelEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <functional>
#include <QSet>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <csignal>
#include <pthread.h>
#include <sys/signalfd.h>
#include <xkbcommon/xkbcommon.h>

#include "deskapi.h"
#include <QBuffer>
#include <QWaylandSeat>
#include <QWaylandPointer>
#include <QWaylandSurface>
#include <QWaylandView>
#include <QWaylandBufferRef>
#include <QOpenGLTexture>
#include "seatname.h"
#include <QWaylandCompositor>
#include <QWaylandClient>
#include "protocol.h"
#include "deskcompositor.h"
#include "audio.h"
#include "sysmon.h"

static const int SLOTS = 3;

struct Frames {
    int fd = -1;
    uint8_t *map = nullptr;
    size_t slotSize = 0;
    int width = 0, height = 0, stride = 0;
    bool busy[SLOTS] = {};
    int next = 0;
    uint32_t seq = 0;

    void reset()
    {
        if (map)
            munmap(map, slotSize * SLOTS);
        if (fd >= 0)
            close(fd);
        fd = -1;
        map = nullptr;
        for (bool &b : busy)
            b = false;
    }
    bool create(int w, int h)
    {
        reset();
        width = w;
        height = h;
        stride = w; // NV12: Y plane, then UV half as tall
        slotSize = (size_t)stride * h * 3 / 2;
        fd = memfd_create("deskshell-frames", MFD_CLOEXEC);
        if (fd < 0 || ftruncate(fd, slotSize * SLOTS) < 0)
            return false;
        void *p = mmap(nullptr, slotSize * SLOTS, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (p == MAP_FAILED)
            return false;
        map = (uint8_t *)p;
        return true;
    }
    int freeSlot()
    {
        for (int i = 0; i < SLOTS; i++) {
            int s = (next + i) % SLOTS;
            if (!busy[s])
                return s;
        }
        return -1;
    }
};

// RGBA scene -> NV12 on the GPU (BT.709 limited range, like deskstream's
// convert.c). Luma goes four samples per RGBA texel into a w/4 x h target,
// chroma two U,V pairs per texel into w/4 x h/2; linear filtering at texel
// corners averages each 2x2 block. Target row 0 holds the picture's top
// row, so glReadPixels gives the planes top-down, ready for the encoder.
struct Nv12Pass {
    QOpenGLShaderProgram yProg, uvProg;
    QOpenGLFramebufferObject *yFbo = nullptr, *uvFbo = nullptr;
    QSize size;

    static const char *vertex()
    {
        return "attribute vec2 pos;\n"
               "void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";
    }
    bool init()
    {
        static const char *y =
            "precision highp float;\n"
            "uniform sampler2D tex;\n"
            "uniform vec2 src;\n"
            "float luma(float x, float v) {\n"
            "  vec3 c = texture2D(tex, vec2((x + 0.5) / src.x, v)).rgb;\n"
            "  return 16.0 / 255.0 + dot(c, vec3(47.0, 157.0, 16.0) / 256.0);\n"
            "}\n"
            "void main() {\n"
            "  float v = 1.0 - (floor(gl_FragCoord.y) + 0.5) / src.y;\n"
            "  float x = floor(gl_FragCoord.x) * 4.0;\n"
            "  gl_FragColor = vec4(luma(x, v), luma(x + 1.0, v), luma(x + 2.0, v),\n"
            "                      luma(x + 3.0, v));\n"
            "}\n";
        static const char *uv =
            "precision highp float;\n"
            "uniform sampler2D tex;\n"
            "uniform vec2 src;\n"
            "vec2 chroma(float s, float v) {\n"
            "  vec3 c = texture2D(tex, vec2((2.0 * s + 1.0) / src.x, v)).rgb;\n"
            "  return vec2(128.0 / 255.0 + dot(c, vec3(-26.0, -87.0, 112.0) / 256.0),\n"
            "              128.0 / 255.0 + dot(c, vec3(112.0, -102.0, -10.0) / 256.0));\n"
            "}\n"
            "void main() {\n"
            "  float v = 1.0 - (2.0 * floor(gl_FragCoord.y) + 1.0) / src.y;\n"
            "  float s = floor(gl_FragCoord.x) * 2.0;\n"
            "  gl_FragColor = vec4(chroma(s, v), chroma(s + 1.0, v));\n"
            "}\n";
        for (auto [prog, frag] : { std::pair{ &yProg, y }, std::pair{ &uvProg, uv } }) {
            if (!prog->addShaderFromSourceCode(QOpenGLShader::Vertex, vertex()) ||
                !prog->addShaderFromSourceCode(QOpenGLShader::Fragment, frag)) {
                fprintf(stderr, "deskshell: shader: %s\n", qPrintable(prog->log()));
                return false;
            }
            prog->bindAttributeLocation("pos", 0);
            if (!prog->link()) {
                fprintf(stderr, "deskshell: shader link: %s\n", qPrintable(prog->log()));
                return false;
            }
        }
        return true;
    }
    void resize(const QSize &sz)
    {
        if (sz == size)
            return;
        size = sz;
        delete yFbo;
        delete uvFbo;
        yFbo = new QOpenGLFramebufferObject(QSize(sz.width() / 4, sz.height()));
        uvFbo = new QOpenGLFramebufferObject(QSize(sz.width() / 4, sz.height() / 2));
    }
    // GLES 3 asynchronous readback: the planes go into a pixel buffer, and
    // the compositor carries on while the GPU finishes; finish() copies them
    // out once the fence says the GPU is done.
    GLuint pbo = 0;
    size_t pboSize = 0;
    GLsync fence = nullptr;

    size_t bytes() const { return (size_t)size.width() * size.height() * 3 / 2; }

    void start(QOpenGLExtraFunctions *f, GLuint texture)
    {
        static const GLfloat quad[] = { -1, -1, 1, -1, -1, 1, 1, 1 };
        if (!pbo)
            f->glGenBuffers(1, &pbo);
        f->glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
        if (pboSize != bytes()) {
            pboSize = bytes();
            f->glBufferData(GL_PIXEL_PACK_BUFFER, pboSize, nullptr, GL_STREAM_READ);
        }
        f->glActiveTexture(GL_TEXTURE0);
        f->glBindTexture(GL_TEXTURE_2D, texture);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        f->glDisable(GL_BLEND);
        f->glDisable(GL_DEPTH_TEST);
        f->glDisable(GL_STENCIL_TEST);
        f->glDisable(GL_SCISSOR_TEST);
        f->glBindBuffer(GL_ARRAY_BUFFER, 0);
        f->glEnableVertexAttribArray(0);
        f->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, quad);
        f->glPixelStorei(GL_PACK_ALIGNMENT, 4);
        const size_t ySize = (size_t)size.width() * size.height();
        struct { QOpenGLShaderProgram *p; QOpenGLFramebufferObject *fbo; size_t offset; } passes[] = {
            { &yProg, yFbo, 0 }, { &uvProg, uvFbo, ySize } };
        for (auto &pass : passes) {
            pass.fbo->bind();
            f->glViewport(0, 0, pass.fbo->width(), pass.fbo->height());
            pass.p->bind();
            pass.p->setUniformValue("tex", 0);
            pass.p->setUniformValue("src", QVector2D(size.width(), size.height()));
            f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            f->glReadPixels(0, 0, pass.fbo->width(), pass.fbo->height(), GL_RGBA,
                            GL_UNSIGNED_BYTE, (void *)pass.offset);
            pass.p->release();
            pass.fbo->release();
        }
        f->glDisableVertexAttribArray(0);
        f->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        fence = f->glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        f->glFlush();
    }
    bool pending() const { return fence != nullptr; }
    // Forget a frame still in flight (the size or the streamer changed).
    void discard(QOpenGLExtraFunctions *f)
    {
        if (fence)
            f->glDeleteSync(fence);
        fence = nullptr;
    }
    // 1: done, 0: not yet, -1: the fence failed (drop the frame).
    int ready(QOpenGLExtraFunctions *f)
    {
        GLenum r = f->glClientWaitSync(fence, 0, 0);
        if (r == GL_ALREADY_SIGNALED || r == GL_CONDITION_SATISFIED)
            return 1;
        return r == GL_TIMEOUT_EXPIRED ? 0 : -1;
    }
    bool finish(QOpenGLExtraFunctions *f, uint8_t *out)
    {
        f->glDeleteSync(fence);
        fence = nullptr;
        f->glBindBuffer(GL_PIXEL_PACK_BUFFER, pbo);
        void *p = f->glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, pboSize, GL_MAP_READ_BIT);
        if (p) {
            memcpy(out, p, pboSize);
            f->glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        }
        f->glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        return p != nullptr;
    }
};

// evdev key -> Qt key for what our own QML needs; apps get the raw code.
static int qtKey(xkb_keysym_t sym, const QString &text)
{
    switch (sym) {
    case XKB_KEY_Escape: return Qt::Key_Escape;
    case XKB_KEY_Tab: return Qt::Key_Tab;
    case XKB_KEY_ISO_Left_Tab: return Qt::Key_Backtab;
    case XKB_KEY_BackSpace: return Qt::Key_Backspace;
    case XKB_KEY_Return: return Qt::Key_Return;
    case XKB_KEY_KP_Enter: return Qt::Key_Enter;
    case XKB_KEY_Insert: return Qt::Key_Insert;
    case XKB_KEY_Delete: return Qt::Key_Delete;
    case XKB_KEY_Home: return Qt::Key_Home;
    case XKB_KEY_End: return Qt::Key_End;
    case XKB_KEY_Left: return Qt::Key_Left;
    case XKB_KEY_Up: return Qt::Key_Up;
    case XKB_KEY_Right: return Qt::Key_Right;
    case XKB_KEY_Down: return Qt::Key_Down;
    case XKB_KEY_Page_Up: return Qt::Key_PageUp;
    case XKB_KEY_Page_Down: return Qt::Key_PageDown;
    case XKB_KEY_Shift_L: case XKB_KEY_Shift_R: return Qt::Key_Shift;
    case XKB_KEY_Control_L: case XKB_KEY_Control_R: return Qt::Key_Control;
    case XKB_KEY_Alt_L: case XKB_KEY_Alt_R: return Qt::Key_Alt;
    case XKB_KEY_Super_L: case XKB_KEY_Super_R: return Qt::Key_Meta;
    case XKB_KEY_Caps_Lock: return Qt::Key_CapsLock;
    case XKB_KEY_space: return Qt::Key_Space;
    }
    if (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F12)
        return Qt::Key_F1 + (sym - XKB_KEY_F1);
    if (text.size() == 1)
        return text.at(0).toUpper().unicode();
    return 0;
}

struct Shell {
    QOpenGLContext ctx;
    QOffscreenSurface surf;
    QQuickRenderControl rc;
    QQuickWindow win{&rc};
    QOpenGLFramebufferObject *fbo = nullptr;
    QQuickItem *root = nullptr;
    QSize size;

    // control connection
    int listenFd = -1, client = -1;
    QSocketNotifier *listenSn = nullptr, *clientSn = nullptr;
    QByteArray inbuf;
    bool streaming = false;
    int fps = 30;
    bool dirty = true, forceFrame = false;
    QElapsedTimer lastFrame;
    Frames frames;
    Nv12Pass nv12;
    DeskApi *desk = nullptr;
    DeskCompositor *comp = nullptr; // clipboard (deskcompositor.h)
    DeskAudio *audio = nullptr;
    SysMon *sysmon = nullptr;
    double readbackMs = 0, renderMs = 0, copyMs = 0;
    unsigned framesSent = 0;

    // input state
    QPointF pointer;
    Qt::MouseButtons buttons;
    xkb_context *xkb = nullptr;
    xkb_keymap *keymap = nullptr;
    xkb_state *kstate = nullptr;

    bool init(const QSize &sz)
    {
        QSurfaceFormat fmt;
        fmt.setRenderableType(QSurfaceFormat::OpenGLES);
        // ES 3: the readback uses pixel buffer objects, fences and
        // glMapBufferRange.
        fmt.setMajorVersion(3);
        fmt.setMinorVersion(0);
        fmt.setAlphaBufferSize(8);
        fmt.setDepthBufferSize(24);
        fmt.setStencilBufferSize(8);
        ctx.setFormat(fmt);
        if (!ctx.create())
            return false;
        surf.setFormat(ctx.format());
        surf.create();
        if (!ctx.makeCurrent(&surf))
            return false;
        if (ctx.format().majorVersion() < 3) {
            fprintf(stderr, "deskshell: need OpenGL ES 3, got %d.%d\n",
                    ctx.format().majorVersion(), ctx.format().minorVersion());
            return false;
        }
        fprintf(stderr, "deskshell: GL %s\n",
                (const char *)ctx.functions()->glGetString(GL_RENDERER));
        rc.initialize(&ctx);
        if (!nv12.init())
            return false;
        resize(sz);
        QObject::connect(&rc, &QQuickRenderControl::renderRequested, [this] { dirty = true; });
        QObject::connect(&rc, &QQuickRenderControl::sceneChanged, [this] { dirty = true; });

        xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        xkb_rule_names names = { "evdev", "pc105", "us", "", "" };
        keymap = xkb ? xkb_keymap_new_from_names(xkb, &names, XKB_KEYMAP_COMPILE_NO_FLAGS) : nullptr;
        kstate = keymap ? xkb_state_new(keymap) : nullptr;
        return true;
    }

    void resize(const QSize &sz)
    {
        if (sz == size)
            return;
        size = sz;
        ctx.makeCurrent(&surf);
        nv12.discard(ctx.extraFunctions());
        delete fbo;
        fbo = new QOpenGLFramebufferObject(size, QOpenGLFramebufferObject::CombinedDepthStencil);
        win.setRenderTarget(fbo);
        nv12.resize(size);
        win.setGeometry(0, 0, size.width(), size.height());
        win.contentItem()->setSize(size);
        if (root)
            root->setSize(size);
        dirty = true;
        fprintf(stderr, "deskshell: desktop %dx%d\n", size.width(), size.height());
    }

    bool load(const QString &qml, QQmlEngine &engine)
    {
        engine.rootContext()->setContextProperty("deskWindow", &win);
        QQmlComponent comp(&engine, QUrl::fromLocalFile(qml));
        QObject *obj = comp.create();
        if (!obj) {
            fprintf(stderr, "deskshell: %s\n", qPrintable(comp.errorString()));
            return false;
        }
        root = qobject_cast<QQuickItem *>(obj);
        root->setParentItem(win.contentItem());
        root->setSize(size);
        // The window counts as focused, so key events reach the focus item.
        QFocusEvent in(QEvent::FocusIn, Qt::ActiveWindowFocusReason);
        QCoreApplication::sendEvent(&win, &in);
        return true;
    }

    // --- frames ---------------------------------------------------------------

    void tick()
    {
        if (!streaming || client < 0)
            return;
        auto *ef = ctx.extraFunctions();
        // A frame on its way back from the GPU: hand it over when done.
        if (nv12.pending()) {
            ctx.makeCurrent(&surf);
            const int r = nv12.ready(ef);
            if (r == 0)
                return;
            if (r < 0) {
                fprintf(stderr, "deskshell: GPU fence failed, drawing again\n");
                nv12.discard(ef);
                forceFrame = true;
                return;
            }
            int slot = frames.freeSlot();
            if (slot < 0)
                return; // streamer still busy with all of them
            QElapsedTimer t;
            t.start();
            if (!nv12.finish(ef, frames.map + slot * frames.slotSize)) {
                fprintf(stderr, "deskshell: could not read the frame back, drawing again\n");
                forceFrame = true;
                return;
            }
            copyMs = copyMs * 0.95 + t.nsecsElapsed() / 1e6 * 0.05;
            frames.busy[slot] = true;
            frames.next = (slot + 1) % SLOTS;
            uint8_t p[5] = { (uint8_t)slot };
            uint32_t seq = ++frames.seq;
            memcpy(p + 1, &seq, 4);
            send(DS_FRAME, p, sizeof(p));
            if (++framesSent % 600 == 0)
                fprintf(stderr, "deskshell: %u frames, render %.1f ms, convert %.1f ms, "
                        "copy %.1f ms\n", framesSent, renderMs, readbackMs, copyMs);
            return;
        }
        if (!dirty && !forceFrame)
            return;
        const qint64 period = 1000000000ll / fps;
        if (lastFrame.isValid() && lastFrame.nsecsElapsed() < period - 1500000)
            return;
        dirty = false;
        forceFrame = false;
        lastFrame.restart();
        QElapsedTimer t;
        t.start();
        render();
        renderMs = renderMs * 0.95 + t.nsecsElapsed() / 1e6 * 0.05;
        t.restart();
        nv12.start(ef, fbo->texture());
        win.resetOpenGLState(); // Qt Quick finds its GL state as it left it
        readbackMs = readbackMs * 0.95 + t.nsecsElapsed() / 1e6 * 0.05;
    }

    void render()
    {
        ctx.makeCurrent(&surf);
        rc.polishItems();
        rc.sync();
        rc.render();
        ctx.functions()->glFlush();
    }

    // Test hook: touch $DESKSHELL_SHOT.json.req and the desktop's state is
    // written to $DESKSHELL_SHOT.json: every item with an objectName (scene
    // geometry, visible) and every window frame ("frame": app, title, focus).
    void stateIfRequested(const QByteArray &shot)
    {
        const QByteArray path = shot + ".json";
        const QByteArray req = path + ".req";
        if (access(req.constData(), F_OK) != 0 || !root)
            return;
        unlink(req.constData());
        polishOnly();
        QJsonArray items, windows;
        std::function<void(QQuickItem *)> walk = [&](QQuickItem *it) {
            const QString name = it->objectName();
            if (!name.isEmpty()) {
                const QRectF r = it->mapRectToScene(QRectF(0, 0, it->width(), it->height()));
                QJsonObject o{ { "name", name }, { "x", r.x() }, { "y", r.y() },
                               { "w", r.width() }, { "h", r.height() },
                               { "visible", it->isVisible() } };
                if (name == QLatin1String("frame")) {
                    o["appId"] = it->property("appId").toString();
                    o["appName"] = it->property("appName").toString();
                    o["focused"] = it->property("focused").toBool();
                    o["minimized"] = it->property("minimized").toBool();
                    o["maximized"] = it->property("maximized").toBool();
                    o["hasContent"] = it->property("hasContent").toBool();
                    QObject *tl = it->property("toplevel").value<QObject *>();
                    o["title"] = tl ? tl->property("title").toString() : QString();
                    o["clientAppId"] = tl ? tl->property("appId").toString() : QString();
                    windows.append(o);
                } else {
                    items.append(o);
                }
            }
            for (QQuickItem *c : it->childItems())
                walk(c);
        };
        walk(root);
        QJsonArray apps;
        if (desk)
            for (const QVariant &v : desk->apps()) {
                const QVariantMap m = v.toMap();
                apps.append(QJsonObject{ { "appId", m.value("appId").toString() },
                                         { "name", m.value("name").toString() },
                                         { "android", m.value("android").toBool() } });
            }
        QJsonObject doc{ { "width", size.width() }, { "height", size.height() },
                         { "apps", apps },
                         { "streaming", streaming }, { "framesSent", (qint64)framesSent },
                         { "items", items }, { "windows", windows } };
        if (sysmon) { // the system monitor's last sample (test bench)
            QJsonObject sm{ { "active", sysmon->active() }, { "cpu", sysmon->cpu() },
                            { "gpu", sysmon->gpu() }, { "memUsedMB", sysmon->memUsedMB() },
                            { "memTotalMB", sysmon->memTotalMB() },
                            { "cpuTempC", sysmon->cpuTempC() }, { "sampleMs", sysmon->sampleMs() },
                            { "cores", QJsonArray::fromVariantList(sysmon->cores()) },
                            { "top", QJsonArray::fromVariantList(sysmon->topProcesses()) },
                            { "historyCpu", QJsonArray::fromVariantList(
                                  sysmon->history().value("cpu").toList()) } };
            doc.insert("sysmon", sm);
        }
        // Whole or nothing for the reader: write aside, then rename.
        QFile f(QString::fromLocal8Bit(path + ".tmp"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(QJsonDocument(doc).toJson(QJsonDocument::Compact));
            f.close();
            rename((path + ".tmp").constData(), path.constData());
        }
    }

    // Bindings and layouts settled without drawing a frame.
    void polishOnly()
    {
        ctx.makeCurrent(&surf);
        rc.polishItems();
    }

    void shotIfRequested(const QByteArray &shot)
    {
        const QByteArray req = shot + ".req";
        if (access(req.constData(), F_OK) != 0)
            return;
        unlink(req.constData());
        render();
        QImage img = fbo->toImage().convertToFormat(QImage::Format_RGBX8888);
        if (FILE *fp = fopen(shot.constData(), "wb")) {
            fwrite(img.constBits(), 1, img.sizeInBytes(), fp);
            fclose(fp);
        }
    }

    // --- control socket -------------------------------------------------------

    bool listen(const QByteArray &path)
    {
        listenFd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        sockaddr_un sa = {};
        sa.sun_family = AF_UNIX;
        snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path.constData());
        unlink(sa.sun_path);
        if (bind(listenFd, (sockaddr *)&sa, sizeof(sa)) < 0 || ::listen(listenFd, 2) < 0) {
            fprintf(stderr, "deskshell: %s: %s\n", sa.sun_path, strerror(errno));
            return false;
        }
        chmod(sa.sun_path, 0600); // the user (and root) only
        listenSn = new QSocketNotifier(listenFd, QSocketNotifier::Read);
        QObject::connect(listenSn, &QSocketNotifier::activated, [this] { accept(); });
        return true;
    }

    void accept()
    {
        int fd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0)
            return;
        dropClient(); // one streamer at a time; the newest wins
        client = fd;
        inbuf.clear();
        clientSn = new QSocketNotifier(client, QSocketNotifier::Read);
        QObject::connect(clientSn, &QSocketNotifier::activated, [this] { readClient(); });
        fprintf(stderr, "deskshell: streamer connected\n");
    }

    void dropClient()
    {
        if (client < 0)
            return;
        delete clientSn;
        clientSn = nullptr;
        close(client);
        client = -1;
        streaming = false;
        releaseInput();
        if (audio)
            audio->stop();
        if (desk)
            desk->setViewer(false);
        if (nv12.pending() && ctx.makeCurrent(&surf))
            nv12.discard(ctx.extraFunctions());
        frames.reset();
        fprintf(stderr, "deskshell: streamer gone\n");
    }

    void send(uint8_t type, const void *payload, uint32_t len, int fd = -1)
    {
        if (client < 0)
            return;
        uint8_t hdr[5];
        uint32_t l = len + 1;
        memcpy(hdr, &l, 4);
        hdr[4] = type;
        iovec iov[2] = { { hdr, 5 }, { (void *)payload, len } };
        msghdr m = {};
        m.msg_iov = iov;
        m.msg_iovlen = len ? 2 : 1;
        char cbuf[CMSG_SPACE(sizeof(int))] = {};
        if (fd >= 0) {
            m.msg_control = cbuf;
            m.msg_controllen = sizeof(cbuf);
            cmsghdr *c = CMSG_FIRSTHDR(&m);
            c->cmsg_level = SOL_SOCKET;
            c->cmsg_type = SCM_RIGHTS;
            c->cmsg_len = CMSG_LEN(sizeof(int));
            memcpy(CMSG_DATA(c), &fd, sizeof(int));
        }
        // Small messages on a local socket: a short write means the
        // streamer stopped reading; drop it rather than block the desktop.
        ssize_t n = sendmsg(client, &m, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n != (ssize_t)(5 + len))
            dropClient();
    }

    void readClient()
    {
        char buf[8192];
        for (;;) {
            ssize_t n = read(client, buf, sizeof(buf));
            if (n > 0) {
                inbuf.append(buf, n);
                continue;
            }
            if (n == 0 || (errno != EAGAIN && errno != EINTR)) {
                dropClient();
                return;
            }
            break;
        }
        while (inbuf.size() >= 5) {
            uint32_t len;
            memcpy(&len, inbuf.constData(), 4);
            if (len < 1 || len > DS_MAX_MSG) {
                dropClient();
                return;
            }
            if ((uint32_t)inbuf.size() < 4 + len)
                break;
            const uint8_t *m = (const uint8_t *)inbuf.constData() + 4;
            handle(m[0], m + 1, len - 1);
            if (client < 0)
                return;
            inbuf.remove(0, 4 + len);
        }
    }

    static int16_t i16(const uint8_t *p) { int16_t v; memcpy(&v, p, 2); return v; }
    static uint16_t u16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

    void handle(uint8_t type, const uint8_t *p, uint32_t n)
    {
        switch (type) {
        case DS_HELLO:
            if (n >= 5) {
                QSize want(u16(p) & ~15, u16(p + 2) & ~1);
                if (want.width() < 640 || want.height() < 360 || want.width() > 4096 ||
                    want.height() > 2304)
                    want = QSize(1920, 1080);
                fps = qBound(1, (int)p[4], 60);
                resize(want);
                if (nv12.pending() && ctx.makeCurrent(&surf))
                    nv12.discard(ctx.extraFunctions());
                if (!frames.create(size.width(), size.height())) {
                    dropClient();
                    return;
                }
                uint8_t b[10];
                uint16_t w = size.width(), h = size.height();
                uint32_t stride = frames.stride;
                memcpy(b, &w, 2);
                memcpy(b + 2, &h, 2);
                memcpy(b + 4, &stride, 4);
                b[8] = SLOTS;
                b[9] = DS_FMT_NV12;
                send(DS_BUFFERS, b, sizeof(b), frames.fd);
                lastCursorCss.clear(); // the new streamer gets the current pointer
                updateCursor();
                streaming = true;
                forceFrame = true;
                if (audio)
                    audio->start();
                if (desk)
                    desk->setViewer(true);
            }
            break;
        case DS_BYE:
            fprintf(stderr, "deskshell: stream off after %u frames, render %.1f ms, "
                    "convert %.1f ms, copy %.1f ms\n", framesSent, renderMs, readbackMs, copyMs);
            streaming = false;
            releaseInput();
            if (audio)
                audio->stop();
            if (desk)
                desk->setViewer(false);
            break;
        case DS_RELEASE:
            if (n >= 1 && p[0] < SLOTS)
                frames.busy[p[0]] = false;
            break;
        case DS_REDRAW:
            forceFrame = true;
            break;
        case DS_MOVE:
            if (n >= 4)
                mouse(QEvent::MouseMove, QPointF(i16(p), i16(p + 2)), Qt::NoButton);
            break;
        case DS_BUTTON:
            if (n >= 2) {
                static const Qt::MouseButton map[] = { Qt::LeftButton, Qt::MiddleButton,
                                                       Qt::RightButton };
                if (p[0] < 3)
                    mouse(p[1] ? QEvent::MouseButtonPress : QEvent::MouseButtonRelease,
                          pointer, map[p[0]]);
            }
            break;
        case DS_WHEEL:
            if (n >= 2) {
                QPoint angle(-(int8_t)p[0] * 120, -(int8_t)p[1] * 120);
                QWheelEvent ev(pointer, pointer, QPoint(), angle, buttons, modifiers(),
                               Qt::NoScrollPhase, false);
                QCoreApplication::sendEvent(&win, &ev);
            }
            break;
        case DS_KEY:
            if (n >= 3)
                key(u16(p), p[2]);
            break;
        case DS_TEXT:
            // Later: typed text from on-screen keyboards.
            break;
        case DS_CLIPBOARD:
            if (comp)
                comp->setClipboardText(QString::fromUtf8((const char *)p, n));
            break;
        case DS_LAUNCH:
            if (root && n > 0)
                QMetaObject::invokeMethod(root, "activateApp",
                                          Q_ARG(QVariant, QString::fromUtf8((const char *)p, n)));
            break;
        }
    }

    // --- input ------------------------------------------------------------------

    Qt::KeyboardModifiers modifiers() const
    {
        Qt::KeyboardModifiers m;
        if (!kstate)
            return m;
        if (xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0)
            m |= Qt::ShiftModifier;
        if (xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0)
            m |= Qt::ControlModifier;
        if (xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0)
            m |= Qt::AltModifier;
        if (xkb_state_mod_name_is_active(kstate, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0)
            m |= Qt::MetaModifier;
        return m;
    }

    void mouse(QEvent::Type type, const QPointF &pos, Qt::MouseButton button)
    {
        pointer = QPointF(qBound(0.0, pos.x(), size.width() - 1.0),
                          qBound(0.0, pos.y(), size.height() - 1.0));
        if (type == QEvent::MouseButtonPress)
            buttons |= button;
        else if (type == QEvent::MouseButtonRelease)
            buttons &= ~button;
        QMouseEvent ev(type, pointer, pointer, pointer, button, buttons, modifiers(),
                       Qt::MouseEventNotSynthesized);
        QCoreApplication::sendEvent(&win, &ev);
        updateCursor();
        // Events sent straight to the window skip Qt's input queue, which is
        // what notices double clicks: do it here (press, release, press,
        // double click, release -- Qt's order).
        if (type == QEvent::MouseButtonPress) {
            const bool dbl = button == lastPressButton && lastPress.isValid() &&
                             lastPress.elapsed() < QGuiApplication::styleHints()->mouseDoubleClickInterval() &&
                             (pointer - lastPressPos).manhattanLength() <= 5;
            if (dbl) {
                QMouseEvent dc(QEvent::MouseButtonDblClick, pointer, pointer, pointer, button,
                               buttons, modifiers(), Qt::MouseEventNotSynthesized);
                QCoreApplication::sendEvent(&win, &dc);
                lastPress.invalidate(); // a third click starts over
            } else {
                lastPress.restart();
                lastPressPos = pointer;
                lastPressButton = button;
            }
        }
    }
    QElapsedTimer lastPress;
    QPointF lastPressPos;
    Qt::MouseButton lastPressButton = Qt::NoButton;

    QSet<int> heldKeys;

    void key(uint16_t code, bool pressed)
    {
        const xkb_keycode_t kc = code + 8;
        if (pressed)
            heldKeys.insert(code);
        else
            heldKeys.remove(code);
        QString text;
        xkb_keysym_t sym = XKB_KEY_NoSymbol;
        if (kstate) {
            sym = xkb_state_key_get_one_sym(kstate, kc);
            char utf8[16] = "";
            xkb_state_key_get_utf8(kstate, kc, utf8, sizeof(utf8));
            text = QString::fromUtf8(utf8);
        }
        Qt::KeyboardModifiers mods = modifiers();
        if (kstate)
            xkb_state_update_key(kstate, kc, pressed ? XKB_KEY_DOWN : XKB_KEY_UP);
        if (shellShortcut(code, pressed, mods)) {
            syncModifiers();
            return;
        }
        if (text.size() == 1 && text.at(0).unicode() < 0x20)
            text.clear(); // control characters (Ctrl+letter, Esc, Enter...)
        QKeyEvent ev(pressed ? QEvent::KeyPress : QEvent::KeyRelease, qtKey(sym, text), mods,
                     kc, sym, 0, text);
        static const bool debug = qEnvironmentVariableIsSet("DESKSHELL_DEBUG_KEYS");
        if (debug && pressed) {
            QQuickItem *f = win.activeFocusItem();
            fprintf(stderr, "deskshell: key %u -> %s %s (window active %d)\n", code,
                    f ? f->metaObject()->className() : "none",
                    f ? qPrintable(f->objectName()) : "", win.isActive());
        }
        QCoreApplication::sendEvent(&win, &ev);
        syncModifiers(); // after the key itself, as compositors do
    }

    // Super alone toggles the app menu, Alt+Tab cycles windows, Alt+F4 closes
    // one; those keys do not reach the apps.
    bool superAlone = false;
    bool shellShortcut(uint16_t code, bool pressed, Qt::KeyboardModifiers mods)
    {
        const bool super = code == 125 || code == 126;
        if (super) {
            if (pressed)
                superAlone = true;
            else if (superAlone)
                QMetaObject::invokeMethod(root, "toggleMenu");
            return false; // apps may still want to see Super itself
        }
        if (pressed)
            superAlone = false;
        if ((mods & Qt::AltModifier) && (code == 15 || code == 62)) { // Tab, F4
            if (pressed)
                QMetaObject::invokeMethod(root, code == 15 ? "cycleWindows" : "closeFocused");
            return true;
        }
        return false;
    }

    // --- the viewer's pointer shape ---------------------------------------------
    // Over a client: the cursor surface it set (wl_pointer.set_cursor), as a
    // picture; over our own items: the shape QML asked for. The browser
    // shows it as its own pointer (CSS), so it moves without stream delay.
    QWaylandSeat *seat = nullptr;
    QWaylandView cursorView;
    QPoint cursorHot;
    QMetaObject::Connection cursorRedraw;
    QString clientCursorCss = "default", lastCursorCss;

    void watchCursor(QWaylandCompositor *comp)
    {
        seat = comp->defaultSeat();
        if (!seat)
            return;
        QObject::connect(seat, &QWaylandSeat::cursorSurfaceRequest,
                         [this](QWaylandSurface *surface, int hx, int hy) {
            if (qEnvironmentVariableIsSet("DESKSHELL_DEBUG_CURSOR"))
                fprintf(stderr, "deskshell: client cursor surface %p hot %d,%d\n",
                        (void *)surface, hx, hy);
            cursorView.setSurface(surface);
            cursorHot = QPoint(hx, hy);
            // One redraw connection, to the current cursor surface only
            // (a lambda cannot be deduplicated by Qt::UniqueConnection).
            QObject::disconnect(cursorRedraw);
            if (surface)
                cursorRedraw = QObject::connect(surface, &QWaylandSurface::redraw, &cursorView,
                                                [this] { updateClientCursor(); updateCursor(); });
            updateClientCursor();
            updateCursor();
        });
        // Entering a surface, QtWayland says "no modifiers": say ours again.
        QObject::connect(seat, &QWaylandSeat::keyboardFocusChanged, [this] {
            sentMods = ~0u;
            syncModifiers();
            if (this->comp)
                this->comp->offerPending();
        });
    }

    // The apps' Shift/Ctrl/Alt state (see deskshell_send_modifiers).
    uint32_t sentMods = ~0u;
    void syncModifiers()
    {
        if (!kstate || !seat || !seat->keyboardFocus() || !seat->keyboardFocus()->client())
            return;
        const uint32_t dep = xkb_state_serialize_mods(kstate, XKB_STATE_MODS_DEPRESSED);
        const uint32_t lat = xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LATCHED);
        const uint32_t lock = xkb_state_serialize_mods(kstate, XKB_STATE_MODS_LOCKED);
        const uint32_t grp = xkb_state_serialize_layout(kstate, XKB_STATE_LAYOUT_EFFECTIVE);
        const uint32_t all = dep | lat << 8 | lock << 16 | grp << 24;
        if (all == sentMods)
            return;
        sentMods = all;
        deskshell_send_modifiers(seat->keyboardFocus()->client()->client(), dep, lat, lock, grp);
    }

    // Reads a client's GPU buffer back through a texture and an FBO.
    QImage textureImage(const QWaylandBufferRef &ref)
    {
        if (!ctx.makeCurrent(&surf))
            return QImage();
        QOpenGLTexture *tex = ref.toOpenGLTexture();
        const QSize sz = ref.size();
        if (qEnvironmentVariableIsSet("DESKSHELL_DEBUG_CURSOR"))
            fprintf(stderr, "deskshell: cursor texture %p id %u target %#x size %dx%d fmt %d\n",
                    (void *)tex, tex ? tex->textureId() : 0, tex ? (unsigned)tex->target() : 0,
                    sz.width(), sz.height(), (int)ref.bufferFormatEgl());
        if (!tex || sz.isEmpty() || sz.width() > 256 || sz.height() > 256)
            return QImage();
        auto *f = ctx.functions();
        GLuint fb = 0;
        f->glGenFramebuffers(1, &fb);
        f->glBindFramebuffer(GL_FRAMEBUFFER, fb);
        f->glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex->target(),
                                  tex->textureId(), 0);
        QImage img(sz, QImage::Format_RGBA8888);
        const GLenum st = f->glCheckFramebufferStatus(GL_FRAMEBUFFER);
        if (qEnvironmentVariableIsSet("DESKSHELL_DEBUG_CURSOR"))
            fprintf(stderr, "deskshell: cursor fbo status %#x\n", st);
        if (st == GL_FRAMEBUFFER_COMPLETE)
            f->glReadPixels(0, 0, sz.width(), sz.height(), GL_RGBA, GL_UNSIGNED_BYTE, img.bits());
        else
            img = QImage();
        f->glBindFramebuffer(GL_FRAMEBUFFER, 0);
        f->glDeleteFramebuffers(1, &fb);
        win.resetOpenGLState();
        // GL rows are bottom-up only when the buffer's origin says so.
        if (!img.isNull() && ref.origin() == QWaylandSurface::OriginBottomLeft)
            img = img.mirrored();
        return img;
    }

    void updateClientCursor()
    {
        if (!cursorView.surface()) {
            clientCursorCss = "none"; // the client hid the pointer
            return;
        }
        cursorView.advance(); // a plain view takes the new buffer only when told
        const QWaylandBufferRef ref = cursorView.currentBuffer();
        QImage img = ref.image();
        if (img.isNull() && ref.hasContent())
            img = textureImage(ref); // a GPU buffer (libhybris), not shared memory
        if (qEnvironmentVariableIsSet("DESKSHELL_DEBUG_CURSOR"))
            fprintf(stderr, "deskshell: cursor buffer: content %d, shm %d, image %dx%d\n",
                    cursorView.surface()->hasContent(), cursorView.currentBuffer().isSharedMemory(),
                    img.width(), img.height());
        if (img.isNull())
            return; // no content yet: keep the last one
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        img.save(&buf, "PNG");
        clientCursorCss = QString("url(data:image/png;base64,%1) %2 %3, default")
                              .arg(QString::fromLatin1(png.toBase64()))
                              .arg(cursorHot.x()).arg(cursorHot.y());
    }

    static const char *cssFor(Qt::CursorShape s)
    {
        switch (s) {
        case Qt::IBeamCursor: return "text";
        case Qt::PointingHandCursor: return "pointer";
        case Qt::SizeHorCursor: return "ew-resize";
        case Qt::SizeVerCursor: return "ns-resize";
        case Qt::SizeFDiagCursor: return "nwse-resize";
        case Qt::SizeBDiagCursor: return "nesw-resize";
        case Qt::SizeAllCursor: return "move";
        case Qt::ClosedHandCursor: return "grabbing";
        case Qt::OpenHandCursor: return "grab";
        case Qt::ForbiddenCursor: return "not-allowed";
        case Qt::WaitCursor: return "wait";
        case Qt::BusyCursor: return "progress";
        case Qt::CrossCursor: return "crosshair";
        case Qt::BlankCursor: return "none";
        default: return "default";
        }
    }

    void updateCursor()
    {
        // The pointer's own focus (the seat's mouseFocus stays empty here).
        const bool overClient = seat && seat->pointer() && seat->pointer()->mouseFocus();
        const QString css = overClient ? clientCursorCss
                                       : QString::fromLatin1(cssFor(win.cursor().shape()));
        static const bool debug = qEnvironmentVariableIsSet("DESKSHELL_DEBUG_CURSOR");
        if (debug && css != lastCursorCss)
            fprintf(stderr, "deskshell: cursor over %s: %.40s\n",
                    overClient ? "client" : "shell", qPrintable(css));
        if (css == lastCursorCss || client < 0)
            return;
        lastCursorCss = css;
        QByteArray u = css.toUtf8();
        if (u.size() >= DS_MAX_MSG - 16)
            u = "default"; // a picture too big for a message: the plain arrow
        send(DS_CURSOR, u.constData(), u.size());
    }

    void releaseInput()
    {
        lastPress.invalidate(); // the next viewer's first click is not a double one
        for (int code : QSet<int>(heldKeys))
            key(code, false);
        for (Qt::MouseButton b : { Qt::LeftButton, Qt::MiddleButton, Qt::RightButton })
            if (buttons & b)
                mouse(QEvent::MouseButtonRelease, pointer, b);
    }
};

int main(int argc, char **argv)
{
    // SIGTERM/SIGINT: a clean exit (systemd stop). A handler that writes to
    // a pipe (self-pipe), read in the event loop. Not signalfd: that needs the
    // signals blocked, and the mask is inherited by every program we start
    // (dbus-monitor, parec, pactl...), which then ignore systemd's SIGTERM
    // and hold the unit in "deactivating" for 90 s after a crash.
    QGuiApplication app(argc, argv);
    static int sigPipe[2] = { -1, -1 };
    if (pipe2(sigPipe, O_NONBLOCK | O_CLOEXEC) == 0) {
        struct sigaction sa = {};
        sa.sa_handler = [](int) {
            const int e = errno;
            const char c = 1;
            (void)!write(sigPipe[1], &c, 1);
            errno = e;
        };
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        sigaction(SIGTERM, &sa, nullptr);
        sigaction(SIGINT, &sa, nullptr);
    } else {
        fprintf(stderr, "deskshell: no signal pipe; SIGTERM ends us abruptly\n");
    }
    QSocketNotifier sigNotifier(sigPipe[0], QSocketNotifier::Read);
    QObject::connect(&sigNotifier, &QSocketNotifier::activated, [&] {
        char buf[16];
        while (read(sigPipe[0], buf, sizeof(buf)) > 0) {}
        fprintf(stderr, "deskshell: stopping\n");
        app.quit();
    });
    Shell shell;
    QSize start(qEnvironmentVariableIntValue("DESKSHELL_W") ?: 1920,
                qEnvironmentVariableIntValue("DESKSHELL_H") ?: 1080);
    if (!shell.init(start)) {
        fprintf(stderr, "deskshell: no GL\n");
        return 1;
    }
    qmlRegisterType<DeskCompositor>("Deskshell", 1, 0, "DeskCompositor");
    QQmlEngine engine;
    // Wayland socket: app sandboxes allow $XDG_RUNTIME_DIR/wayland-[0-9]*.
    DeskApi desk(qEnvironmentVariable("DESKSHELL_SOCKET", QStringLiteral("wayland-9")),
                 qEnvironmentVariableIntValue("DESKSHELL_GU") ?: 10);
    engine.rootContext()->setContextProperty("desk", &desk);
    SysMon sysmon; // the system monitor window's numbers (qml/SystemMonitor.qml)
    engine.rootContext()->setContextProperty("sysmon", &sysmon);
    shell.sysmon = &sysmon;
    shell.desk = &desk;
    DeskAudio audio;
    audio.ensureSink();
    audio.onPacket = [&](const QByteArray &p) {
        if (shell.streaming)
            shell.send(DS_AUDIO, p.constData(), p.size());
    };
    shell.audio = &audio;
    QString qml = qEnvironmentVariable("DESKSHELL_QML",
                                       QStringLiteral("/usr/share/deskshell/Desktop.qml"));
    if (!shell.load(qml, engine))
        return 1;
    if (auto *comp = shell.root->findChild<QWaylandCompositor *>()) {
        deskshell_name_seats(comp->display());
        shell.watchCursor(comp);
        shell.comp = qobject_cast<DeskCompositor *>(comp);
        if (shell.comp)
            QObject::connect(shell.comp, &DeskCompositor::clipboardText, [&](const QString &t) {
                QByteArray b = t.toUtf8();
                if (shell.streaming && b.size() < DS_MAX_MSG)
                    shell.send(DS_CLIPBOARD_CHANGED, b.constData(), b.size());
            });
    }
    else
        fprintf(stderr, "deskshell: no compositor in the QML\n");

    QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
    if (runtime.isEmpty())
        runtime = "/tmp";
    // DESKSHELL_CONTROL: another control socket (a second instance for tests).
    QByteArray control = qgetenv("DESKSHELL_CONTROL");
    if (control.isEmpty())
        control = runtime + "/" DS_SOCKET_NAME;
    if (!shell.listen(control))
        return 1;

    QByteArray shot = qgetenv("DESKSHELL_SHOT");
    if (shot.isEmpty())
        shot = "/tmp/deskshell.rgba";
    QTimer tick;
    QObject::connect(&tick, &QTimer::timeout, [&] {
        shell.tick();
        shell.shotIfRequested(shot);
        shell.stateIfRequested(shot);
        // Fast polling only while something is due: a frame to draw or one
        // on its way back from the GPU. Otherwise wake rarely; a scene
        // change (below) brings the fast pace back at once.
        const bool busy = shell.streaming &&
                          (shell.dirty || shell.forceFrame || shell.nv12.pending());
        int want = busy ? 2 : (shell.streaming ? 50 : 200);
        if (tick.interval() != want)
            tick.setInterval(want);
    });
    tick.setTimerType(Qt::PreciseTimer);
    tick.start(2);
    auto wake = [&] {
        if (shell.streaming && tick.interval() != 2)
            tick.start(2);
    };
    QObject::connect(&shell.rc, &QQuickRenderControl::renderRequested, &tick, wake);
    QObject::connect(&shell.rc, &QQuickRenderControl::sceneChanged, &tick, wake);
    const int rc = app.exec();
    shell.audio = nullptr; // destroyed before the shell
    shell.sysmon = nullptr;
    return rc;
}
