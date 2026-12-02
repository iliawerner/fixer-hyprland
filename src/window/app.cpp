#include "app.h"

#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QQmlContext>
#include <QQmlError>
#include <QQmlNetworkAccessManagerFactory>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "textutil.h"

namespace fixer {

namespace {

const QString builtInFolder = ":/window";
const QString mainFile = "Main.qml";

// The built-in window shows files from this machine and has no business on
// the network. Whatever in it asks for a remote file gets a request that goes
// nowhere: no piece of text can make the window fetch anything.
class OfflineManager final : public QNetworkAccessManager {
public:
    using QNetworkAccessManager::QNetworkAccessManager;

protected:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &, QIODevice *device) override {
        return QNetworkAccessManager::createRequest(operation, QNetworkRequest(QUrl()), device);
    }
};

class OfflineFactory final : public QQmlNetworkAccessManagerFactory {
public:
    QNetworkAccessManager *create(QObject *parent) override { return new OfflineManager(parent); }
};

// Waits for `condition` with the event loop running. False when it did not
// come true in time.
template <typename Condition>
bool waitFor(Condition condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QEventLoop loop;
        QTimer::singleShot(10, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

} // namespace

WindowApp::WindowApp(WindowOptions options, QObject *parent) : QObject(parent), m_options(std::move(options)) {
    m_services = m_options.services ? m_options.services
                                    : std::make_shared<SystemWindowServices>(m_options.paths);
    m_background = std::make_unique<Background>(m_options.inlineWork);
    m_theme = std::make_unique<Theme>(m_options.themeDirectory, m_options.hyprctl);
    m_translator = std::make_unique<Translator>(m_options.paths.catalogsDir, m_options.languageFile);
    m_history = std::make_unique<HistoryModel>(m_options.paths.historyDir, m_background.get());

    Backend::Deps deps;
    deps.paths = m_options.paths;
    deps.services = m_services.get();
    deps.background = m_background.get();
    deps.theme = m_theme.get();
    deps.translator = m_translator.get();
    deps.history = m_history.get();
    deps.fixerProgram = m_options.fixerProgram;
    deps.version = m_options.version;
    m_backend = std::make_unique<Backend>(deps);
}

WindowApp::~WindowApp() {
    // A request that is on its way is given up first, so that waiting for the
    // background work below never waits for the network.
    m_backend->shutDown();
    m_engine.reset();
    if (qGuiApp)
        QCoreApplication::removeTranslator(m_translator.get());
}

bool WindowApp::loadFrom(const QUrl &url, bool offline) {
    auto engine = std::make_unique<QQmlApplicationEngine>();
    QStringList errors;
    connect(engine.get(), &QQmlEngine::warnings, this, [&errors](const QList<QQmlError> &warnings) {
        for (const QQmlError &warning : warnings)
            errors << singleLine(warning.toString(), 300);
    });
    static OfflineFactory offlineFactory;
    if (offline)
        engine->setNetworkAccessManagerFactory(&offlineFactory);
    QQmlContext *context = engine->rootContext();
    context->setContextProperty("theme", m_theme.get());
    context->setContextProperty("translator", m_translator.get());
    context->setContextProperty("history", m_history.get());
    context->setContextProperty("backend", m_backend.get());
    context->setContextProperty("initialWidth", m_options.size.isValid() ? m_options.size.width() : 1100);
    context->setContextProperty("initialHeight", m_options.size.isValid() ? m_options.size.height() : 700);
    connect(m_translator.get(), &Translator::changed, engine.get(), &QQmlEngine::retranslate);
    engine->load(url);
    const bool loaded = !engine->rootObjects().isEmpty()
                        && qobject_cast<QQuickWindow *>(engine->rootObjects().constFirst()) != nullptr;
    disconnect(engine.get(), &QQmlEngine::warnings, this, nullptr);
    if (!loaded) {
        m_loadErrors += errors;
        return false;
    }
    m_engine = std::move(engine);
    return true;
}

// --row and --show: where the window starts, once there is a list to start in.
void WindowApp::applyStart() {
    if (m_options.startRow <= 0 && m_options.startMode.isEmpty())
        return;
    const auto apply = [this] {
        if (m_options.startRow > 0)
            m_history->setCurrentRow(m_options.startRow - 1);
        if (!m_options.startMode.isEmpty() && window())
            window()->setProperty("mode", m_options.startMode);
    };
    if (m_history->loaded())
        return apply();
    connect(m_history.get(), &HistoryModel::loadedChanged, this, apply, Qt::SingleShotConnection);
}

bool WindowApp::load() {
    if (qGuiApp)
        QCoreApplication::installTranslator(m_translator.get());
    m_loadErrors.clear();
    m_usesOwnQml = false;

    const QString own = m_options.paths.windowDir + '/' + mainFile;
    if (!m_options.builtInOnly && QFileInfo(own).isFile()) {
        // The user's own window is theirs in every way, the network included.
        if (loadFrom(QUrl::fromLocalFile(own), false)) {
            m_usesOwnQml = true;
            applyStart();
            return true;
        }
        m_backend->addProblem(QString("Your own %1 did not load, so this is the built-in window. "
                                      "Run fixer open in a terminal to see why.").arg(own));
    }
    if (!loadFrom(QUrl("qrc" + builtInFolder + '/' + mainFile), true))
        return false;
    applyStart();
    return true;
}

QQuickWindow *WindowApp::window() const {
    if (!m_engine || m_engine->rootObjects().isEmpty())
        return nullptr;
    return qobject_cast<QQuickWindow *>(m_engine->rootObjects().constFirst());
}

bool WindowApp::grabTo(const QString &file, int timeoutMs) {
    QQuickWindow *shown = window();
    if (!shown)
        return false;
    if (!waitFor([this] { return m_history->loaded(); }, timeoutMs))
        return false;
    // A few turns of the event loop let the list lay itself out and the key
    // lookup arrive before the picture is taken.
    waitFor([] { return false; }, 150);
    const QImage image = shown->grabWindow();
    return !image.isNull() && image.save(file, "PNG");
}

QStringList WindowApp::builtInFiles() {
    return QDir(builtInFolder).entryList({"*.qml"}, QDir::Files, QDir::Name);
}

Result<QStringList> WindowApp::eject(const QString &folder, bool force) {
    if (!QDir().mkpath(folder))
        return Error{ErrorCode::Internal, QString("The folder %1 could not be created.").arg(folder), {}};
    QStringList written;
    for (const QString &name : builtInFiles()) {
        const QString target = folder + '/' + name;
        if (QFileInfo::exists(target) && !force)
            continue;
        QFile source(builtInFolder + '/' + name);
        if (!source.open(QIODevice::ReadOnly))
            return Error{ErrorCode::Internal, QString("The built-in %1 could not be read.").arg(name), {}};
        const VoidResult saved = writeFileAtomically(target, source.readAll(), false);
        if (!saved.ok())
            return saved.error();
        written << target;
    }
    return written;
}

} // namespace fixer
