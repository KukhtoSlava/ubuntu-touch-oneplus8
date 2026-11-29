#include "deskapi.h"

#include <QDateTime>
#include <QCoreApplication>
#include <QDir>
#include <QSet>
#include <QFileInfo>
#include <unistd.h>
#include <QRegExp>
#include <QFile>
#include <QTimeZone>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTextStream>
#include <QUrl>
#include <algorithm>
#include <ctime>
#include <functional>
#include <QTimer>
#include <cstdio>

static QString unitName(const QString &appId);
static QString phoneUnit(const QString &appId);

// Stops an app's unit on the phone once Lomiri has caught up with it. Stopped
// right after it started (content-hub starts the peer there; we see it within
// ~200 ms), the unit is gone before Lomiri looks it up ("NoSuchUnit") and
// Lomiri keeps the app's starting splash on the phone's screen for good. So:
// wait until the unit has been active for 1.5 s (at most ~6 s), then stop it.
static void stopPhoneUnitSettled(QObject *ctx, const QString &unit, std::function<void()> done,
                                 int triesLeft = 24)
{
    auto *q = new QProcess(ctx);
    QObject::connect(q, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), ctx,
                     [ctx, q, unit, done, triesLeft](int, QProcess::ExitStatus) {
        q->deleteLater();
        bool active = false;
        qint64 since = 0; // monotonic, µs
        for (const QString &l : QString::fromUtf8(q->readAllStandardOutput()).split('\n')) {
            if (l.trimmed() == QLatin1String("ActiveState=active"))
                active = true;
            else if (l.startsWith(QLatin1String("ActiveEnterTimestampMonotonic=")))
                since = l.mid(l.indexOf('=') + 1).trimmed().toLongLong();
        }
        timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const qint64 now = ts.tv_sec * 1000000ll + ts.tv_nsec / 1000;
        if (active && since > 0 && now - since < 1500000 && triesLeft > 0) {
            QTimer::singleShot(250, ctx, [ctx, unit, done, triesLeft] {
                stopPhoneUnitSettled(ctx, unit, done, triesLeft - 1);
            });
            return;
        }
        auto *stop = new QProcess(ctx);
        QObject::connect(stop, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), ctx,
                         [stop, done](int, QProcess::ExitStatus) {
            stop->deleteLater();
            done();
        });
        stop->start("systemctl", { "--user", "stop", unit });
    });
    q->start("systemctl", { "--user", "show", "-p", "ActiveState", "-p",
                            "ActiveEnterTimestampMonotonic", unit });
}

static qint64 androidNoWindowMs();

DeskApi::DeskApi(const QString &socketName, int gridUnit, QObject *parent)
    : QObject(parent), m_socket(socketName), m_gridUnit(gridUnit)
{
    reloadApps();
    // New apps (an installed click package, Android's apps once Waydroid
    // has listed them) show up in the menu without restarting the desktop.
    const QString apps = QDir::homePath() + "/.local/share/applications";
    QDir().mkpath(apps);
    m_appsWatcher.addPath(apps);
    m_appsReload.setSingleShot(true);
    m_appsReload.setInterval(1000);
    connect(&m_appsWatcher, &QFileSystemWatcher::directoryChanged, &m_appsReload,
            QOverload<>::of(&QTimer::start));
    connect(&m_appsReload, &QTimer::timeout, this, &DeskApi::reloadApps);
    m_androidIdle.setInterval(int(qMin<qint64>(60000, androidNoWindowMs() / 5)));
    connect(&m_androidIdle, &QTimer::timeout, this, &DeskApi::checkAndroidIdle);
    readBattery();
    connect(&m_batteryTimer, &QTimer::timeout, this, &DeskApi::readBattery);
    m_batteryTimer.start(30000);
    watchContentHub();
}

// --- content-hub ------------------------------------------------------------
// An app asks content-hub for a peer (pick a picture from Gallery, share
// to...). content-hub starts the peer through the phone's launcher, so it
// opens on the phone's screen. When the asking app runs on this desktop,
// close that copy and start the peer here instead; it fetches the pending
// transfer from content-hub itself once it is up.

void DeskApi::checkHubAskers()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_hubAskers.begin(); it != m_hubAskers.end();) {
        if (it.value() < now) {
            it = m_hubAskers.erase(it);
            continue;
        }
        const QString asker = it.key();
        const QString unit = phoneUnit(asker);
        if (!unit.isEmpty() && runningHere(asker)) {
            fprintf(stderr, "deskshell: content-hub returned to %s on the phone; it is here\n",
                    qPrintable(asker));
            stopPhoneUnitSettled(this, unit, [] {});
            emit launchRequested(asker); // raise ours
            // Once: opened on the phone again later is the user's choice.
            it = m_hubAskers.erase(it);
            continue;
        }
        ++it;
    }
    if (m_hubAskers.isEmpty())
        m_hubAskerTimer.stop();
}

void DeskApi::watchContentHub()
{
    connect(&m_hubAskerTimer, &QTimer::timeout, this, &DeskApi::checkHubAskers);
    m_hubMonitor = new QProcess(this);
    m_hubMonitor->setProcessChannelMode(QProcess::MergedChannels);
    connect(m_hubMonitor, &QProcess::readyRead, this, [this] {
        m_hubBuffer += m_hubMonitor->readAll();
        int nl;
        while ((nl = m_hubBuffer.indexOf('\n')) >= 0) {
            onContentHubLine(QString::fromUtf8(m_hubBuffer.left(nl)));
            m_hubBuffer.remove(0, nl + 1);
        }
    });
    connect(m_hubMonitor, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus) {
        QTimer::singleShot(5000, this, [this] { m_hubMonitor->start(); }); // keep watching
    });
    m_hubMonitor->setProgram("dbus-monitor");
    m_hubMonitor->setArguments({ "--session",
        "type='method_call',interface='com.lomiri.content.dbus.Service',member='CreateImportFromPeer'",
        "type='method_call',interface='com.lomiri.content.dbus.Service',member='CreateExportToPeer'",
        "type='method_call',interface='com.lomiri.content.dbus.Service',member='CreateShareToPeer'" });
    m_hubMonitor->start();
}

void DeskApi::onContentHubLine(const QString &line)
{
    // "method call ... member=CreateImportFromPeer" then string arguments:
    // the peer, the asking app, the content type.
    const int m = line.indexOf("member=Create");
    if (line.startsWith("method call") && m >= 0) {
        m_hubMember = line.mid(m + 7).section(' ', 0, 0);
        m_hubArgs.clear();
        return;
    }
    if (m_hubMember.isEmpty())
        return;
    const QString t = line.trimmed();
    if (!t.startsWith("string \""))
        return;
    m_hubArgs << t.mid(8, t.size() - 9);
    if (m_hubArgs.size() < 2)
        return;
    const QString peer = m_hubArgs.at(0), asker = m_hubArgs.at(1);
    fprintf(stderr, "deskshell: content-hub %s: %s asks %s%s\n", qPrintable(m_hubMember),
            qPrintable(asker), qPrintable(peer), runningHere(asker) ? " (from here)" : "");
    m_hubMember.clear();
    if (runningHere(asker) && m_byId.contains(peer)) {
        redirectPeer(peer, 40);
        m_hubAskers.insert(asker, QDateTime::currentMSecsSinceEpoch() + 10 * 60 * 1000);
        if (!m_hubAskerTimer.isActive())
            m_hubAskerTimer.start(1000);
    }
}

bool DeskApi::runningHere(const QString &appId) const
{
    QProcess p;
    p.start("systemctl", { "--user", "list-units", "--plain", "--no-legend", "--state=running",
                           "deskshell-app-*" });
    if (!p.waitForFinished(3000))
        return false;
    return QString::fromLocal8Bit(p.readAllStandardOutput())
        .contains("deskshell-app-" + unitName(appId) + "-");
}

// Wait for the phone's launcher to start the peer (it does so right after
// the request), then move it here. Polls for up to ~8 s.
void DeskApi::redirectPeer(const QString &peer, int triesLeft)
{
    const QString unit = phoneUnit(peer);
    if (unit.isEmpty()) {
        if (triesLeft > 0)
            QTimer::singleShot(200, this, [this, peer, triesLeft] { redirectPeer(peer, triesLeft - 1); });
        else if (runningHere(peer))
            emit launchRequested(peer); // it was already here: just raise it
        return;
    }
    fprintf(stderr, "deskshell: %s opened on the phone for a desktop app, moving it here\n",
            qPrintable(peer));
    stopPhoneUnitSettled(this, unit, [this, peer] { emit launchRequested(peer); });
}

// Minimal .desktop reader: the [Desktop Entry] group, untranslated keys and
// Name[lang] for the current locale.
static QHash<QString, QString> readDesktop(const QString &path)
{
    QHash<QString, QString> out;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return out;
    QTextStream in(&f);
    in.setCodec("UTF-8");
    bool entry = false;
    while (!in.atEnd()) {
        QString line = in.readLine().trimmed();
        if (line.startsWith('[')) {
            entry = line == QLatin1String("[Desktop Entry]");
            continue;
        }
        int eq = line.indexOf('=');
        if (!entry || eq <= 0 || line.startsWith('#'))
            continue;
        out.insert(line.left(eq).trimmed(), line.mid(eq + 1).trimmed());
    }
    return out;
}

static QString localized(const QHash<QString, QString> &d, const QString &key)
{
    QString lang = QLocale().name(); // e.g. ru_RU
    for (const QString &k : { key + "[" + lang + "]", key + "[" + lang.left(2) + "]" })
        if (d.contains(k))
            return d.value(k);
    return d.value(key);
}

static QString findIcon(const QString &icon, const QString &dir)
{
    if (icon.isEmpty())
        return QString();
    if (icon.startsWith('/'))
        return QUrl::fromLocalFile(icon).toString();
    if (!dir.isEmpty()) {
        QString p = dir + "/" + icon;
        if (QFile::exists(p))
            return QUrl::fromLocalFile(p).toString();
    }
    for (const char *base : { "/usr/share/icons/suru/apps/scalable/",
                              "/usr/share/icons/hicolor/scalable/apps/",
                              "/usr/share/icons/suru/apps/256/",
                              "/usr/share/icons/hicolor/256x256/apps/",
                              "/usr/share/pixmaps/" })
        for (const char *ext : { ".svg", ".png" }) {
            QString p = QString::fromLatin1(base) + icon + ext;
            if (QFile::exists(p))
                return QUrl::fromLocalFile(p).toString();
        }
    return QString();
}

void DeskApi::reloadApps()
{
    m_apps.clear();
    m_byId.clear();
    const QString home = QDir::homePath();
    struct Dir { QString path; bool click; };
    // XDG order: the user's entries first; an entry there (even Hidden)
    // stands for the system one with the same file name.
    QSet<QString> seen;
    for (const Dir &dir : { Dir{ home + "/.local/share/applications", true },
                            Dir{ "/usr/share/applications", false } }) {
        for (const QFileInfo &fi : QDir(dir.path).entryInfoList({ "*.desktop" }, QDir::Files)) {
            if (seen.contains(fi.fileName()))
                continue;
            seen.insert(fi.fileName());
            auto d = readDesktop(fi.absoluteFilePath());
            // Phone apps only (what the phone's own launcher shows).
            if (d.value("X-Lomiri-Touch") != "true" || d.value("NoDisplay") == "true" ||
                d.value("Hidden") == "true" ||
                d.value("Type", "Application") != "Application" || d.value("Exec").isEmpty())
                continue;
            // OnlyShowIn / NotShowIn: we show what the phone's Lomiri shows
            // (helpers such as content-hub-send say OnlyShowIn=Old).
            auto lists = [&](const char *key) {
                return d.value(key).split(';', Qt::SkipEmptyParts);
            };
            static const QStringList ours = { "Lomiri", "Unity", "deskshell" };
            const QStringList only = lists("OnlyShowIn"), notIn = lists("NotShowIn");
            auto meets = [&](const QStringList &l) {
                for (const QString &n : ours)
                    if (l.contains(n, Qt::CaseInsensitive))
                        return true;
                return false;
            };
            if ((!only.isEmpty() && !meets(only)) || meets(notIn))
                continue;
            // The phone's own Android launcher (android-phone): Android has
            // an entry of its own here (addAndroidApps).
            if (d.value("Exec").contains("android-phone") || d.value("Exec").startsWith("waydroid"))
                continue;
            QString id = d.value("X-Lomiri-Application-ID", fi.completeBaseName());
            QVariantMap app;
            app["appId"] = id;
            app["name"] = localized(d, "Name");
            app["icon"] = findIcon(d.value("Icon"), d.value("Path"));
            app["exec"] = d.value("Exec");
            app["path"] = d.value("Path");
            app["file"] = fi.absoluteFilePath();
            app["click"] = dir.click;
            app["singleInstance"] = d.value("X-Lomiri-Single-Instance") == "true";
            m_byId.insert(id, app);
            m_apps << app;
        }
    }
    addAndroidApps(seen);
    std::sort(m_apps.begin(), m_apps.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value("name").toString().localeAwareCompare(
                   b.toMap().value("name").toString()) < 0;
    });
    emit appsChanged();
}

void DeskApi::readBattery()
{
    auto read = [](const char *f) {
        QFile file(QString("/sys/class/power_supply/battery/") + f);
        return file.open(QIODevice::ReadOnly) ? QString::fromLatin1(file.readAll()).trimmed()
                                              : QString();
    };
    int level = read("capacity").toInt();
    bool charging = read("status") == "Charging" || read("status") == "Full";
    if (level != m_battery || charging != m_charging) {
        m_battery = level;
        m_charging = charging;
        emit batteryChanged();
    }
}

QProcessEnvironment DeskApi::appEnvironment(const QString &appId) const
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // The phone session's variables (D-Bus, XDG, locale...) come with ours;
    // what ties an app to the phone's display is replaced.
    for (const char *k : { "MIR_SOCKET", "MIR_SERVER_HOST_SOCKET", "MIR_SERVER_NAME",
                           "QT_QPA_EGLFS_INTEGRATION", "QT_QPA_EGLFS_FB",
                           "QT_QPA_EGLFS_WIDTH", "QT_QPA_EGLFS_HEIGHT",
                           "QT_QPA_EGLFS_PHYSICAL_WIDTH", "QT_QPA_EGLFS_PHYSICAL_HEIGHT",
                           "QT_QPA_EGLFS_HIDECURSOR", "QT_WAYLAND_HARDWARE_INTEGRATION",
                           "QT_WAYLAND_CLIENT_BUFFER_INTEGRATION", "DESKSHELL_QML",
                           "DESKSHELL_W", "DESKSHELL_H", "LD_LIBRARY_PATH",
                           "QML2_IMPORT_PATH" })
        env.remove(k);
    env.insert("WAYLAND_DISPLAY", m_socket);
    env.insert("QT_QPA_PLATFORM", "wayland-egl");
    env.insert("EGL_PLATFORM", "wayland");
    env.insert("GRID_UNIT_PX", QString::number(m_gridUnit));
    env.insert("QT_WAYLAND_DISABLE_WINDOWDECORATION", "1");
    env.insert("APP_ID", appId);
    env.insert("DESKTOP_SESSION", "deskshell");
    // Sound goes to the desktop's own sink (audio.h), not the phone's speaker.
    env.insert("PULSE_SINK", "deskshell");
    // libhybris' EGL needs room in the static TLS block when loaded late.
    env.insert("GLIBC_TUNABLES", "glibc.rtld.optional_static_tls=4096000");
    return env;
}

// Exec line -> argv, dropping field codes (%u, %U, %f...).
static QStringList splitExec(const QString &exec)
{
    QStringList out;
    QString cur;
    bool quoted = false, any = false;
    for (int i = 0; i < exec.size(); i++) {
        QChar c = exec.at(i);
        if (c == '"') {
            quoted = !quoted;
            any = true;
        } else if (c == '\\' && i + 1 < exec.size()) {
            cur += exec.at(++i);
            any = true;
        } else if (c.isSpace() && !quoted) {
            if (any)
                out << cur;
            cur.clear();
            any = false;
        } else {
            cur += c;
            any = true;
        }
    }
    if (any)
        out << cur;
    QStringList argv;
    for (const QString &a : out) {
        if (a.size() == 2 && a.startsWith('%'))
            continue; // field codes (%u, %U, %f...): we pass no files or URLs
        if (a == QLatin1String("$@") || a == QLatin1String("$*"))
            continue; // shell leftovers some click apps have ("... $@")
        argv << a;
    }
    return argv;
}

static QString unitName(const QString &appId)
{
    return QString(appId).replace(QRegExp("[^A-Za-z0-9_.-]"), "_");
}

QString DeskApi::appIdForPid(int pid) const
{
    QFile f(QString("/proc/%1/cgroup").arg(pid));
    if (pid <= 0 || !f.open(QIODevice::ReadOnly))
        return QString();
    const QString cg = QString::fromLatin1(f.readAll());
    QRegExp re("deskshell-app-(.+)-\\d+\\.service");
    if (re.indexIn(cg) < 0)
        return QString();
    const QString unit = re.cap(1);
    for (auto it = m_byId.constBegin(); it != m_byId.constEnd(); ++it)
        if (unitName(it.key()) == unit)
            return it.key();
    return QString();
}

// The library next to us in development, the system one in the image.
QString DeskApi::glesOnlyPreload()
{
    const QString local = QCoreApplication::applicationDirPath() + "/libdeskshell-glesonly.so";
    if (QFile::exists(local))
        return local;
    return "/usr/lib/aarch64-linux-gnu/libdeskshell-glesonly.so";
}

// Lomiri's toolkit (Qt 5) vibrates the phone on every button press (its
// Haptics, through hfd-service): wrong for an app on the PC's screen.
// deskshell's Qt 5 apps get this directory first in QML2_IMPORT_PATH: a
// Lomiri.Components module made of links to the real one, but with a silent
// 1.1/Haptics.qml (mkappqml.sh; the toolkit loads it from the module's own
// directory, so the whole module is needed). Used only while its entries
// still match the image's module; empty otherwise.
QString DeskApi::silentQmlPath()
{
    static const QString path = [] {
        const QString dir = "/usr/share/deskshell/appqml";
        const QString mine = dir + "/Lomiri/Components";
        const QString real = "/usr/lib/aarch64-linux-gnu/qt5/qml/Lomiri/Components";
        const QDir::Filters f = QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System;
        for (const QString &sub : { QString(), QStringLiteral("/1.1") }) {
            const QStringList a = QDir(mine + sub).entryList(f, QDir::Name);
            const QStringList b = QDir(real + sub).entryList(f, QDir::Name);
            if (a.isEmpty() || a != b) {
                fprintf(stderr, "deskshell: %s does not match the toolkit, apps will vibrate\n",
                        qPrintable(mine + sub));
                return QString();
            }
        }
        // Every link still leads somewhere.
        for (const QString &e : QDir(mine).entryList(f))
            if (!QFileInfo(mine + "/" + e).exists())
                return QString();
        return dir;
    }();
    return path;
}

// Which Qt the program (first non-option word after wrappers) links: 5, 6,
// or 0 (not found, not Qt). `dirs` are searched first (a click package's
// own bin directories; a relative "bin/app" is found there too).
int DeskApi::qtMajor(const QStringList &argv, const QStringList &dirs)
{
    static const QStringList wrappers = { "aa-exec", "aa-exec-click", "-p", "-x", "--" };
    QStringList path = dirs + qEnvironmentVariable("PATH", "/usr/bin:/bin").split(':');
    for (int i = 0; i < argv.size(); i++) {
        const QString &a = argv.at(i);
        if (wrappers.contains(a) || (i > 0 && argv.at(i - 1) == "-p") || a.endsWith(".py"))
            continue;
        QString file = a.startsWith('/') ? a : QString();
        for (const QString &dir : path)
            if (file.isEmpty() && QFile::exists(dir + "/" + a))
                file = dir + "/" + a;
        QFile f(file);
        if (file.isEmpty() || !f.open(QIODevice::ReadOnly))
            continue;
        // Any Qt library among its dependencies (Gui, Widgets, Quick...).
        // (Latin-1 with the size given: fromLatin1(QByteArray) stops at
        // the first NUL, which an ELF file has at byte 7.)
        const QByteArray elf = f.readAll();
        const QString text = QString::fromLatin1(elf.constData(), elf.size());
        if (QRegExp("libQt6[A-Za-z]+\\.so\\.6").indexIn(text) >= 0)
            return 6;
        if (QRegExp("libQt5[A-Za-z]+\\.so\\.5").indexIn(text) >= 0)
            return 5;
        return 0;
    }
    return 0;
}

// The phone's launcher runs each app in lomiri-app-launch--application-
// {legacy,click}--<appId>--.service ('+' escaped as \x2b).
static QString phoneUnit(const QString &appId)
{
    QProcess p;
    p.start("systemctl", { "--user", "list-units", "--plain", "--no-legend",
                           "lomiri-app-launch--application-*" });
    if (!p.waitForFinished(3000))
        return QString();
    for (const QString &line : QString::fromLocal8Bit(p.readAllStandardOutput()).split('\n')) {
        const QString unit = line.section(' ', 0, 0);
        QString id = unit;
        id.replace("\\x2b", "+");
        if (id.contains("--" + appId + "--") && line.contains(" running"))
            return unit;
    }
    return QString();
}

bool DeskApi::singleInstanceOnPhone(const QString &appId) const
{
    if (!m_byId.value(appId).value("singleInstance").toBool())
        return false;
    return !phoneUnit(appId).isEmpty();
}

void DeskApi::moveFromPhone(const QString &appId)
{
    const QString unit = phoneUnit(appId);
    if (unit.isEmpty()) {
        launch(appId);
        return;
    }
    auto *p = new QProcess(this);
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p, appId](int, QProcess::ExitStatus) {
        p->deleteLater();
        fprintf(stderr, "deskshell: %s closed on the phone, starting it here\n",
                qPrintable(appId));
        launch(appId);
    });
    p->start("systemctl", { "--user", "stop", unit });
}

bool DeskApi::launch(const QString &appId)
{
    if (!m_byId.contains(appId))
        return false;
    const QVariantMap app = m_byId.value(appId);
    if (app.value("android").toBool()) {
        launchAndroid(appId);
        return true;
    }
    QStringList argv = splitExec(app.value("exec").toString());
    if (argv.isEmpty())
        return false;
    // Click apps: "aa-exec-click -p PROFILE -- cmd". Do what that script
    // does here instead: it spends ~0.3 s asking `click pkgdir` for the
    // package directory we already have (Path=), and refuses to run while
    // X sockets exist (Lomiri leaves Xwayland's behind; our apps get no
    // DISPLAY anyway). Same AppArmor profile through aa-exec.
    QStringList clickEnv, clickDirs;
    if (argv.first() == QLatin1String("aa-exec-click")) {
        const int sep = argv.indexOf("--");
        const int p = argv.indexOf("-p");
        const QString pkgdir = QFileInfo(app.value("path").toString()).canonicalFilePath();
        if (sep > 0 && p > 0 && p + 1 < sep && !pkgdir.isEmpty()) {
            const QString profile = argv.at(p + 1);
            const QString pkg = profile.section('_', 0, 0);
            const QString home = QDir::homePath();
            const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR",
                                                         "/run/user/" + QString::number(getuid()));
            const QString cache = qEnvironmentVariable("XDG_CACHE_HOME", home + "/.cache");
            const QString libdir = pkgdir + "/lib/aarch64-linux-gnu";
            const QString tmp = runtime + "/confined/" + pkg;
            clickDirs << libdir + "/bin" << pkgdir;
            QDir().mkpath(tmp);
            clickEnv << "XDG_DATA_DIRS=" + pkgdir + ":" +
                            qEnvironmentVariable("XDG_DATA_DIRS", "/usr/local/share:/usr/share")
                     << "PATH=" + libdir + "/bin:" + pkgdir + ":" +
                            qEnvironmentVariable("PATH", "/usr/sbin:/usr/bin:/sbin:/bin")
                     << "LD_LIBRARY_PATH=" + libdir + ":" + pkgdir + "/lib"
                     << "QML2_IMPORT_PATH=" + libdir + ":" + libdir + "/qml"
                     << "UBUNTU_APPLICATION_ISOLATION=1"
                     << "LOMIRI_APPLICATION_ISOLATION=1"
                     // What the phone's launcher (lomiri-app-launch) sets too;
                     // some apps find their files through it.
                     << "APP_DIR=" + pkgdir
                     << "TMPDIR=" + tmp
                     << "__GL_SHADER_DISK_CACHE_PATH=" + cache + "/" + pkg;
            QStringList cmd = argv.mid(sep + 1);
            argv = QStringList{ "aa-exec", "-p", profile, "--" } + cmd;
        } else {
            argv.insert(1, "-x"); // fall back to the script
        }
    }
    // Its own transient unit (like the phone's launcher does): the app
    // outlives a restart of the desktop and is easy to find and stop.
    QString unit = QString("deskshell-app-%1-%2")
                       .arg(unitName(appId))
                       .arg(QDateTime::currentMSecsSinceEpoch() % 100000);
    // PartOf: the app stops with the desktop (it cannot show anything
    // without it) and so with the session.
    QStringList args = { "--user", "--collect", "--quiet", "--unit=" + unit,
                         "--slice=deskshell-apps.slice", "--property=PartOf=deskshell.service" };
    if (!app.value("path").toString().isEmpty())
        args << "--working-directory=" + app.value("path").toString();
    const QProcessEnvironment env = appEnvironment(appId);
    for (const QString &k : { "WAYLAND_DISPLAY", "QT_QPA_PLATFORM", "EGL_PLATFORM",
                              "GRID_UNIT_PX", "QT_WAYLAND_DISABLE_WINDOWDECORATION",
                              "APP_ID", "DESKTOP_SESSION", "GLIBC_TUNABLES", "PULSE_SINK" })
        args << "--setenv=" + k + "=" + env.value(k);
    for (const QString &kv : clickEnv)
        args << "--setenv=" + kv;
    // The rest of what the phone's launcher (lomiri-app-launch) gives apps
    // (compared on the phone, D15): some find their .desktop file or data
    // directories through these.
    const QString home = QDir::homePath();
    args << "--setenv=APP_DESKTOP_FILE_PATH=" + app.value("file").toString()
         << "--setenv=DESKTOP_FILE_HINT=" + appId
         << "--setenv=XDG_CACHE_HOME=" + qEnvironmentVariable("XDG_CACHE_HOME", home + "/.cache")
         << "--setenv=XDG_CONFIG_HOME=" + qEnvironmentVariable("XDG_CONFIG_HOME", home + "/.config")
         << "--setenv=XDG_DATA_HOME=" + qEnvironmentVariable("XDG_DATA_HOME", home + "/.local/share");
    // Qt 6 apps (Morph): Ubuntu Touch's Qt 6 asks EGL for desktop OpenGL
    // for some contexts (QtWebEngine's shared one), which the Android driver
    // does not have. Morph works without it (those contexts fail softly), so
    // the preload that asks for OpenGL ES instead (deskshell/glesonly.c) is
    // only used on request: DESKSHELL_QT6_GLES=1.
    const int qt = qtMajor(argv, clickDirs);
    if (qEnvironmentVariableIsSet("DESKSHELL_QT6_GLES") && qt == 6)
        args << "--setenv=LD_PRELOAD=" + glesOnlyPreload();
    // No haptics on the phone from Qt 5 apps here (silentQmlPath). Only for
    // a program known to be Qt 5: the Qt 5 module would break a Qt 6 app's
    // `import Lomiri.Components`.
    if (qt == 5 && !silentQmlPath().isEmpty()) {
        QString imports = silentQmlPath();
        for (const QString &kv : clickEnv)
            if (kv.startsWith("QML2_IMPORT_PATH="))
                imports += ":" + kv.section(QLatin1Char('='), 1);
        args << "--setenv=QML2_IMPORT_PATH=" + imports;
    }
    // Test hook (development only): extra environment for apps, e.g.
    // WAYLAND_DEBUG=client, as "K=V;K=V".
    for (const QString &kv : qEnvironmentVariable("DESKSHELL_APP_ENV").split(';', Qt::SkipEmptyParts))
        args << "--setenv=" + kv;
    // Test hook (development only): extra library path for apps, while
    // libraries live outside /usr. Click apps set their own path above.
    const QString extraLd = qEnvironmentVariable("DESKSHELL_APP_LD_LIBRARY_PATH");
    if (!extraLd.isEmpty() && clickEnv.filter("LD_LIBRARY_PATH=").isEmpty())
        args << "--setenv=LD_LIBRARY_PATH=" + extraLd;
    // The phone session's environment has MIR_SOCKET, which would send
    // some libraries to the phone's display.
    // Start-up on the big cores (A77/X: ~0.25 s faster for a Qt app), then
    // back to all of them so the app does not keep burning battery there.
    // systemd expands $VAR in command lines; keep a literal $ literal.
    for (QString &a : argv)
        a.replace('$', "$$");
    args << "--" << "taskset" << "-c" << "4-7"
         << "env" << "-u" << "MIR_SOCKET" << "-u" << "DISPLAY"
         // The phone's on-screen keyboard (Maliit) serves the phone's screen;
         // on the desktop the viewer's keyboard types.
         << "-u" << "QT_IM_MODULE" << "-u" << "GTK_IM_MODULE" << argv;
    // Asynchronous: the desktop keeps drawing while systemd starts the app.
    auto *p = new QProcess(this);
    p->setProcessEnvironment(env);
    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, p, appId, unit, t0](int code, QProcess::ExitStatus st) {
        const bool ok = st == QProcess::NormalExit && code == 0;
        fprintf(stderr, "deskshell: launch %s at %lld (+%lld ms): %s%s\n", qPrintable(appId),
                (long long)t0, (long long)(QDateTime::currentMSecsSinceEpoch() - t0),
                ok ? "ok" : "failed ",
                ok ? "" : qPrintable(QString::fromLocal8Bit(p->readAllStandardError())));
        p->deleteLater();
        if (!ok)
            return;
        emit launched(appId);
        // A unit that is gone a few seconds later never showed a window.
        for (int ms : { 3000, 8000, 15000 })
            QTimer::singleShot(ms, this, [this, unit, appId] {
                auto *q = new QProcess(this);
                connect(q, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                        [this, q, appId](int code, QProcess::ExitStatus) {
                    if (code != 0) // not active any more
                        emit launchEnded(appId);
                    q->deleteLater();
                });
                q->start("systemctl", { "--user", "--quiet", "is-active", unit + ".service" });
            });
        QTimer::singleShot(8000, this, [unit] {
            // Every process of the unit, every thread: all cores again.
            QProcess::startDetached("sh", { "-c",
                "for p in $(systemctl --user show -p ControlGroup --value " + unit +
                " | xargs -I{} cat /sys/fs/cgroup{}/cgroup.procs 2>/dev/null); do "
                "taskset -a -c -p 0-7 $p >/dev/null 2>&1; done" });
        });
    });
    p->start("systemd-run", args);
    return true;
}

// --- Android (Waydroid) -----------------------------------------------------
//
// Waydroid runs Android in a container; its windows are Wayland clients of
// whichever compositor the session was started for. Here the desktop starts
// the session itself, on this compositor's socket, in its own unit
// (deskshell-android, PartOf the desktop: Android stops with it). Android
// shows one window at a time: its whole UI ("Android", Waydroid.desktop) or
// one app (waydroid.<package>.desktop, written by Waydroid once Android has
// started; Ubuntu Touch hides those from the phone's launcher, NoDisplay).
//
// States: idle -> checking (`waydroid status`) -> [starting (session
// booting)] -> idle. Launches during a check or a boot wait in
// m_androidQueue. One check or start at a time, so two clicks during the
// boot cannot both start it.

static const char *AndroidUnit = "deskshell-android";

// Not apps for a menu.
static const QStringList androidHidden = { "com.android.inputmethod.latin" };

void DeskApi::addAndroidApps(QSet<QString> &seen)
{
    // Only once Waydroid is set up (`waydroid init`, ~1 GB of images).
    if (!QFile::exists("/var/lib/waydroid/waydroid.cfg") || !QFile::exists("/usr/bin/waydroid"))
        return;
    static const QRegExp packageName("[A-Za-z0-9_]+(\\.[A-Za-z0-9_]+)+");
    const QString dir = QDir::homePath() + "/.local/share/applications";
    QStringList files = QDir(dir).entryList({ "waydroid.*.desktop" }, QDir::Files);
    files.prepend("Waydroid.desktop");
    for (const QString &file : files) {
        const QString path = dir + "/" + file;
        const bool full = file == QLatin1String("Waydroid.desktop");
        const QString id = QFileInfo(file).completeBaseName();
        QVariantMap app;
        if (full) {
            // Before Android's first start there is no file yet.
            app["name"] = QStringLiteral("Android");
            app["icon"] = findIcon("/usr/share/icons/hicolor/512x512/apps/waydroid.png", QString());
            app["androidPackage"] = QString();
        } else {
            const auto d = readDesktop(path);
            const QString package = id.mid(int(strlen("waydroid.")));
            if (d.value("Hidden") == "true" || androidHidden.contains(package) ||
                !packageName.exactMatch(package))
                continue;
            app["name"] = localized(d, "Name") + " (Android)";
            app["icon"] = findIcon(d.value("Icon"), QString());
            app["androidPackage"] = package;
        }
        seen.insert(file);
        app["appId"] = id;
        app["exec"] = QString();
        app["path"] = QString();
        app["file"] = QFile::exists(path) ? path : QString();
        app["click"] = false;
        app["singleInstance"] = false;
        app["android"] = true;
        m_byId.insert(id, app);
        m_apps << app;
    }
}

int DeskApi::launchTimeout(const QString &appId) const
{
    return m_byId.value(appId).value("android").toBool() ? 45000 : 12000;
}

static QProcessEnvironment waydroidEnvironment(const QString &socket)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("WAYLAND_DISPLAY", socket);
    env.insert("LC_ALL", "C"); // output we parse
    env.remove("MIR_SOCKET");
    env.remove("DISPLAY");
    return env;
}

static QStringList androidCommand(const QString &package)
{
    return package.isEmpty() ? QStringList{ "show-full-ui" }
                             : QStringList{ "app", "launch", package };
}

// Runs `waydroid ARGS` (no shell), then `done(exit code, stdout)`.
void DeskApi::runWaydroid(const QStringList &args, std::function<void(int, QString)> done)
{
    auto *p = new QProcess(this);
    p->setProcessEnvironment(waydroidEnvironment(m_socket));
    connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [p, done](int code, QProcess::ExitStatus st) {
        p->deleteLater();
        if (done)
            done(st == QProcess::NormalExit ? code : -1, QString::fromLocal8Bit(p->readAllStandardOutput()));
    });
    p->start("waydroid", args);
}

void DeskApi::launchAndroid(const QString &appId)
{
    // Every launch looks at the session first (it may have been stopped
    // from outside); while that check or a boot is under way, launches
    // wait and open once Android is up.
    m_androidQueue.removeAll(appId);
    m_androidQueue << appId;
    if (m_androidState != AndroidIdle)
        return; // checking, booting or stopping: it opens after that
    checkAndroid();
}

// Looks at the session, then opens the queued launches (starting Android
// for this display if needed).
void DeskApi::checkAndroid()
{
    m_androidState = AndroidChecking;
    // Is a session running, and for which display?
    runWaydroid({ "status" }, [this](int, const QString &out) {
        QString state, display;
        for (const QString &line : out.split('\n')) {
            const QString value = line.section(':', 1).trimmed();
            if (line.startsWith("Session:"))
                state = value;
            else if (line.startsWith("Wayland display:"))
                display = value;
        }
        const bool running = state == QLatin1String("RUNNING");
        // A session for our socket that we did not start belongs to an
        // earlier compositor on that name (the desktop restarted or
        // crashed): its windows have nowhere to go, start it again.
        const bool ours = QFileInfo(display).fileName() == m_socket && m_androidHere;
        fprintf(stderr, "deskshell: Android session %s on %s%s\n", qPrintable(state),
                qPrintable(display), running && !ours ? ", moving it here" : "");
        if (running && ours) {
            androidReady();
            return;
        }
        if (!running) {
            startAndroidHost();
            return;
        }
        // Started for the phone's screen (Lomiri) or stale: Android can
        // only show on one display, so it comes here. The session and the
        // unit it ran in (if ours) go; the new one takes the unit's name.
        m_androidHere = false;
        runWaydroid({ "session", "stop" }, [this](int, const QString &) {
            auto *stop = new QProcess(this);
            connect(stop, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                    [this, stop](int, QProcess::ExitStatus) {
                stop->deleteLater();
                startAndroidHost();
            });
            stop->start("systemctl", { "--user", "stop", QString(AndroidUnit) + ".service" });
        });
    });
}

// No session: `waydroid show-full-ui` / `app launch` start one in their own
// process (and open their window once Android is up), so that process is the
// session; it runs in deskshell-android. The first queued launch goes there,
// the rest once Android has booted (androidReady).
// Waydroid writes its own launcher entry on every start (Waydroid.desktop,
// shown on the phone). It cannot open Android there: the phone's shell does
// not see the window as that app's and closes it with Android. The phone
// has android.desktop instead (android-phone), so the entry stays hidden:
// read-only, Waydroid leaves a file it cannot write alone.
static void hideWaydroidEntry()
{
    const QString path = QDir::homePath() + "/.local/share/applications/Waydroid.desktop";
    QFile f(path);
    if (f.exists() && !(f.permissions() & QFileDevice::WriteOwner)) {
        if (f.open(QIODevice::ReadOnly) && f.readAll().contains("\nNoDisplay=true"))
            return;
        f.close();
    }
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    f.remove();
    if (!f.open(QIODevice::WriteOnly))
        return;
    f.write("[Desktop Entry]\nType=Application\nName=Waydroid\nExec=waydroid show-full-ui\n"
            "Icon=/usr/share/icons/hicolor/512x512/apps/waydroid.png\nNoDisplay=true\n");
    f.close();
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
}

void DeskApi::startAndroidHost()
{
    m_androidState = AndroidStarting;
    hideWaydroidEntry();
    const QString first = m_androidQueue.value(0);
    const QString package = m_byId.value(first).value("androidPackage").toString();
    QStringList args = { "--user", "--collect", "--quiet", "--unit=" + QString(AndroidUnit),
                         "--slice=deskshell-apps.slice", "--property=PartOf=deskshell.service",
                         "--setenv=WAYLAND_DISPLAY=" + m_socket, "--", "waydroid" };
    args << androidCommand(package);
    // A unit left over from an earlier session (failed or exited) would
    // block the name.
    auto *reset = new QProcess(this);
    connect(reset, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, reset, args, first](int, QProcess::ExitStatus) {
        reset->deleteLater();
        auto *p = new QProcess(this);
        p->setProcessEnvironment(waydroidEnvironment(m_socket));
        connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, p, first](int code, QProcess::ExitStatus st) {
            const bool ok = st == QProcess::NormalExit && code == 0;
            fprintf(stderr, "deskshell: Android session for %s: %s%s\n", qPrintable(first),
                    ok ? "starting" : "failed ",
                    ok ? "" : qPrintable(QString::fromLocal8Bit(p->readAllStandardError())));
            p->deleteLater();
            if (!ok) {
                const QStringList queue = m_androidQueue;
                m_androidQueue.clear();
                m_androidState = AndroidIdle;
                for (const QString &id : queue)
                    emit launchEnded(id);
                return;
            }
            m_androidHere = true;
            // Idle clocks start with this session (the window comes once
            // Android has booted).
            m_noWindowSince = m_noViewerSince = 0;
            m_androidIdle.start();
            m_androidQueue.removeAll(first); // the session opens it itself
            emit launched(first);
            routeAndroidSound();
            waitAndroidBoot(45);
        });
        p->start("systemd-run", args);
    });
    reset->start("systemctl", { "--user", "reset-failed", QString(AndroidUnit) + ".service" });
}

// Polls Android until it has booted (sys.boot_completed), ~2 s apart (each
// poll is a Python start of `waydroid`: not too often while Android boots).
void DeskApi::waitAndroidBoot(int triesLeft)
{
    runWaydroid({ "prop", "get", "sys.boot_completed" }, [this, triesLeft](int, const QString &out) {
        if (m_androidState != AndroidStarting)
            return;
        if (out.trimmed().endsWith("1")) {
            androidReady();
            return;
        }
        if (triesLeft <= 0) {
            fprintf(stderr, "deskshell: Android did not finish booting\n");
            const QStringList queue = m_androidQueue;
            m_androidQueue.clear();
            m_androidState = AndroidIdle;
            for (const QString &id : queue)
                emit launchEnded(id);
            return;
        }
        QTimer::singleShot(2000, this, [this, triesLeft] { waitAndroidBoot(triesLeft - 1); });
    });
}

void DeskApi::androidReady()
{
    m_androidState = AndroidIdle;
    m_noWindowSince = m_noViewerSince = 0; // a launch: in use from now
    // Android's clock in the phone's time zone (Waydroid's default is UTC).
    // A persistent property: set while Android runs, it holds from then on.
    const QString zone = QString::fromLatin1(QTimeZone::systemTimeZoneId());
    if (!zone.isEmpty())
        runWaydroid({ "prop", "set", "persist.sys.timezone", zone }, nullptr);
    const QStringList queue = m_androidQueue;
    m_androidQueue.clear();
    for (const QString &id : queue) {
        runWaydroid(androidCommand(m_byId.value(id).value("androidPackage").toString()), nullptr);
        emit launched(id);
    }
}

// Android's sound (one PulseAudio client, application.name "Waydroid") goes
// to the desktop's sink, which the viewer hears (audio.h), not to the
// phone's speaker. Watches for new streams while this desktop runs Android,
// and moves them only while the session is still this display's: on the
// phone's screen (android-phone) they go back to the speaker.
void DeskApi::routeAndroidSound()
{
    auto move = [this] {
        runWaydroid({ "status" }, [this](int, const QString &out) {
        QString display;
        for (const QString &line : out.split('\n'))
            if (line.startsWith("Wayland display:"))
                display = line.section(':', 1).trimmed();
        if (QFileInfo(display).fileName() != m_socket)
            return;
        auto *list = new QProcess(this);
        list->setProcessEnvironment(waydroidEnvironment(m_socket)); // LC_ALL=C
        connect(list, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [list](int, QProcess::ExitStatus) {
            list->deleteLater();
            QString index;
            for (const QString &raw : QString::fromLocal8Bit(list->readAllStandardOutput()).split('\n')) {
                const QString line = raw.trimmed();
                if (line.startsWith("Sink Input #"))
                    index = line.mid(int(strlen("Sink Input #")));
                else if (line == QLatin1String("application.name = \"Waydroid\"") && !index.isEmpty())
                    QProcess::startDetached("pactl", { "move-sink-input", index, "deskshell" });
            }
        });
        list->start("pactl", { "list", "sink-inputs" });
        });
    };
    move();
    if (m_pulseEvents)
        return;
    m_pulseEvents = new QProcess(this);
    m_pulseEvents->setProcessEnvironment(waydroidEnvironment(m_socket));
    connect(m_pulseEvents, &QProcess::readyReadStandardOutput, this, [this, move] {
        bool fresh = false;
        while (m_pulseEvents->canReadLine()) {
            const QByteArray line = m_pulseEvents->readLine();
            if (line.contains("'new' on sink-input"))
                fresh = true;
        }
        if (fresh && m_androidHere)
            move();
    });
    // PulseAudio restarted (or pactl died): subscribe again a bit later.
    connect(m_pulseEvents, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus) {
        m_pulseEvents->deleteLater();
        m_pulseEvents = nullptr;
        QTimer::singleShot(3000, this, [this] {
            if (m_androidHere)
                routeAndroidSound();
        });
    });
    m_pulseEvents->start("pactl", { "subscribe" });
}

// --- Android when nobody uses it --------------------------------------------
//
// A running Android keeps waking the phone (its alarms: the container may
// set wake alarms) and so keeps it from deep sleep: ~2 %/h of battery with
// nothing open. The session this desktop started stops 5 minutes after its
// last window closed, or 15 minutes after the viewer left. On the phone's
// screen closing the app already stops it (android-phone).

// Test hook (development only): DESKSHELL_ANDROID_IDLE_MS shortens both
// (the viewer's wait is three times the window's).
static qint64 androidNoWindowMs()
{
    const int ms = qEnvironmentVariableIntValue("DESKSHELL_ANDROID_IDLE_MS");
    return ms > 0 ? ms : 5 * 60 * 1000;
}
static qint64 androidNoViewerMs()
{
    return 3 * androidNoWindowMs();
}

void DeskApi::setAndroidWindows(int count)
{
    m_androidWindows = count;
    checkAndroidIdle();
}

void DeskApi::setViewer(bool watching)
{
    m_viewer = watching;
    checkAndroidIdle();
}

void DeskApi::checkAndroidIdle()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // Each reason has its own clock: from the moment it began.
    m_noWindowSince = m_androidWindows > 0 ? 0 : (m_noWindowSince ? m_noWindowSince : now);
    m_noViewerSince = m_viewer ? 0 : (m_noViewerSince ? m_noViewerSince : now);
    if (!m_androidHere || m_androidState != AndroidIdle)
        return;
    if (m_noWindowSince && now - m_noWindowSince >= androidNoWindowMs())
        stopAndroid("no window");
    else if (m_noViewerSince && now - m_noViewerSince >= androidNoViewerMs())
        stopAndroid("no viewer");
}

bool DeskApi::androidInUse() const
{
    return m_androidWindows > 0 && m_viewer;
}

void DeskApi::stopAndroid(const char *why)
{
    fprintf(stderr, "deskshell: stopping Android (%s)\n", why);
    // Launches meanwhile wait (m_androidQueue) and start Android again
    // once it is down; a stop no longer wanted when its first step returns
    // is called off.
    m_androidState = AndroidStopping;
    auto finish = [this] {
        m_androidState = AndroidIdle;
        if (!m_androidQueue.isEmpty())
            checkAndroid();
    };
    // Only if the session is still this desktop's (it may have moved to the
    // phone's screen meanwhile).
    runWaydroid({ "status" }, [this, finish](int, const QString &out) {
        QString display;
        for (const QString &line : out.split('\n'))
            if (line.startsWith("Wayland display:"))
                display = line.section(':', 1).trimmed();
        if (QFileInfo(display).fileName() != m_socket) {
            m_androidHere = false;
            m_androidIdle.stop();
            finish();
            return;
        }
        if (androidInUse() || !m_androidQueue.isEmpty()) {
            fprintf(stderr, "deskshell: Android in use again, not stopping it\n");
            finish();
            return;
        }
        m_androidHere = false;
        m_androidIdle.stop();
        runWaydroid({ "session", "stop" }, [this, finish](int, const QString &) {
            auto *stop = new QProcess(this);
            connect(stop, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                    [stop, finish](int, QProcess::ExitStatus) {
                stop->deleteLater();
                finish();
            });
            stop->start("systemctl", { "--user", "stop", QString(AndroidUnit) + ".service" });
        });
    });
}
