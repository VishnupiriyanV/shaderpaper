#include "backend.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <memory>

namespace {
const QStringList kBuffers{"A", "B", "C", "D"};
const QString kUnit = "shaderpaper.service";
}

Backend::Paths Backend::defaultPaths() {
    return {QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/shaderpaper",
            QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation),
#ifdef Q_OS_WIN
            QCoreApplication::applicationDirPath() + "/shaderpaper-render.exe", {}};
#else
            QCoreApplication::applicationDirPath() + "/shaderpaper-render", "systemctl"};
#endif
}

Backend::Backend(const Paths &paths, QObject *parent) : QObject(parent), m_paths(paths) {
    QDir().mkpath(m_paths.data + "/library");
    refreshLibrary();
    if (m_library.isEmpty()) {
        QFile example(":/example.glsl");
        if (example.open(QIODevice::ReadOnly)) {
            m_name = "Drift";
            m_passes["Image"] = QString::fromUtf8(example.readAll());
            m_dirty = true;
            save();
        }
    }
    // Open on the shader that is the wallpaper now, or else the first one.
    QFile file(active());
    QString current;
    if (file.open(QIODevice::ReadOnly))
        current = QJsonDocument::fromJson(file.readAll())["name"].toString();
    if (m_library.contains(current))
        open(current);
    else if (!m_library.isEmpty())
        open(m_library.first());
    refreshService();
}

QString Backend::file(const QString &name) const { return m_paths.data + "/library/" + name + ".json"; }

void Backend::refreshLibrary() {
    m_library.clear();
    for (const QFileInfo &info : QDir(m_paths.data + "/library").entryInfoList({"*.json"}, QDir::Files, QDir::Name | QDir::IgnoreCase))
        m_library << info.completeBaseName();
    emit libraryChanged();
}

QString Backend::freeName(const QString &base) const {
    QString name = base;
    for (int i = 2; m_library.contains(name, Qt::CaseInsensitive); ++i)
        name = base + " " + QString::number(i);
    return name;
}

void Backend::open(const QString &name) {
    // Never leave a shader whose edits could not be saved.
    if (!save())
        return;
    QFile source(file(name));
    if (!source.open(QIODevice::ReadOnly))
        return;
    const QJsonObject json = QJsonDocument::fromJson(source.readAll()).object();
    m_name = name;
    m_passes = json["passes"].toObject().toVariantMap();
    m_channels = json["channels"].toObject().toVariantMap();
    m_fps = json["fps"].toInt(30);
    m_scale = json["scale"].toDouble(0.75);
    m_dirty = false;
    setResult({}, -1);
    emit passesChanged();
    emit channelsChanged();
    emit settingsChanged();
    emit loaded();
}

void Backend::create() {
    if (!save())
        return;
    m_name = freeName(tr("New shader"));
    m_passes.clear();
    m_channels.clear();
    m_fps = 30;
    m_scale = 0.75;
    m_dirty = true;
    save();
    setResult({}, -1);
    emit passesChanged();
    emit channelsChanged();
    emit settingsChanged();
    emit loaded();
}

QString Backend::fileName(const QString &wanted) {
    static const QRegularExpression forbidden(R"([<>:"/\\|?*\x00-\x1f])");
    static const QRegularExpression device("^(con|prn|aux|nul|com[0-9]|lpt[0-9])(\\.|$)",
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression ends("^[. ]+|[. ]+$");
    QString name = wanted.simplified().replace(forbidden, "-").left(80).remove(ends);
    // Windows reads these as devices, whatever follows the dot.
    if (device.match(name).hasMatch())
        name.prepend('_');
    return name;
}

bool Backend::rename(const QString &wanted) {
    // The name is also the file's name.
    const QString name = fileName(wanted);
    if (name == m_name)
        return true;
    if (name.isEmpty() || m_name.isEmpty() || QFile::exists(file(name)) || !save()
        || !QFile::rename(file(m_name), file(name))) {
        emit loaded(); // Puts the old name back in the field.
        return false;
    }
    m_name = name;
    refreshLibrary();
    emit loaded();
    return true;
}

void Backend::remove() {
    if (m_name.isEmpty() || !QFile::moveToTrash(file(m_name)))
        return;
    const int at = m_library.indexOf(m_name);
    m_dirty = false;
    refreshLibrary();
    if (m_library.isEmpty())
        create();
    else
        open(m_library[qBound(0, at, int(m_library.size()) - 1)]);
}

void Backend::setPass(const QString &pass, const QString &code) {
    if (m_passes.value(pass).toString() == code)
        return;
    m_passes[pass] = code;
    m_dirty = true;
    emit passesChanged();
}

void Backend::setChannel(const QString &pass, int index, const QString &source) {
    QVariantList list = m_channels.value(pass).toList();
    while (list.size() < 4)
        list << "auto";
    if (index < 0 || index > 3 || list[index] == source)
        return;
    list[index] = source;
    m_channels[pass] = list;
    m_dirty = true;
    emit channelsChanged();
}

void Backend::setFps(int fps) {
    if (fps == m_fps)
        return;
    m_fps = fps;
    m_dirty = true;
    emit settingsChanged();
}

void Backend::setScale(double scale) {
    if (qFuzzyCompare(scale, m_scale))
        return;
    m_scale = scale;
    m_dirty = true;
    emit settingsChanged();
}

bool Backend::writeJson(const QString &path, const QJsonObject &json) {
    QSaveFile out(path);
    out.setDirectWriteFallback(false);
    const QByteArray bytes = QJsonDocument(json).toJson();
    if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit())
        return true;
    setResult(path + ": " + out.errorString(), -1);
    return false;
}

bool Backend::save() {
    if (!m_dirty || m_name.isEmpty())
        return true;
    if (!writeJson(file(m_name), {{"name", m_name},
                                  {"passes", QJsonObject::fromVariantMap(m_passes)},
                                  {"channels", QJsonObject::fromVariantMap(m_channels)},
                                  {"fps", m_fps},
                                  {"scale", m_scale}}))
        return false;
    m_dirty = false;
    if (!m_library.contains(m_name))
        refreshLibrary();
    return true;
}

QVariantMap Backend::resolvedChannels(const QVariantMap &passes, const QVariantMap &channels) {
    // Shadertoy keeps what iChannel0-3 read outside the code, so a paste never
    // says. The usual arrangement: a buffer reads itself first, the image
    // reads the buffers in order, and a shader without buffers reads noise.
    QStringList buffers;
    for (const QString &letter : kBuffers)
        if (!passes.value("Buffer " + letter).toString().trimmed().isEmpty())
            buffers << letter;
    QVariantMap resolved;
    for (auto it = passes.begin(); it != passes.end(); ++it) {
        if (it.key() == "Common")
            continue;
        QStringList order = buffers;
        const QString self = it.key().section(' ', 1);
        if (order.removeOne(self))
            order.prepend(self);
        const QVariantList chosen = channels.value(it.key()).toList();
        const QString code = it.value().toString() + passes.value("Common").toString();
        QVariantList list;
        for (int i = 0; i < 4; ++i) {
            QString source = chosen.value(i, "auto").toString();
            if (source == "auto")
                source = !code.contains("iChannel" + QString::number(i)) ? "none" : order.value(i, "noise");
            list << source;
        }
        resolved[it.key()] = list;
    }
    return resolved;
}

void Backend::setBusy(bool busy) {
    m_busy = busy;
    emit busyChanged();
}

void Backend::setResult(const QString &error, double load) {
    m_error = error;
    m_load = load;
    emit resultChanged();
}

void Backend::start(const QString &program, const QStringList &arguments, int timeout, Done done) {
    auto *process = new QProcess(this);
    // Closing the window must not cut off a service call half way.
    auto lock = std::make_shared<QEventLoopLocker>();
    connect(process, &QProcess::finished, this, [=](int code, QProcess::ExitStatus status) {
        Q_UNUSED(lock)
        process->deleteLater();
        if (done)
            done(status == QProcess::NormalExit ? code : -1, process->readAllStandardOutput(),
                 process->readAllStandardError());
    });
    connect(process, &QProcess::errorOccurred, this, [=](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return;
        process->deleteLater();
        if (done)
            done(-1, {}, (program + ": " + process->errorString()).toUtf8());
    });
    QTimer::singleShot(timeout, process, [process] { process->kill(); });
    process->start(program, arguments);
}

void Backend::service(const QString &verb, Done done) {
    if (m_paths.systemctl.isEmpty())
        start(m_paths.renderer, {"--service", verb, active()}, 15000, std::move(done));
    else
        start(m_paths.systemctl, {"--user", verb, kUnit}, 15000, std::move(done));
}

void Backend::systemd(const QStringList &arguments, std::function<void()> then) {
    start(m_paths.systemctl, QStringList{"--user"} + arguments, 15000,
          [then](int, const QByteArray &, const QByteArray &) { then(); });
}

void Backend::prepareService(std::function<void()> then) {
    if (m_paths.systemctl.isEmpty())
        return then();
    // Trying several shaders in a row isn't the service crashing.
    systemd({"daemon-reload"}, [=, this] { systemd({"reset-failed", kUnit}, then); });
}

void Backend::refreshService() {
    service("is-active", [this](int, const QByteArray &out, const QByteArray &) {
        m_running = out.trimmed() == "active";
        emit runningChanged();
    });
    service("is-enabled", [this](int, const QByteArray &out, const QByteArray &) {
        m_atLogin = out.trimmed() == "enabled";
        emit atLoginChanged();
    });
}

bool Backend::writeUnit() {
    if (m_paths.systemctl.isEmpty())
        return true;
    const QString folder = m_paths.config + "/systemd/user";
    QDir().mkpath(folder);
    QSaveFile unit(folder + "/" + kUnit);
    unit.setDirectWriteFallback(false);
    // systemd reads a percent sign as the start of a specifier.
    auto quoted = [](QString path) { return "\"" + path.replace('%', "%%") + "\""; };
    const QByteArray text = ("[Unit]\nDescription=Shaderpaper live wallpaper\nPartOf=graphical-session.target\n"
                             "After=graphical-session.target\nConditionPathExists=" + active().replace('%', "%%")
                             + "\nStartLimitIntervalSec=60\nStartLimitBurst=4\n\n[Service]\nExecStart=" + quoted(m_paths.renderer)
                             + " " + quoted(active()) + "\nRestart=on-failure\nRestartSec=2\n\n[Install]\n"
                             "WantedBy=graphical-session.target\n").toUtf8();
    if (unit.open(QIODevice::WriteOnly) && unit.write(text) == text.size() && unit.commit())
        return true;
    setResult(unit.fileName() + ": " + unit.errorString(), -1);
    return false;
}

void Backend::setAtLogin(bool on) {
    if (on == m_atLogin || (on && !writeUnit()))
        return;
    prepareService([this, on] {
        service(on ? "enable" : "disable", [this](int code, const QByteArray &, const QByteArray &err) {
            if (code)
                setResult(QString::fromUtf8(err).trimmed(), m_load);
            refreshService();
        });
    });
}

void Backend::apply(int width, int height) {
    if (m_busy || m_name.isEmpty() || !save())
        return;
    const QJsonObject json{{"name", m_name},
                           {"passes", QJsonObject::fromVariantMap(m_passes)},
                           {"channels", QJsonObject::fromVariantMap(resolvedChannels(m_passes, m_channels))},
                           {"fps", m_fps},
                           {"scale", m_scale}};
    // Try it out of sight first: a shader that fails leaves the wallpaper as
    // it is.
    const QString candidate = m_paths.data + "/candidate.json";
    if (!writeJson(candidate, json))
        return;
    setBusy(true);
    setResult({}, -1);
    const QStringList arguments{"--check", candidate, QString::number(qRound(width * m_scale)),
                                QString::number(qRound(height * m_scale))};
    start(m_paths.renderer, arguments, 20000, [=, this](int code, const QByteArray &out, const QByteArray &err) {
        QFile::remove(candidate);
        if (code) {
            QStringList lines = QString::fromUtf8(err).split('\n', Qt::SkipEmptyParts);
            lines.removeIf([](const QString &line) { return line.startsWith("ATTENTION: default value"); });
            setResult(lines.isEmpty() ? tr("The shader is too heavy for this GPU") : lines.join('\n'), -1);
            setBusy(false);
            return;
        }
        const double load = QJsonDocument::fromJson(out)["ms"].toDouble() * m_fps / 1000;
        if (!writeJson(active(), json) || !writeUnit()) {
            setBusy(false);
            return;
        }
        prepareService([=, this] {
            service("restart", [=, this](int code, const QByteArray &, const QByteArray &err) {
                setResult(code ? QString::fromUtf8(err).trimmed() : QString(), code ? -1 : load);
                setBusy(false);
                refreshService();
            });
        });
    });
}

void Backend::stop() {
    service("stop", [this](int, const QByteArray &, const QByteArray &) { refreshService(); });
}
