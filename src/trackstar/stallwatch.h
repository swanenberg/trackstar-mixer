#pragma once
// TrackStar DJ Mixer: GUI-thread stall diagnostics.
//
// The waveforms are drawn on the GUI thread, so whenever that thread blocks (a database write that
// waits for Ready's transaction, a long slot, …) the waveform stops while the audio plays on. This
// watchdog times such stalls and logs them ("TrackStar: GUI thread stalled 1240 ms"), so the Mixxx
// log shows when and how long, next to whatever else happened. Optionally it captures a backtrace of
// the stalled main thread with /usr/bin/sample while the stall lasts.
//
// Tuning ([TrackStar] controls, live via the bridge):
//   stall_warn_ms    log stalls longer than this (default 150)
//   stall_sample_ms  0 = off; otherwise sample the main thread once a stall lasts this long
//                    (default 0). Reports: <settings>/trackstar-stall-<time>.txt

#include <QObject>
#include <QString>
#include <QTimer>
#include <atomic>
#include <thread>

#include "preferences/usersettings.h"

namespace trackstar {

class StallWatch : public QObject {
    Q_OBJECT
  public:
    explicit StallWatch(UserSettingsPointer pConfig, QObject* parent = nullptr);
    ~StallWatch() override;

  private:
    void beat();
    void run();

    QTimer m_timer;
    std::thread m_thread;
    std::atomic<qint64> m_lastBeatMs{0};
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_warnMs{150};
    std::atomic<int> m_sampleMs{0};
    int m_ticks = 0;
    QString m_reportDir;
};

} // namespace trackstar
