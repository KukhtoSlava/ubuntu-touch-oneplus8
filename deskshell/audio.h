// Sound of the desktop's apps, for the viewer.
//
// The apps play into a PulseAudio null sink of their own ("deskshell": the
// launcher sets PULSE_SINK), so they are not heard on the phone. While
// somebody watches, its monitor is recorded (parec), cut into 20 ms frames,
// encoded to Opus (libopus, loaded at run time) and handed out as packets;
// the browser decodes them (WebCodecs) and plays them. Silence is not sent.
#ifndef DESKSHELL_AUDIO_H
#define DESKSHELL_AUDIO_H

#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <functional>

class DeskAudio : public QObject
{
    Q_OBJECT
public:
    static constexpr const char *SinkName = "deskshell";

    explicit DeskAudio(QObject *parent = nullptr);
    ~DeskAudio() override;

    // Creates the sink unless it is there (once, at start).
    void ensureSink();
    // Recording on/off (a viewer came / left).
    void start();
    void stop();
    // Each Opus packet (20 ms, 48 kHz stereo).
    std::function<void(const QByteArray &)> onPacket;

    quint64 packets = 0;

private:
    void readPcm();
    bool loadOpus();

    QProcess m_rec;
    QByteArray m_pcm;
    bool m_want = false;
    void *m_lib = nullptr;
    void *m_enc = nullptr;
};

#endif
