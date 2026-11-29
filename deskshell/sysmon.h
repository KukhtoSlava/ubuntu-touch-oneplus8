// How busy the phone is, for the desktop's system monitor window
// (qml/SystemMonitor.qml). QML context property "sysmon".
//
// Samples once a second, only while `active` is true (the window is open):
// nothing is read while nobody looks. Keeps the last `HistoryLength`
// samples of each series so the graphs fill up from the right.
//
// Sources (Snapdragon 865 / Adreno 650 on Ubuntu Touch):
//   CPU      /proc/stat (per core and total), cpufreq scaling_cur_freq
//   memory   /proc/meminfo (MemTotal - MemAvailable; swap)
//   GPU      /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage, gpuclk
//   heat     /sys/class/thermal: hottest "cpu-*-usr", "gpuss-*-usr", "battery"
//   network  /proc/net/dev: all interfaces but lo, bytes per second
//   tasks    /proc/<pid>/stat: the processes that used most CPU last second
#ifndef DESKSHELL_SYSMON_H
#define DESKSHELL_SYSMON_H

#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTimer>
#include <QVariantList>
#include <QVector>

class SysMon : public QObject
{
    Q_OBJECT
    // Set by the window: sample while true.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)

    // All below change together; `updated` is emitted after each sample.
    // Percentages are 0..100; -1 means "not available".
    Q_PROPERTY(double cpu READ cpu NOTIFY updated)                 // all cores
    Q_PROPERTY(QVariantList cores READ cores NOTIFY updated)       // per core, %
    Q_PROPERTY(QVariantList coreMHz READ coreMHz NOTIFY updated)   // per core, MHz
    Q_PROPERTY(double memUsedMB READ memUsedMB NOTIFY updated)
    Q_PROPERTY(double memTotalMB READ memTotalMB NOTIFY updated)
    Q_PROPERTY(double swapUsedMB READ swapUsedMB NOTIFY updated)
    Q_PROPERTY(double swapTotalMB READ swapTotalMB NOTIFY updated)
    Q_PROPERTY(double gpu READ gpu NOTIFY updated)                 // %
    Q_PROPERTY(int gpuMHz READ gpuMHz NOTIFY updated)
    Q_PROPERTY(double cpuTempC READ cpuTempC NOTIFY updated)       // hottest CPU sensor
    Q_PROPERTY(double gpuTempC READ gpuTempC NOTIFY updated)
    Q_PROPERTY(double batteryTempC READ batteryTempC NOTIFY updated)
    Q_PROPERTY(double netRxKBs READ netRxKBs NOTIFY updated)       // KiB/s received
    Q_PROPERTY(double netTxKBs READ netTxKBs NOTIFY updated)       // KiB/s sent
    Q_PROPERTY(QString loadAvg READ loadAvg NOTIFY updated)        // "1.23 0.98 0.75"
    Q_PROPERTY(QString uptime READ uptime NOTIFY updated)          // "2 h 05 min"
    // Busiest processes (refreshed every 2 s): [{name, pid, cpu (% of one core), memMB}]
    // sorted by cpu, at most 6.
    Q_PROPERTY(QVariantList topProcesses READ topProcesses NOTIFY updated)

    // History for the graphs, oldest first, at most HistoryLength numbers:
    // keys "cpu", "mem" (% of total), "gpu", "netRx", "netTx" (KiB/s),
    // "cpuTemp" (°C), and "core0".."core7" (%).
    Q_PROPERTY(QVariantMap history READ history NOTIFY updated)
    Q_PROPERTY(int historyLength READ historyLength CONSTANT)

public:
    static constexpr int HistoryLength = 60; // one minute

    explicit SysMon(QObject *parent = nullptr);

    bool active() const { return m_timer.isActive(); }
    void setActive(bool on);

    double cpu() const { return m_cpu; }
    QVariantList cores() const { return m_cores; }
    QVariantList coreMHz() const { return m_coreMHz; }
    double memUsedMB() const { return m_memUsed; }
    double memTotalMB() const { return m_memTotal; }
    double swapUsedMB() const { return m_swapUsed; }
    double swapTotalMB() const { return m_swapTotal; }
    double gpu() const { return m_gpu; }
    int gpuMHz() const { return m_gpuMHz; }
    double cpuTempC() const { return m_cpuTemp; }
    double gpuTempC() const { return m_gpuTemp; }
    double batteryTempC() const { return m_batTemp; }
    double netRxKBs() const { return m_rx; }
    double netTxKBs() const { return m_tx; }
    QString loadAvg() const { return m_load; }
    QString uptime() const { return m_uptime; }
    QVariantList topProcesses() const { return m_top; }
    QVariantMap history() const;
    int historyLength() const { return HistoryLength; }
    double sampleMs() const { return m_sampleMs; } // what the last sample cost

    // One sample now (tests; the timer calls it too).
    Q_INVOKABLE void sample();

signals:
    void activeChanged();
    void updated();

private:
    void sampleCpu();
    void sampleMemory();
    void sampleGpu();
    void sampleThermal();
    void sampleNet(double seconds);
    void sampleProcesses(double seconds);
    void push(const QString &key, double v);

    QTimer m_timer;
    qint64 m_lastMs = 0;

    QVector<quint64> m_prevBusy, m_prevTotal; // [0] = all, [1..] = cores
    double m_cpu = -1;
    QVariantList m_cores, m_coreMHz;
    double m_memUsed = 0, m_memTotal = 0, m_swapUsed = 0, m_swapTotal = 0;
    double m_gpu = -1;
    int m_gpuMHz = -1;
    QStringList m_cpuZones, m_gpuZones;
    QString m_batZone;
    bool m_zonesFound = false;
    double m_cpuTemp = -1, m_gpuTemp = -1, m_batTemp = -1;
    quint64 m_prevRx = 0, m_prevTx = 0;
    double m_rx = 0, m_tx = 0;
    QString m_load, m_uptime;
    QHash<int, quint64> m_prevProcTicks;
    QVariantList m_top;
    QHash<QString, QVector<double>> m_history;
    double m_sampleMs = 0;
    qint64 m_procMs = 0;
    int m_procTurn = 0;
};

#endif
