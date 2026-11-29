// The QML WaylandCompositor with one addition: the desktop's clipboard.
//
// Watches the QtWayland selection source and says when the apps' clipboard
// text changed. The rest copies what QtWayland's own QML type adds to
// QWaylandQuickCompositor (the `data` default property and `extensions`), so
// Desktop.qml uses it the same way.
#ifndef DESKSHELL_DESKCOMPOSITOR_H
#define DESKSHELL_DESKCOMPOSITOR_H

#include <QMimeData>
#include <QHash>
#include <QQmlListProperty>
#include <QSocketNotifier>
#include <QTimer>
#include <QWaylandCompositorExtension>
#include <QWaylandClient>
#include <QWaylandQuickCompositor>
#include <QWaylandSeat>
#include <QWaylandSurface>
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include "seatname.h"

class DeskCompositor : public QWaylandQuickCompositor
{
    Q_OBJECT
    Q_PROPERTY(QQmlListProperty<QWaylandCompositorExtension> extensions READ extensions)
    Q_PROPERTY(QQmlListProperty<QObject> data READ data DESIGNABLE false)
    Q_CLASSINFO("DefaultProperty", "data")
public:
    DeskCompositor()
    {
        m_readTimeout.setSingleShot(true);
        m_readTimeout.setInterval(2000);
        connect(&m_readTimeout, &QTimer::timeout, this, &DeskCompositor::cancelRead);
    }

    ~DeskCompositor() override
    {
        cancelRead();
        if (m_protocolLogger)
            wl_protocol_logger_destroy(m_protocolLogger);
        for (Source *source : m_sources) {
            wl_list_remove(&source->destroy.link);
            delete source;
        }
    }

    void create() override
    {
        QWaylandQuickCompositor::create();
        // Observe selection requests without replacing QtWayland's dispatchers.
        m_protocolLogger = wl_display_add_protocol_logger(display(), &DeskCompositor::logProtocol,
                                                          this);
    }

    QQmlListProperty<QObject> data() { return QQmlListProperty<QObject>(this, &m_objects); }
    QQmlListProperty<QWaylandCompositorExtension> extensions()
    {
        return QQmlListProperty<QWaylandCompositorExtension>(
            this, this, &DeskCompositor::appendExt, &DeskCompositor::countExt,
            &DeskCompositor::atExt, &DeskCompositor::clearExt);
    }

    // Puts text on the apps' clipboard (from the viewer's computer).
    // QtWayland 5.15 offers it to the focused client at once and crashes if
    // that client has no wl_data_device: then it waits for the next focus
    // change (see offerPending).
    void setClipboardText(const QString &text)
    {
        m_pending = text;
        m_hasPending = true;
        offerPending();
    }
    void offerPending()
    {
        if (!m_hasPending)
            return;
        QWaylandSurface *focus = defaultSeat() ? defaultSeat()->keyboardFocus() : nullptr;
        if (focus && !deskshell_client_has(focus->client()->client(), "wl_data_device"))
            return;
        m_hasPending = false;
        QMimeData mime;
        mime.setText(m_pending);
        overrideSelection(&mime);
    }

signals:
    // An app copied text (not echoed for text that came from the viewer).
    void clipboardText(const QString &text);

protected:
    void retainedSelectionReceived(QMimeData *) override
    {
        // retainedSelection is deliberately disabled; Qt's reader is unbounded.
    }

private:
    static constexpr int MaxSelectionBytes = 1024 * 1024;

    struct Source {
        wl_listener destroy;
        DeskCompositor *compositor;
        wl_resource *resource;
        QStringList mimeTypes;
    };

    static void logProtocol(void *data, wl_protocol_logger_type direction,
                            const wl_protocol_logger_message *message)
    {
        if (direction != WL_PROTOCOL_LOGGER_REQUEST)
            return;
        auto *compositor = static_cast<DeskCompositor *>(data);
        const char *interface = wl_resource_get_class(message->resource);
        const char *request = message->message->name;
        if (qstrcmp(interface, "wl_data_source") == 0 && qstrcmp(request, "offer") == 0) {
            compositor->addMimeType(message->resource,
                                    QString::fromUtf8(message->arguments[0].s));
        } else if (qstrcmp(interface, "wl_data_device") == 0
                   && qstrcmp(request, "set_selection") == 0) {
            auto *resource = reinterpret_cast<wl_resource *>(message->arguments[0].o);
            compositor->selectionChanged(resource);
        }
    }

    static void sourceDestroyed(wl_listener *listener, void *)
    {
        auto *source = reinterpret_cast<Source *>(listener);
        source->compositor->m_sources.remove(source->resource);
        if (source->compositor->m_selectionSource == source->resource) {
            source->compositor->m_selectionSource = nullptr;
            source->compositor->cancelRead();
        }
        wl_list_remove(&source->destroy.link);
        delete source;
    }

    void addMimeType(wl_resource *resource, const QString &mime)
    {
        Source *source = m_sources.value(resource);
        if (!source) {
            source = new Source;
            source->destroy.notify = &DeskCompositor::sourceDestroyed;
            source->compositor = this;
            source->resource = resource;
            wl_resource_add_destroy_listener(resource, &source->destroy);
            m_sources.insert(resource, source);
        }
        source->mimeTypes.append(mime);
    }

    void selectionChanged(wl_resource *resource)
    {
        if (resource == m_selectionSource)
            return;
        cancelRead();
        m_selectionSource = resource;
        Source *source = m_sources.value(resource);
        if (!source)
            return;

        static const QStringList preferred = {
            QStringLiteral("text/plain;charset=utf-8"), QStringLiteral("text/plain"),
            QStringLiteral("UTF8_STRING"), QStringLiteral("TEXT"), QStringLiteral("STRING")
        };
        for (const QString &mime : preferred) {
            if (source->mimeTypes.contains(mime)) {
                readSelection(resource, mime);
                return;
            }
        }
    }

    void readSelection(wl_resource *source, const QString &mime)
    {
        int fds[2];
        if (pipe(fds) != 0)
            return;
        if (fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK) == -1) {
            close(fds[0]);
            close(fds[1]);
            return;
        }
        fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        fcntl(fds[1], F_SETFD, FD_CLOEXEC);

        m_readFd = fds[0];
        m_readMime = mime;
        m_readData.clear();
        m_readNotifier = new QSocketNotifier(m_readFd, QSocketNotifier::Read, this);
        connect(m_readNotifier, &QSocketNotifier::activated, this,
                [this] { readAvailable(); });
        m_readTimeout.start();
        wl_data_source_send_send(source, mime.toUtf8().constData(), fds[1]);
        close(fds[1]);
    }

    void readAvailable()
    {
        char chunk[65536];
        for (;;) {
            const int remaining = MaxSelectionBytes - m_readData.size();
            const size_t wanted = remaining < static_cast<int>(sizeof(chunk))
                    ? static_cast<size_t>(remaining + 1) : sizeof(chunk);
            const ssize_t size = read(m_readFd, chunk, wanted);
            if (size > 0) {
                if (size > MaxSelectionBytes - m_readData.size()) {
                    cancelRead();
                    return;
                }
                m_readData.append(chunk, static_cast<int>(size));
                continue;
            }
            if (size == 0) {
                const QByteArray data = m_readData;
                const bool latin1 = m_readMime == QStringLiteral("STRING");
                cancelRead();
                emit clipboardText(latin1 ? QString::fromLatin1(data)
                                          : QString::fromUtf8(data));
                return;
            }
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK)
                cancelRead();
            return;
        }
    }

    void cancelRead()
    {
        m_readTimeout.stop();
        delete m_readNotifier;
        m_readNotifier = nullptr;
        if (m_readFd != -1)
            close(m_readFd);
        m_readFd = -1;
        m_readData.clear();
        m_readMime.clear();
    }

    static int countExt(QQmlListProperty<QWaylandCompositorExtension> *l)
    {
        return static_cast<DeskCompositor *>(l->data)->extension_vector.size();
    }
    static QWaylandCompositorExtension *atExt(QQmlListProperty<QWaylandCompositorExtension> *l,
                                              int i)
    {
        return static_cast<DeskCompositor *>(l->data)->extension_vector.at(i);
    }
    static void appendExt(QQmlListProperty<QWaylandCompositorExtension> *l,
                          QWaylandCompositorExtension *e)
    {
        e->setExtensionContainer(static_cast<DeskCompositor *>(l->data));
    }
    static void clearExt(QQmlListProperty<QWaylandCompositorExtension> *l)
    {
        static_cast<DeskCompositor *>(l->data)->extension_vector.clear();
    }

    QList<QObject *> m_objects;
    wl_protocol_logger *m_protocolLogger = nullptr;
    QHash<wl_resource *, Source *> m_sources;
    wl_resource *m_selectionSource = nullptr;
    QTimer m_readTimeout;
    QSocketNotifier *m_readNotifier = nullptr;
    QByteArray m_readData;
    QString m_readMime;
    int m_readFd = -1;
    QString m_pending;
    bool m_hasPending = false;
};

#endif
