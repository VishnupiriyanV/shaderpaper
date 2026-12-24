#pragma once

#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <functional>

// The shader library, the shader being edited, and the wallpaper service that
// draws it. The drawing itself happens in shaderpaper-render.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QStringList library READ library NOTIFY libraryChanged)
    Q_PROPERTY(QString name READ name NOTIFY loaded)
    Q_PROPERTY(QVariantMap passes READ passes NOTIFY passesChanged)
    Q_PROPERTY(QVariantMap channels READ channels NOTIFY channelsChanged)
    Q_PROPERTY(int fps READ fps WRITE setFps NOTIFY settingsChanged)
    Q_PROPERTY(double scale READ scale WRITE setScale NOTIFY settingsChanged)
    Q_PROPERTY(bool atLogin READ atLogin WRITE setAtLogin NOTIFY atLoginChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY resultChanged)
    Q_PROPERTY(double load READ load NOTIFY resultChanged)

public:
    // Tests pass temp directories, a fake renderer and a fake systemctl. On
    // Windows there is no systemctl: the renderer looks after itself.
    struct Paths {
        QString data, config, renderer, systemctl;
    };
    static Paths defaultPaths();
    explicit Backend(const Paths &paths = defaultPaths(), QObject *parent = nullptr);

    QStringList library() const { return m_library; }
    QString name() const { return m_name; }
    QVariantMap passes() const { return m_passes; }
    QVariantMap channels() const { return m_channels; }
    int fps() const { return m_fps; }
    double scale() const { return m_scale; }
    bool atLogin() const { return m_atLogin; }
    bool running() const { return m_running; }
    bool busy() const { return m_busy; }
    // What the renderer said about the last shader applied: compiler output is
    // English in every language.
    QString error() const { return m_error; }
    // The share of the GPU's time the last shader applied needs, 0 to 1, or
    // negative when nothing has been measured.
    double load() const { return m_load; }

    void setFps(int fps);
    void setScale(double scale);
    void setAtLogin(bool on);

    Q_INVOKABLE void open(const QString &name);
    Q_INVOKABLE void create();
    Q_INVOKABLE bool rename(const QString &name);
    Q_INVOKABLE void remove();
    Q_INVOKABLE void setPass(const QString &pass, const QString &code);
    Q_INVOKABLE void setChannel(const QString &pass, int index, const QString &source);
    Q_INVOKABLE void apply(int width, int height);
    Q_INVOKABLE void stop();
    Q_INVOKABLE bool save();

    // What each pass reads once "auto" is replaced with a guess.
    static QVariantMap resolvedChannels(const QVariantMap &passes, const QVariantMap &channels);

    // The nearest name that can be a file on Linux and on Windows.
    static QString fileName(const QString &wanted);

signals:
    void libraryChanged();
    void loaded();
    void passesChanged();
    void channelsChanged();
    void settingsChanged();
    void atLoginChanged();
    void runningChanged();
    void busyChanged();
    void resultChanged();

private:
    using Done = std::function<void(int code, const QByteArray &out, const QByteArray &err)>;
    void start(const QString &program, const QStringList &arguments, int timeout, Done done);
    // Asks for "stop", "restart", "enable", "disable", "is-active" or
    // "is-enabled" of the live wallpaper.
    void service(const QString &verb, Done done);
    // Runs a systemctl command that may fail without harm.
    void systemd(const QStringList &arguments, std::function<void()> then);
    void prepareService(std::function<void()> then);
    void refreshLibrary();
    void refreshService();
    void setBusy(bool busy);
    void setResult(const QString &error, double load);
    bool writeUnit();
    bool writeJson(const QString &path, const QJsonObject &json);
    QString file(const QString &name) const;
    QString freeName(const QString &base) const;
    QString active() const { return m_paths.data + "/active.json"; }

    Paths m_paths;
    QStringList m_library;
    QString m_name, m_error;
    QVariantMap m_passes, m_channels;
    int m_fps = 30;
    double m_scale = 0.75, m_load = -1;
    bool m_atLogin = false, m_running = false, m_busy = false, m_dirty = false;
};
