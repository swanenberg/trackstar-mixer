#include "trackstar/devicewatch.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QHash>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QtDebug>
#include <algorithm>
#include <vector>

#include "soundio/soundmanager.h"
#include "soundio/soundmanagerconfig.h"
#include "soundio/soundmanagerutil.h"
#include "soundio/sounddevice.h"

#ifdef Q_OS_MACOS
#include <CoreAudio/CoreAudio.h>
#endif

namespace trackstar {

namespace {

const QString kGroup = QStringLiteral("[TrackStar]");
const QString kAlways = QStringLiteral("always");
const QString kNever = QStringLiteral("never");
constexpr int kDebounceMs = 1500;

#ifdef Q_OS_MACOS
// kAudioObjectPropertyElementMain (macOS 12 SDK) == kAudioObjectPropertyElementMaster == 0
constexpr AudioObjectPropertyElement kElementMain = 0;

const AudioObjectPropertyAddress kDevicesAddress = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kElementMain};

OSStatus devicesChangedCallback(AudioObjectID,
        UInt32,
        const AudioObjectPropertyAddress*,
        void* clientData) {
    auto* pWatch = static_cast<DeviceWatch*>(clientData);
    // CoreAudio calls this on its own thread; hop to the GUI thread.
    QMetaObject::invokeMethod(pWatch, "scheduleCheck", Qt::QueuedConnection);
    return noErr;
}

QString coreAudioName(AudioObjectID id) {
    const AudioObjectPropertyAddress address = {
            kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kElementMain};
    CFStringRef name = nullptr;
    UInt32 size = sizeof(name);
    if (AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, &name) != noErr ||
            name == nullptr) {
        return QString();
    }
    const QString result = QString::fromCFString(name);
    CFRelease(name);
    return result;
}

int outputChannels(AudioObjectID id) {
    const AudioObjectPropertyAddress address = {
            kAudioDevicePropertyStreamConfiguration,
            kAudioObjectPropertyScopeOutput,
            kElementMain};
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &address, 0, nullptr, &size) != noErr || size == 0) {
        return 0;
    }
    std::vector<char> raw(size);
    auto* pList = reinterpret_cast<AudioBufferList*>(raw.data());
    if (AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, pList) != noErr) {
        return 0;
    }
    int channels = 0;
    for (UInt32 i = 0; i < pList->mNumberBuffers; ++i) {
        channels += static_cast<int>(pList->mBuffers[i].mNumberChannels);
    }
    return channels;
}

UInt32 transportType(AudioObjectID id) {
    const AudioObjectPropertyAddress address = {
            kAudioDevicePropertyTransportType,
            kAudioObjectPropertyScopeGlobal,
            kElementMain};
    UInt32 type = 0;
    UInt32 size = sizeof(type);
    if (AudioObjectGetPropertyData(id, &address, 0, nullptr, &size, &type) != noErr) {
        return 0;
    }
    return type;
}
#endif // Q_OS_MACOS

QString configItem(const QString& deviceName) {
    QString item = deviceName;
    // mixxx.cfg splits "item value" at whitespace: keep the key to one token.
    item.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9]+")), QStringLiteral("_"));
    return QStringLiteral("AudioSwitch_") + item;
}

} // namespace

DeviceWatch::DeviceWatch(SoundManager* pSoundManager, UserSettingsPointer pConfig, QObject* parent)
        : QObject(parent),
          m_pSoundManager(pSoundManager),
          m_pConfig(pConfig) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(kDebounceMs);
    connect(&m_debounce, &QTimer::timeout, this, &DeviceWatch::check);
    check(); // baseline: devices present now are not "new"
#ifdef Q_OS_MACOS
    const OSStatus status = AudioObjectAddPropertyListener(
            kAudioObjectSystemObject, &kDevicesAddress, devicesChangedCallback, this);
    if (status == noErr) {
        m_listener = this;
        qInfo() << "TrackStar DeviceWatch: watching CoreAudio outputs," << m_present.size() << "present";
    } else {
        qWarning() << "TrackStar DeviceWatch: AudioObjectAddPropertyListener failed" << status;
    }
#endif
}

DeviceWatch::~DeviceWatch() {
#ifdef Q_OS_MACOS
    if (m_listener != nullptr) {
        AudioObjectRemovePropertyListener(
                kAudioObjectSystemObject, &kDevicesAddress, devicesChangedCallback, this);
        m_listener = nullptr;
    }
#endif
    if (m_pDialog) {
        m_pDialog->deleteLater();
    }
}

// static
QList<DeviceWatch::Output> DeviceWatch::enumerateOutputs() {
    QList<Output> outputs;
#ifdef Q_OS_MACOS
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(
                kAudioObjectSystemObject, &kDevicesAddress, 0, nullptr, &size) != noErr ||
            size == 0) {
        return outputs;
    }
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    if (AudioObjectGetPropertyData(
                kAudioObjectSystemObject, &kDevicesAddress, 0, nullptr, &size, ids.data()) !=
            noErr) {
        return outputs;
    }
    ids.resize(size / sizeof(AudioObjectID));
    for (AudioObjectID id : ids) {
        const int channels = outputChannels(id);
        if (channels <= 0) {
            continue;
        }
        Output out;
        out.name = coreAudioName(id);
        if (out.name.isEmpty()) {
            continue;
        }
        out.channels = channels;
        const UInt32 transport = transportType(id);
        out.bluetooth = transport == kAudioDeviceTransportTypeBluetooth ||
                transport == kAudioDeviceTransportTypeBluetoothLE;
        out.builtIn = transport == kAudioDeviceTransportTypeBuiltIn;
        outputs.append(out);
    }
#endif
    return outputs;
}

// static
QString DeviceWatch::defaultOutputName() {
#ifdef Q_OS_MACOS
    const AudioObjectPropertyAddress address = {
            kAudioHardwarePropertyDefaultOutputDevice,
            kAudioObjectPropertyScopeGlobal,
            kElementMain};
    AudioObjectID id = kAudioObjectUnknown;
    UInt32 size = sizeof(id);
    if (AudioObjectGetPropertyData(
                kAudioObjectSystemObject, &address, 0, nullptr, &size, &id) == noErr &&
            id != kAudioObjectUnknown) {
        return coreAudioName(id);
    }
#endif
    return QString();
}

void DeviceWatch::scheduleCheck() {
    m_debounce.start();
}

QString DeviceWatch::currentMainOutput() const {
    const auto outputs = m_pSoundManager->getConfig().getOutputs();
    for (auto it = outputs.cbegin(); it != outputs.cend(); ++it) {
        if (it.value().getType() == AudioPathType::Main) {
            return it.key().name;
        }
    }
    return QString();
}

QString DeviceWatch::remembered(const QString& name) const {
    return m_pConfig->getValueString(ConfigKey(kGroup, configItem(name)));
}

void DeviceWatch::remember(const QString& name, const QString& choice) {
    m_pConfig->set(ConfigKey(kGroup, configItem(name)), ConfigValue(choice));
}

void DeviceWatch::check() {
    const QList<Output> outputs = enumerateOutputs();
    QSet<QString> present;
    QHash<QString, Output> byName;
    for (const Output& out : outputs) {
        present.insert(out.name);
        byName.insert(out.name, out);
    }
    if (!m_baselined) {
        m_present = present;
        m_baselined = true;
        return;
    }
    QStringList added;
    for (const QString& name : present) {
        if (!m_present.contains(name)) {
            added.append(name);
        }
    }
    QStringList gone;
    for (const QString& name : m_present) {
        if (!present.contains(name)) {
            gone.append(name);
        }
    }
    m_present = present;
    if (added.isEmpty() && gone.isEmpty()) {
        return;
    }
    added.sort();
    qInfo() << "TrackStar DeviceWatch: outputs added" << added << "gone" << gone;

    const QString mainOut = currentMainOutput();
    for (const QString& name : added) {
        const QString choice = remembered(name);
        if (choice == kNever) {
            qInfo() << "TrackStar DeviceWatch: ignoring" << name << "(remembered)";
            continue;
        }
        if (choice == kAlways || name == mainOut) {
            // Remembered, or the configured main output came back (Bluetooth reconnected):
            // reopen it without asking.
            switchTo(name);
            return;
        }
        const Output& out = byName.value(name);
        offerSwitch(name,
                out.bluetooth ? tr("Bluetooth speaker %1 is now connected.").arg(name)
                              : tr("Audio output %1 is now available.").arg(name));
        return; // one question at a time; the rest shows up on the next change
    }
    if (!mainOut.isEmpty() && gone.contains(mainOut)) {
        // The speaker we play through went away: the audio has stopped. Offer the system default,
        // or the built-in output when the default still points at the lost device.
        QString fallback = defaultOutputName();
        if (fallback.isEmpty() || !present.contains(fallback) || fallback == mainOut) {
            fallback.clear();
            for (const Output& out : outputs) {
                if (out.builtIn) {
                    fallback = out.name;
                    break;
                }
            }
        }
        if (fallback.isEmpty()) {
            qWarning() << "TrackStar DeviceWatch: main output" << mainOut << "lost, no fallback";
            return;
        }
        offerSwitch(fallback, tr("Audio output %1 was disconnected — the sound has stopped.").arg(mainOut));
    }
}

void DeviceWatch::offerSwitch(const QString& name, const QString& reason) {
    if (m_pDialog) {
        m_pDialog->deleteLater();
    }
    auto* pBox = new QMessageBox(QMessageBox::Question,
            tr("TrackStar DJ Mixer"),
            reason + QStringLiteral("\n\n") + tr("Switch the main output to %1?").arg(name),
            QMessageBox::NoButton,
            nullptr);
    pBox->setAttribute(Qt::WA_DeleteOnClose);
    pBox->setWindowModality(Qt::NonModal);
    pBox->setWindowFlag(Qt::WindowStaysOnTopHint, true);
    QPushButton* pSwitch = pBox->addButton(tr("Switch"), QMessageBox::AcceptRole);
    pBox->addButton(tr("Not now"), QMessageBox::RejectRole);
    pBox->setDefaultButton(pSwitch);
    auto* pRemember = new QCheckBox(tr("Remember this choice for %1").arg(name), pBox);
    pBox->setCheckBox(pRemember);
    m_pDialog = pBox;
    connect(pBox, &QMessageBox::finished, this, [this, pBox, pSwitch, pRemember, name](int) {
        const bool doSwitch = pBox->clickedButton() == pSwitch;
        if (pRemember->isChecked()) {
            remember(name, doSwitch ? kAlways : kNever);
        }
        if (doSwitch) {
            switchTo(name);
        } else {
            qInfo() << "TrackStar DeviceWatch: kept current output, declined" << name;
        }
    });
    pBox->show();
    pBox->raise();
    pBox->activateWindow();
}

bool DeviceWatch::switchTo(const QString& name) {
    const SoundManagerConfig previous = m_pSoundManager->getConfig();
    SoundManagerConfig config = previous;
    const QString oldMain = currentMainOutput();
    const auto outputs = config.getOutputs();
    const auto inputs = config.getInputs();
    qInfo() << "TrackStar DeviceWatch: switching main output" << oldMain << "->" << name;

    // Re-enumerate (PortAudio only sees new devices after a re-initialisation); this closes the
    // running streams, which setConfig() below reopens.
    m_pSoundManager->clearAndQueryDevices();
    const QList<SoundDevicePointer> devices =
            m_pSoundManager->getDeviceList(config.getAPI(), true, true);
    auto byName = [&devices](const QString& deviceName) -> SoundDevicePointer {
        for (const SoundDevicePointer& pDevice : devices) {
            if (pDevice->getDisplayName() == deviceName) {
                return pDevice;
            }
        }
        return SoundDevicePointer();
    };
    const SoundDevicePointer pTarget = byName(name);
    if (!pTarget) {
        qWarning() << "TrackStar DeviceWatch:" << name << "not in the device list after re-query";
        m_pSoundManager->setConfig(previous);
        QMessageBox::warning(nullptr,
                tr("TrackStar DJ Mixer"),
                tr("%1 is not available as an audio device (yet). Try again in a moment via "
                   "Preferences → Sound Hardware.")
                        .arg(name));
        return false;
    }

    // Only the Main path moves; every other output and input stays where it was (resolved by
    // name, because device indices shift after a re-query) and is dropped if its device is gone.
    config.clearOutputs();
    config.clearInputs();
    bool haveMain = false;
    for (auto it = outputs.cbegin(); it != outputs.cend(); ++it) {
        AudioOutput out = it.value();
        if (out.getType() == AudioPathType::Main) {
            const int channels = out.getChannelGroup().getChannelCount();
            if (out.getChannelGroup().getChannelBase() + channels > pTarget->getNumOutputChannels()) {
                out = AudioOutput(AudioPathType::Main, 0, mixxx::audio::ChannelCount(2));
            }
            config.addOutput(pTarget->getDeviceId(), out);
            haveMain = true;
            continue;
        }
        const SoundDevicePointer pDevice = byName(it.key().name);
        if (!pDevice) {
            qWarning() << "TrackStar DeviceWatch: dropping output on missing device" << it.key().name;
            continue;
        }
        config.addOutput(pDevice->getDeviceId(), out);
    }
    if (!haveMain) {
        config.addOutput(pTarget->getDeviceId(),
                AudioOutput(AudioPathType::Main, 0, mixxx::audio::ChannelCount(2)));
    }
    for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
        const SoundDevicePointer pDevice = byName(it.key().name);
        if (!pDevice) {
            qWarning() << "TrackStar DeviceWatch: dropping input on missing device" << it.key().name;
            continue;
        }
        config.addInput(pDevice->getDeviceId(), it.value());
    }

    const SoundDeviceStatus status = m_pSoundManager->setConfig(config);
    if (status != SoundDeviceStatus::Ok) {
        const QString error = m_pSoundManager->getLastErrorMessage(status);
        qWarning() << "TrackStar DeviceWatch: switch failed:" << error << "- restoring";
        m_pSoundManager->setConfig(previous);
        QMessageBox::warning(nullptr,
                tr("TrackStar DJ Mixer"),
                tr("Could not switch to %1:\n%2").arg(name, error));
        return false;
    }
    qInfo() << "TrackStar DeviceWatch: main output is now" << name;
    return true;
}

} // namespace trackstar

#include "moc_devicewatch.cpp"
