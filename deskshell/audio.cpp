#include "audio.h"

#include <QTimer>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>

// libopus, by hand (no headers in the sysroot; the phone has libopus.so.0).
namespace {
typedef void *(*opus_encoder_create_t)(int32_t fs, int channels, int application, int *error);
typedef int32_t (*opus_encode_t)(void *enc, const int16_t *pcm, int frame_size,
                                 unsigned char *data, int32_t max_bytes);
typedef int (*opus_encoder_ctl_t)(void *enc, int request, ...);
typedef void (*opus_encoder_destroy_t)(void *enc);
opus_encoder_create_t p_create;
opus_encode_t p_encode;
opus_encoder_ctl_t p_ctl;
opus_encoder_destroy_t p_destroy;

constexpr int Rate = 48000, Channels = 2, FrameSamples = 960; // 20 ms
constexpr int FrameBytes = FrameSamples * Channels * 2;
constexpr int OPUS_APPLICATION_AUDIO = 2049;
constexpr int OPUS_SET_BITRATE_REQUEST = 4002;
} // namespace

DeskAudio::DeskAudio(QObject *parent) : QObject(parent)
{
    m_rec.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(&m_rec, &QProcess::readyReadStandardOutput, this, &DeskAudio::readPcm);
    connect(&m_rec, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus) {
        // PulseAudio restarted or not up yet: try again while wanted.
        if (m_want) {
            fprintf(stderr, "deskshell: audio recorder ended (%d), again in 3 s\n", code);
            QTimer::singleShot(3000, this, [this] { if (m_want) start(); });
        }
    });
}

DeskAudio::~DeskAudio()
{
    m_want = false;
    if (m_rec.state() != QProcess::NotRunning) {
        m_rec.kill();
        m_rec.waitForFinished(1000);
    }
    if (m_enc && p_destroy)
        p_destroy(m_enc);
}

void DeskAudio::ensureSink()
{
    // A null sink is virtual: PulseAudio's switch-on-connect leaves the
    // phone's own output the default.
    auto *check = new QProcess(this);
    connect(check, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, check](int, QProcess::ExitStatus) {
        const QByteArray sinks = check->readAllStandardOutput();
        check->deleteLater();
        if (sinks.contains(QByteArray("\t") + SinkName + "\t"))
            return;
        QProcess::startDetached("pactl", { "load-module", "module-null-sink",
                                           QString("sink_name=") + SinkName,
                                           "rate=48000", "channels=2",
                                           "sink_properties=device.description=PC-desktop" });
    });
    check->start("pactl", { "list", "short", "sinks" });
}

bool DeskAudio::loadOpus()
{
    if (m_enc)
        return true;
    if (!m_lib)
        m_lib = dlopen("libopus.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!m_lib) {
        fprintf(stderr, "deskshell: no libopus, no sound for the viewer\n");
        return false;
    }
    p_create = (opus_encoder_create_t)dlsym(m_lib, "opus_encoder_create");
    p_encode = (opus_encode_t)dlsym(m_lib, "opus_encode");
    p_ctl = (opus_encoder_ctl_t)dlsym(m_lib, "opus_encoder_ctl");
    p_destroy = (opus_encoder_destroy_t)dlsym(m_lib, "opus_encoder_destroy");
    if (!p_create || !p_encode || !p_ctl || !p_destroy)
        return false;
    int err = 0;
    m_enc = p_create(Rate, Channels, OPUS_APPLICATION_AUDIO, &err);
    if (!m_enc || err)
        return false;
    p_ctl(m_enc, OPUS_SET_BITRATE_REQUEST, (int32_t)128000);
    return true;
}

void DeskAudio::start()
{
    m_want = true;
    if (m_rec.state() != QProcess::NotRunning || !loadOpus())
        return;
    m_pcm.clear();
    m_rec.start("parec", { QString("--device=") + SinkName + ".monitor", "--raw",
                           "--format=s16le", "--rate=48000", "--channels=2",
                           "--latency-msec=20", "--client-name=deskshell" });
}

void DeskAudio::stop()
{
    m_want = false;
    if (m_rec.state() != QProcess::NotRunning) {
        m_rec.kill();
        m_rec.waitForFinished(500); // a viewer coming right back records again
    }
    m_pcm.clear();
}

void DeskAudio::readPcm()
{
    m_pcm.append(m_rec.readAllStandardOutput());
    int off = 0;
    unsigned char out[1500];
    while (m_pcm.size() - off >= FrameBytes) {
        const char *frame = m_pcm.constData() + off;
        off += FrameBytes;
        // Nothing plays: the monitor gives zeros; do not send them.
        bool silent = true;
        for (int i = 0; i < FrameBytes && silent; i += 8) {
            quint64 v;
            memcpy(&v, frame + i, 8);
            silent = v == 0;
        }
        if (silent)
            continue;
        const int32_t n = p_encode(m_enc, (const int16_t *)frame, FrameSamples, out, sizeof(out));
        if (n > 0 && onPacket) {
            packets++;
            onPacket(QByteArray((const char *)out, n));
        }
    }
    m_pcm.remove(0, off);
}
