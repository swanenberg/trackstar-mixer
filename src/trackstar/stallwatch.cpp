#include "trackstar/stallwatch.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QProcess>
#include <QStringList>
#include <QtDebug>
#include <chrono>

#include "trackstar/tuning.h"

namespace trackstar {

namespace {
constexpr int kBeatMs = 25;
constexpr int kTuningEveryTicks = 40; // re-read the [TrackStar] knobs about once a second

qint64 nowMs() {
    static QElapsedTimer s_clock = [] {
        QElapsedTimer t;
        t.start();
        return t;
    }();
    return s_clock.elapsed();
}
} // namespace

StallWatch::StallWatch(UserSettingsPointer pConfig, QObject* parent)
        : QObject(parent),
          m_reportDir(pConfig ? pConfig->getSettingsPath() : QDir::tempPath()) {
    m_lastBeatMs.store(nowMs());
    m_timer.setInterval(kBeatMs);
    m_timer.setTimerType(Qt::PreciseTimer);
    connect(&m_timer, &QTimer::timeout, this, &StallWatch::beat);
    m_timer.start();
    m_thread = std::thread([this] { run(); });
}

StallWatch::~StallWatch() {
    m_stop.store(true);
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void StallWatch::beat() {
    m_lastBeatMs.store(nowMs());
    if (++m_ticks % kTuningEveryTicks == 0) {
        // tuning() creates ControlObjects, so it is only called here on the GUI thread
        m_warnMs.store(static_cast<int>(tuning(QStringLiteral("stall_warn_ms"), 150)));
        m_sampleMs.store(static_cast<int>(tuning(QStringLiteral("stall_sample_ms"), 0)));
    }
}

void StallWatch::run() {
    bool inStall = false;
    bool sampled = false;
    qint64 stallStart = 0;
    QString report;
    while (!m_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(kBeatMs));
        const qint64 last = m_lastBeatMs.load();
        const qint64 gap = nowMs() - last;
        if (!inStall) {
            if (gap > m_warnMs.load()) {
                inStall = true;
                sampled = false;
                stallStart = last;
                report.clear();
            }
            continue;
        }
        if (last != stallStart) {
            // the GUI thread is back
            qWarning().nospace() << "TrackStar: GUI thread stalled " << (last - stallStart)
                                 << " ms" << (report.isEmpty() ? "" : " — sample: ")
                                 << qPrintable(report);
            inStall = false;
            continue;
        }
        const int sampleMs = m_sampleMs.load();
        if (!sampled && sampleMs > 0 && gap > sampleMs) {
            sampled = true;
            report = QDir(m_reportDir).filePath(QStringLiteral("trackstar-stall-%1.txt")
                            .arg(QDateTime::currentDateTime().toString(
                                    QStringLiteral("yyyyMMdd-HHmmss"))));
            // 1 s of main-thread backtraces of ourselves; detached, so this thread keeps timing.
            QProcess::startDetached(QStringLiteral("/usr/bin/sample"),
                    {QString::number(QCoreApplication::applicationPid()),
                            QStringLiteral("1"),
                            QStringLiteral("-mainThreadOnly"),
                            QStringLiteral("-file"),
                            report});
        }
    }
}

} // namespace trackstar

#include "moc_stallwatch.cpp"
