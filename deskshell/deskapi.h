// The desktop's view of the phone for Desktop.qml (context property "desk"):
// installed apps, launching them into this compositor, battery.
#ifndef DESKSHELL_DESKAPI_H
#define DESKSHELL_DESKAPI_H

#include <QFileSystemWatcher>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <functional>

class DeskApi : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList apps READ apps NOTIFY appsChanged)
    Q_PROPERTY(int battery READ battery NOTIFY batteryChanged)
    Q_PROPERTY(bool charging READ charging NOTIFY batteryChanged)
    Q_PROPERTY(int gridUnit READ gridUnit CONSTANT)
    Q_PROPERTY(QString socketName READ socketName CONSTANT)

public:
    DeskApi(const QString &socketName, int gridUnit, QObject *parent = nullptr);

    QVariantList apps() const { return m_apps; }
    int battery() const { return m_battery; }
    bool charging() const { return m_charging; }
    int gridUnit() const { return m_gridUnit; }
    QString socketName() const { return m_socket; }

    // Starts the app (appId from `apps`) as a client of this desktop.
    Q_INVOKABLE bool launch(const QString &appId);
    Q_INVOKABLE void reloadApps();
    // Which app a client process belongs to: we start every app in its own
    // systemd unit, so its cgroup names it. Empty if not one of ours.
    Q_INVOKABLE QString appIdForPid(int pid) const;
    // Single-instance apps open on the phone cannot open here too (a second
    // copy hands over to the first): is it running there? / close it there
    // and start it here.
    Q_INVOKABLE bool singleInstanceOnPhone(const QString &appId) const;
    Q_INVOKABLE void moveFromPhone(const QString &appId);
    // How long the dock shows the app as starting: Android apps may first
    // have to boot Android (~15 s).
    Q_INVOKABLE int launchTimeout(const QString &appId) const;
    // Android stops by itself when nobody uses it (it keeps waking the
    // phone): the desktop's QML reports its windows, main.cpp the viewer.
    Q_INVOKABLE void setAndroidWindows(int count);
    void setViewer(bool watching);

signals:
    void appsChanged();
    void batteryChanged();
    void launched(const QString &appId);
    // The launch is over without (another) window: the app exited at once,
    // e.g. a single-instance app that handed over to a running copy.
    void launchEnded(const QString &appId);
    // Start (or raise) this app on the desktop: a content-hub peer that an
    // app here asked for and the phone started on its own screen.
    void launchRequested(const QString &appId);

private:
    void readBattery();
    void watchContentHub();
    void onContentHubLine(const QString &line);
    void redirectPeer(const QString &peer, int triesLeft);
    bool runningHere(const QString &appId) const;
    static int qtMajor(const QStringList &argv, const QStringList &dirs = {});
    static QString glesOnlyPreload();
    static QString silentQmlPath();
    QProcessEnvironment appEnvironment(const QString &appId) const;
    void addAndroidApps(QSet<QString> &seen);
    void launchAndroid(const QString &appId);
    void startAndroidHost();
    void waitAndroidBoot(int triesLeft);
    void androidReady();
    void routeAndroidSound();
    void runWaydroid(const QStringList &args, std::function<void(int, QString)> done);

    QString m_socket;
    QFileSystemWatcher m_appsWatcher;
    bool m_androidHere = false; // this process started the Android session
    enum AndroidState { AndroidIdle, AndroidChecking, AndroidStarting, AndroidStopping };
    AndroidState m_androidState = AndroidIdle;
    QStringList m_androidQueue; // apps to open once Android is up
    int m_androidWindows = 0;
    bool m_viewer = false;
    qint64 m_noWindowSince = 0, m_noViewerSince = 0; // ms; 0 = not so
    QTimer m_androidIdle;
    void checkAndroidIdle();
    void stopAndroid(const char *why);
    bool androidInUse() const;
    void checkAndroid();
    QProcess *m_pulseEvents = nullptr;
    QTimer m_appsReload;
    int m_gridUnit;
    QVariantList m_apps;
    QHash<QString, QVariantMap> m_byId;
    int m_battery = -1;
    bool m_charging = false;
    QTimer m_batteryTimer;
    // content-hub requests seen on the session bus (dbus-monitor).
    QProcess *m_hubMonitor = nullptr;
    QByteArray m_hubBuffer;
    QString m_hubMember;
    QStringList m_hubArgs;
    // Apps here that asked content-hub for something, and until when to
    // keep them off the phone: when the transfer ends content-hub "returns"
    // to the asker by starting it through the phone's launcher.
    QHash<QString, qint64> m_hubAskers;
    QTimer m_hubAskerTimer;
    void checkHubAskers();
};

#endif
