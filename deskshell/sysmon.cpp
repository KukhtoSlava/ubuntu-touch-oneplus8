#include "sysmon.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <algorithm>
#include <unistd.h>
#include <dirent.h>
#include <fcntl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static QByteArray readFile(const QString &path, qint64 max = 65536)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.read(max);
}

static double readNumber(const QString &path, double fallback = -1)
{
    bool ok = false;
    const double v = readFile(path, 64).trimmed().toDouble(&ok);
    return ok ? v : fallback;
}

SysMon::SysMon(QObject *parent) : QObject(parent)
{
    m_timer.setInterval(1000);
    connect(&m_timer, &QTimer::timeout, this, &SysMon::sample);
}

void SysMon::setActive(bool on)
{
    if (on == active())
        return;
    if (on) {
        // Fresh deltas: the first sample only primes the counters.
        m_prevBusy.clear();
        m_prevTotal.clear();
        m_prevProcTicks.clear();
        m_procMs = 0;
        m_procTurn = 0;
        m_prevRx = m_prevTx = 0;
        m_lastMs = 0;
        m_timer.start();
        sample();
    } else {
        m_timer.stop();
    }
    emit activeChanged();
}

void SysMon::sample()
{
    QElapsedTimer cost;
    cost.start();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const double seconds = m_lastMs ? (now - m_lastMs) / 1000.0 : 0;
    m_lastMs = now;
    sampleCpu();
    sampleMemory();
    sampleGpu();
    sampleThermal();
    sampleNet(seconds);
    // The busiest processes every other second: the scan is the costly part.
    if (++m_procTurn % 2 == 1 || seconds <= 0) {
        const qint64 since = m_procMs ? now - m_procMs : 0;
        m_procMs = now;
        sampleProcesses(since / 1000.0);
    }

    const QList<QByteArray> load = readFile("/proc/loadavg", 128).split(' ');
    m_load = load.size() >= 3 ? QString("%1 %2 %3").arg(QString(load[0]), QString(load[1]),
                                                         QString(load[2]))
                              : QString();
    const qint64 up = (qint64)readFile("/proc/uptime", 64).split(' ').value(0).toDouble();
    m_uptime = up >= 86400 ? QString("%1 d %2 h").arg(up / 86400).arg(up % 86400 / 3600)
                           : QString("%1 h %2 min").arg(up / 3600)
                                 .arg(up % 3600 / 60, 2, 10, QChar('0'));

    if (seconds > 0) { // the first sample has no rates yet
        push("cpu", m_cpu);
        push("mem", m_memTotal > 0 ? 100.0 * m_memUsed / m_memTotal : 0);
        push("gpu", m_gpu);
        push("netRx", m_rx);
        push("netTx", m_tx);
        push("cpuTemp", m_cpuTemp);
        for (int i = 0; i < m_cores.size(); ++i)
            push(QString("core%1").arg(i), m_cores.at(i).toDouble());
    }
    m_sampleMs = cost.nsecsElapsed() / 1e6;
    emit updated();
}

void SysMon::push(const QString &key, double v)
{
    QVector<double> &h = m_history[key];
    h.append(v);
    if (h.size() > HistoryLength)
        h.remove(0, h.size() - HistoryLength);
}

QVariantMap SysMon::history() const
{
    QVariantMap out;
    for (auto it = m_history.begin(); it != m_history.end(); ++it) {
        QVariantList l;
        l.reserve(it.value().size());
        for (double v : it.value())
            l << v;
        out.insert(it.key(), l);
    }
    return out;
}

void SysMon::sampleCpu()
{
    // "cpu  user nice system idle iowait irq softirq steal ..." then cpuN.
    QVector<quint64> busy, total;
    QVector<int> ids;
    for (const QByteArray &line : readFile("/proc/stat").split('\n')) {
        if (!line.startsWith("cpu"))
            break;
        const QList<QByteArray> f = line.simplified().split(' ');
        quint64 sum = 0, idle = 0;
        for (int i = 1; i < f.size() && i <= 8; ++i) {
            const quint64 v = f[i].toULongLong();
            sum += v;
            if (i == 4 || i == 5) // idle, iowait
                idle += v;
        }
        busy << sum - idle;
        total << sum;
        ids << (f[0] == "cpu" ? -1 : f[0].mid(3).toInt());
    }
    // Offline cores disappear from /proc/stat: index by core number.
    const int ncores = std::max(8, (int)sysconf(_SC_NPROCESSORS_CONF));
    QVector<quint64> b(ncores + 1, 0), t(ncores + 1, 0);
    for (int i = 0; i < ids.size(); ++i) {
        const int slot = ids[i] + 1;
        if (slot >= 0 && slot <= ncores) {
            b[slot] = busy[i];
            t[slot] = total[i];
        }
    }
    auto pct = [&](int slot) -> double {
        if (m_prevTotal.size() != t.size() || t[slot] <= m_prevTotal[slot])
            return t[slot] ? 0.0 : -1.0;
        return 100.0 * (b[slot] - m_prevBusy[slot]) / (t[slot] - m_prevTotal[slot]);
    };
    m_cpu = pct(0);
    m_cores.clear();
    m_coreMHz.clear();
    for (int c = 0; c < ncores; ++c) {
        m_cores << pct(c + 1);
        const double khz = readNumber(
            QString("/sys/devices/system/cpu/cpu%1/cpufreq/scaling_cur_freq").arg(c));
        m_coreMHz << (khz > 0 ? (int)(khz / 1000) : -1);
    }
    m_prevBusy = b;
    m_prevTotal = t;
}

void SysMon::sampleMemory()
{
    QHash<QByteArray, double> kb;
    for (const QByteArray &line : readFile("/proc/meminfo").split('\n')) {
        const int colon = line.indexOf(':');
        if (colon > 0)
            kb.insert(line.left(colon), line.mid(colon + 1).simplified().split(' ')[0].toDouble());
    }
    m_memTotal = kb.value("MemTotal") / 1024;
    m_memUsed = (kb.value("MemTotal") - kb.value("MemAvailable")) / 1024;
    m_swapTotal = kb.value("SwapTotal") / 1024;
    m_swapUsed = (kb.value("SwapTotal") - kb.value("SwapFree")) / 1024;
}

void SysMon::sampleGpu()
{
    // "15 %"
    const QByteArray busy = readFile("/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", 32);
    bool ok = false;
    const double v = busy.simplified().split(' ').value(0).toDouble(&ok);
    m_gpu = ok ? v : -1;
    const double hz = readNumber("/sys/class/kgsl/kgsl-3d0/gpuclk");
    m_gpuMHz = hz > 0 ? (int)(hz / 1000000) : -1;
}

void SysMon::sampleThermal()
{
    if (!m_zonesFound) {
        m_zonesFound = true;
        const QDir dir("/sys/class/thermal");
        for (const QString &z : dir.entryList({ "thermal_zone*" }, QDir::Dirs | QDir::System)) {
            const QString path = dir.filePath(z);
            const QString type = QString::fromUtf8(readFile(path + "/type", 64).trimmed());
            if (type.startsWith("cpu-") && type.endsWith("-usr"))
                m_cpuZones << path + "/temp";
            else if (type.startsWith("gpuss-") && type.endsWith("-usr"))
                m_gpuZones << path + "/temp";
            else if (type == "battery")
                m_batZone = path + "/temp";
        }
    }
    auto hottest = [](const QStringList &zones) {
        double best = -1;
        for (const QString &z : zones) {
            const double milli = readNumber(z);
            if (milli > -50000 && milli < 200000) // skip broken sensors
                best = std::max(best, milli / 1000.0);
        }
        return best;
    };
    m_cpuTemp = hottest(m_cpuZones);
    m_gpuTemp = hottest(m_gpuZones);
    m_batTemp = m_batZone.isEmpty() ? -1 : hottest({ m_batZone });
}

void SysMon::sampleNet(double seconds)
{
    quint64 rx = 0, tx = 0;
    const QList<QByteArray> lines = readFile("/proc/net/dev").split('\n');
    for (int i = 2; i < lines.size(); ++i) {
        const int colon = lines[i].indexOf(':');
        if (colon < 0 || lines[i].left(colon).trimmed() == "lo")
            continue;
        const QList<QByteArray> f = lines[i].mid(colon + 1).simplified().split(' ');
        if (f.size() >= 9) {
            rx += f[0].toULongLong();
            tx += f[8].toULongLong();
        }
    }
    if (seconds > 0 && m_prevRx && rx >= m_prevRx && tx >= m_prevTx) {
        m_rx = (rx - m_prevRx) / 1024.0 / seconds;
        m_tx = (tx - m_prevTx) / 1024.0 / seconds;
    }
    m_prevRx = rx;
    m_prevTx = tx;
}

void SysMon::sampleProcesses(double seconds)
{
    // The phone runs ~750 processes (Android's included): plain syscalls
    // and a stack buffer, no Qt objects per process (Qt's QDir/QFile made a
    // sample cost ~90 ms).
    static const double hz = sysconf(_SC_CLK_TCK);
    static const double pageMB = sysconf(_SC_PAGESIZE) / 1048576.0;
    struct Proc {
        QString name;
        int pid;
        double cpu, mem;
    };
    QVector<Proc> procs;
    QHash<int, quint64> ticks;
    ticks.reserve(m_prevProcTicks.size() + 64);
    DIR *dir = opendir("/proc");
    if (!dir)
        return;
    char path[64], buf[1024];
    while (dirent *e = readdir(dir)) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        const int pid = atoi(e->d_name);
        snprintf(path, sizeof(path), "/proc/%d/stat", pid);
        const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            continue;
        const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
        ::close(fd);
        if (n <= 0)
            continue;
        buf[n] = 0;
        // "pid (comm) state ppid ... utime(14) stime(15) ... rss(24)"
        char *open = strchr(buf, '('), *close = strrchr(buf, ')');
        if (!open || !close || close < open)
            continue;
        unsigned long long utime = 0, stime = 0;
        long rss = 0;
        if (sscanf(close + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu "
                              "%*d %*d %*d %*d %*d %*d %*u %*u %ld", &utime, &stime, &rss) != 3)
            continue;
        const quint64 t = utime + stime;
        ticks.insert(pid, t);
        const auto prev = m_prevProcTicks.constFind(pid);
        if (seconds <= 0 || prev == m_prevProcTicks.constEnd() || t <= prev.value())
            continue;
        procs.append({ QString::fromUtf8(open + 1, close - open - 1), pid,
                       100.0 * (t - prev.value()) / hz / seconds, rss * pageMB });
    }
    closedir(dir);
    m_prevProcTicks = ticks;
    std::sort(procs.begin(), procs.end(), [](const Proc &a, const Proc &b) { return a.cpu > b.cpu; });
    m_top.clear();
    for (int i = 0; i < procs.size() && i < 6; ++i) {
        QVariantMap m;
        m["name"] = procs[i].name;
        m["pid"] = procs[i].pid;
        m["cpu"] = qRound(procs[i].cpu * 10) / 10.0;
        m["memMB"] = qRound(procs[i].mem);
        m_top << m;
    }
}
