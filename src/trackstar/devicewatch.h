#pragma once
// TrackStar DJ Mixer: audio-output hotplug.
//
// Mixxx only enumerates sound devices at startup (PortAudio sees new CoreAudio devices only after
// Pa_Terminate/Pa_Initialize). A Bluetooth speaker that is paired while the Mixer runs therefore never
// shows up until a restart. DeviceWatch listens to CoreAudio's device list, and when an output device
// appears it asks "Switch the main output to <name>?"; on yes it re-queries the devices and moves the
// outputs that were on the old main device to the new one. A choice can be remembered per device
// ([TrackStar] AudioSwitch_<name> = always|never in mixxx.cfg). When the current main output disappears
// (speaker switched off) it offers the system's default output instead.

#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QTimer>

#include "preferences/usersettings.h"

class SoundManager;
class QMessageBox;

namespace trackstar {

class DeviceWatch : public QObject {
    Q_OBJECT
  public:
    DeviceWatch(SoundManager* pSoundManager, UserSettingsPointer pConfig, QObject* parent = nullptr);
    ~DeviceWatch() override;

    struct Output {
        QString name;
        int channels = 0;
        bool bluetooth = false;
        bool builtIn = false;
    };
    /// Output devices CoreAudio knows right now (empty on other platforms).
    static QList<Output> enumerateOutputs();
    /// Name of CoreAudio's default output device (empty if unknown).
    static QString defaultOutputName();

  public slots:
    /// Called (queued) from the CoreAudio listener; debounced because Bluetooth devices flap while
    /// they connect.
    void scheduleCheck();
    void check();

  private:
    QString currentMainOutput() const;
    void offerSwitch(const QString& name, const QString& reason);
    bool switchTo(const QString& name);
    QString remembered(const QString& name) const;
    void remember(const QString& name, const QString& choice);

    SoundManager* m_pSoundManager;
    UserSettingsPointer m_pConfig;
    QSet<QString> m_present;
    bool m_baselined = false;
    QTimer m_debounce;
    QPointer<QMessageBox> m_pDialog;
    void* m_listener = nullptr; // platform handle
};

} // namespace trackstar
