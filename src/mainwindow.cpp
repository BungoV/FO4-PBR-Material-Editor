#include "mainwindow.h"

#include "colorpicker.h"
#include "colorrampwidget.h"
#include "convertworkspace.h"
#include "disclosureicon.h"
#include "dragnumericedit.h"
#include "mainwindow_detail.h"
#include "materialpreviewwidget.h"
#include "openpbrinputcard.h"
#include "previewenvironmentsettings.h"
#include "texturearchive.h"
#include "texturebrowserdialog.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "upscaler.h"
#include "wheelfocusguard.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QClipboard>
#include <QDateTime>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QUrl>
#include <QComboBox>
#include <QCompleter>
#include <QCoreApplication>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QDir>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QJsonDocument>
#include <QMenuBar>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QTabBar>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabWidget>
#include <QStatusBar>
#include <QStyledItemDelegate>
#include <QStandardPaths>
#include <QStringListModel>
#include <QHeaderView>
#include <QToolButton>
#include <QTreeWidget>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>
#include <QVBoxLayout>
#include <QLibrary>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#endif

#include <algorithm>
#include <utility>

namespace {

class DocumentCommand final : public QUndoCommand {
public:
    DocumentCommand(const QString& text, const Pbr::MaterialDocument& before, const Pbr::MaterialDocument& after,
        std::function<void(const Pbr::MaterialDocument&)> apply)
        : QUndoCommand(text), m_before(before), m_after(after), m_apply(std::move(apply))
        , m_timestamp(QDateTime::currentMSecsSinceEpoch()) {}

    void undo() override { m_apply(m_before); }
    void redo() override
    {
        if (m_firstRedo) { m_firstRedo = false; return; }
        m_apply(m_after);
    }

    // Same-description edits arriving in quick succession (a value drag emits
    // one command per mouse move) collapse into a single undo step.
    int id() const override { return 0xD0C; }
    bool mergeWith(const QUndoCommand* other) override
    {
        const auto* command = static_cast<const DocumentCommand*>(other);
        if (command->text() != text()) return false;
        if (command->m_timestamp - m_timestamp > 800) return false;
        m_after = command->m_after;
        m_timestamp = command->m_timestamp;
        return true;
    }

private:
    Pbr::MaterialDocument m_before;
    Pbr::MaterialDocument m_after;
    std::function<void(const Pbr::MaterialDocument&)> m_apply;
    bool m_firstRedo = true;
    qint64 m_timestamp = 0;
};

QString uvLayerPageName(const QString& uvSet)
{
    if (uvSet == QStringLiteral("UV1")) return QStringLiteral("Secondary UV Textures");
    if (uvSet == QStringLiteral("UV2")) return QStringLiteral("Tertiary UV Textures");
    return QStringLiteral("Primary UV Textures");
}

QString autosaveFileName(const QString& fileName)
{
    return fileName.isEmpty() ? QString() : fileName + QStringLiteral(".autosave");
}

} // namespace


MainWindow::MainWindow(QWidget* parent, bool deferInitialWorkspace)
    : QMainWindow(parent)
{
    QSettings settings;
    m_recentDirectory = settings.value(QStringLiteral("recentDirectory")).toString();
    m_textureRoot = settings.value(QStringLiteral("textureRoot")).toString();
    if (m_textureRoot.isEmpty()) {
        const QStringList mods = settings.value(QStringLiteral("TextureSources/modFolders")).toStringList();
        m_textureRoot = mods.value(0, settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString());
    }
    m_advancedInterface = settings.value(QStringLiteral("Interface/advanced"), false).toBool();
    setAcceptDrops(true);
    m_undoStack = new QUndoStack(this);
    m_textureWatcher = new QFileSystemWatcher(this);
    m_textureReloadTimer = new QTimer(this);
    // Exporters write several times per save and often replace-by-rename, so
    // reloads are debounced and paths are re-armed after every change.
    m_textureReloadTimer->setSingleShot(true);
    m_textureReloadTimer->setInterval(400);
    connect(m_textureWatcher, &QFileSystemWatcher::fileChanged, this, &MainWindow::handleWatchedTextureChanged);
    m_autosaveTimer = new QTimer(this);
    connect(m_autosaveTimer, &QTimer::timeout, this, &MainWindow::performAutosave);
    applyAutosaveSettings();
    connect(m_textureReloadTimer, &QTimer::timeout, this, [this] {
        const QSet<QString> changed = m_pendingTextureReloads;
        m_pendingTextureReloads.clear();
        int stillPresent = 0;
        for (const QString& path : changed)
            if (QFileInfo::exists(path)) ++stillPresent;
        rebuildWorkspace(m_currentPage);
        statusBar()->showMessage(tr("Reloaded %1 changed texture(s) from disk").arg(stillPresent > 0 ? stillPresent : changed.size()), 4000);
    });
    buildWindow();
    buildMenus();
    startLiveIpcServer();
    if (!deferInitialWorkspace) rebuildWorkspace();
    updateWindowTitle();
    statusBar()->showMessage(tr("Ready"));
    connect(m_undoStack, &QUndoStack::cleanChanged, this, [this](bool clean) {
        m_document.setModified(!clean);
        updateWindowTitle();
    });
}

void MainWindow::startLiveIpcServer()
{
    if (m_ipcServer) return;
    const QString pipeName = QStringLiteral("PBRM_Editor_Live_IPC");
    QLocalServer::removeServer(pipeName);
    m_ipcServer = new QLocalServer(this);
    if (!m_ipcServer->listen(pipeName))
        return;
    connect(m_ipcServer, &QLocalServer::newConnection, this, [this] {
        while (QLocalSocket* sock = m_ipcServer->nextPendingConnection()) {
            auto* buf = new QByteArray();
            connect(sock, &QLocalSocket::readyRead, this, [this, sock, buf] {
                buf->append(sock->readAll());
                int nl = buf->indexOf('\n');
                while (nl >= 0) {
                    const QByteArray line = buf->left(nl).trimmed();
                    buf->remove(0, nl + 1);
                    nl = buf->indexOf('\n');
                    if (line.isEmpty()) continue;
                    QJsonParseError err{};
                    const QJsonDocument reqDoc = QJsonDocument::fromJson(line, &err);
                    QJsonObject resp;
                    if (err.error != QJsonParseError::NoError || !reqDoc.isObject()) {
                        resp = QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Invalid JSON request")}};
                    } else {
                        const QJsonObject req = reqDoc.object();
                        resp = handleLiveIpcCommand(req.value(QStringLiteral("cmd")).toString(),
                                                    req.value(QStringLiteral("args")).toObject());
                    }
                    QByteArray out = QJsonDocument(resp).toJson(QJsonDocument::Compact);
                    out.append('\n');
                    sock->write(out);
                    sock->flush();
                }
            });
            connect(sock, &QLocalSocket::disconnected, sock, [sock, buf] {
                delete buf;
                sock->deleteLater();
            });
        }
    });
}

QJsonObject MainWindow::handleLiveIpcCommand(const QString& cmd, const QJsonObject& args)
{
    if (cmd == QLatin1String("state")) {
        QJsonArray tabs;
        for (int i = 0; i < m_tabs.size(); ++i) {
            const auto& t = m_tabs[i];
            tabs.append(QJsonObject{
                {QStringLiteral("index"), i},
                {QStringLiteral("file"), t.document.fileName()},
                {QStringLiteral("modified"), t.document.modified()},
                {QStringLiteral("currentPage"), t.currentPage}
            });
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("windowTitle"), windowTitle()},
            {QStringLiteral("activeTab"), m_activeTab},
            {QStringLiteral("activeFile"), m_document.fileName()},
            {QStringLiteral("modified"), m_document.modified()},
            {QStringLiteral("readOnly"), isCompiledReadOnly()},
            {QStringLiteral("currentPage"), m_currentPage},
            {QStringLiteral("workspaceFolder"), m_browserRoot},
            {QStringLiteral("textureRoot"), m_textureRoot},
            {QStringLiteral("previewReady"), m_preview && m_preview->canvas() ? m_preview->canvas()->rendererReady() : false},
            {QStringLiteral("tabs"), tabs}
        };
    }
    if (cmd == QLatin1String("open_file")) {
        const QString path = args.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Missing 'path'")}};
        const bool opened = openFile(path);
        return QJsonObject{{QStringLiteral("ok"), opened}, {QStringLiteral("activeFile"), m_document.fileName()}};
    }
    if (cmd == QLatin1String("new_tab")) {
        newDocument();
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("activeTab"), m_activeTab}};
    }
    if (cmd == QLatin1String("switch_tab")) {
        const int idx = args.value(QStringLiteral("index")).toInt(-1);
        if (idx < 0 || idx >= m_tabs.size())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Tab index out of range")}};
        switchToTab(idx);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("activeTab"), m_activeTab}, {QStringLiteral("activeFile"), m_document.fileName()}};
    }
    if (cmd == QLatin1String("close_tab")) {
        const int idx = args.contains(QStringLiteral("index")) ? args.value(QStringLiteral("index")).toInt(m_activeTab) : m_activeTab;
        if (idx < 0 || idx >= m_tabs.size())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Tab index out of range")}};
        closeTab(idx);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("activeTab"), m_activeTab}};
    }
    if (cmd == QLatin1String("save")) {
        const bool saved = saveDocument();
        return QJsonObject{{QStringLiteral("ok"), saved}, {QStringLiteral("activeFile"), m_document.fileName()}};
    }
    if (cmd == QLatin1String("set_workspace")) {
        const QString path = args.value(QStringLiteral("path")).toString().trimmed();
        if (path.isEmpty() || !QDir(path).exists())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Directory does not exist")}};
        m_browserRoot = QDir::fromNativeSeparators(path);
        QSettings().setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        rebuildMaterialBrowser();
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("workspaceFolder"), m_browserRoot}};
    }
    if (cmd == QLatin1String("switch_page")) {
        const QString page = args.value(QStringLiteral("page")).toString().trimmed();
        if (page.isEmpty())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Missing 'page'")}};
        showPage(page);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("currentPage"), m_currentPage}};
    }
    if (cmd == QLatin1String("compile")) {
        if (isCompiledReadOnly())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Active tab is a read-only compiled .pbrm")}};
        QTimer::singleShot(0, this, &MainWindow::quickRecompile);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("triggered"), QStringLiteral("quickRecompile")}};
    }
    if (cmd == QLatin1String("compile_as")) {
        QTimer::singleShot(0, this, &MainWindow::showCompileDialog);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("triggered"), QStringLiteral("showCompileDialog")}};
    }
    if (cmd == QLatin1String("decompile")) {
        QTimer::singleShot(0, this, &MainWindow::decompileToSourceDialog);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("triggered"), QStringLiteral("decompileToSourceDialog")}};
    }
    if (cmd == QLatin1String("set_slot_value")) {
        const QString uvSet = args.value(QStringLiteral("uvSet")).toString(QStringLiteral("UV0"));
        const QString slotKey = args.value(QStringLiteral("slot")).toString().trimmed();
        if (slotKey.isEmpty())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Missing 'slot'")}};
        Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
        if (args.contains(QStringLiteral("enabled"))) st.enabled = args.value(QStringLiteral("enabled")).toBool();
        if (args.contains(QStringLiteral("path"))) st.path = args.value(QStringLiteral("path")).toString();
        if (args.value(QStringLiteral("values")).isObject()) {
            const QJsonObject vals = args.value(QStringLiteral("values")).toObject();
            for (auto it = vals.constBegin(); it != vals.constEnd(); ++it) {
                if (it.value().isNull()) st.values.remove(it.key());
                else st.values.insert(it.key(), it.value());
            }
        }
        m_document.setTextureSlot(uvSet, slotKey, st);
        m_document.setModified(true);
        rebuildWorkspace(m_currentPage);
        updateWindowTitle();
        return QJsonObject{{QStringLiteral("ok"), true}};
    }
    if (cmd == QLatin1String("set_setting")) {
        const QString group = args.value(QStringLiteral("group")).toString().trimmed();
        const QString key = args.value(QStringLiteral("key")).toString().trimmed();
        if (group.isEmpty() || key.isEmpty())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Missing 'group' or 'key'")}};
        m_document.setSetting(group, key, args.value(QStringLiteral("value")));
        m_document.setModified(true);
        rebuildWorkspace(m_currentPage);
        updateWindowTitle();
        return QJsonObject{{QStringLiteral("ok"), true}};
    }
    if (cmd == QLatin1String("set_preview")) {
        if (!m_preview || !m_preview->canvas())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Preview widget not ready")}};
        PbrPreviewGL* gl = m_preview->canvas();
        if (args.contains(QStringLiteral("shape"))) {
            const QString s = args.value(QStringLiteral("shape")).toString().toLower();
            if (s == QLatin1String("plane")) gl->setShape(PbrPreviewGL::Shape::Plane);
            else if (s == QLatin1String("cube")) gl->setShape(PbrPreviewGL::Shape::Cube);
            else if (s == QLatin1String("sphere")) gl->setShape(PbrPreviewGL::Shape::Sphere);
        }
        if (args.contains(QStringLiteral("env")))
            gl->setEnvironmentCubemap(args.value(QStringLiteral("env")).toString(), m_textureRoot);
        if (args.contains(QStringLiteral("fov")))
            gl->setFov(float(args.value(QStringLiteral("fov")).toDouble(45.0)));
        if (args.contains(QStringLiteral("uvTiling")))
            gl->setUvTiling(float(args.value(QStringLiteral("uvTiling")).toDouble(1.0)));
        if (args.contains(QStringLiteral("backgroundBlur")))
            gl->setBackgroundBlur(float(args.value(QStringLiteral("backgroundBlur")).toDouble(0.0)));
        if (args.contains(QStringLiteral("wireframe")))
            gl->setWireframeOverlay(args.value(QStringLiteral("wireframe")).toBool());
        if (args.contains(QStringLiteral("ground")))
            gl->setGroundEnabled(args.value(QStringLiteral("ground")).toBool());
        if (args.contains(QStringLiteral("grid")))
            gl->setGridEnabled(args.value(QStringLiteral("grid")).toBool());
        if (args.contains(QStringLiteral("pathTraced")))
            gl->setPathTraced(args.value(QStringLiteral("pathTraced")).toBool());
        if (args.value(QStringLiteral("resetCamera")).toBool(false))
            gl->resetView();
        if (args.value(QStringLiteral("frameObject")).toBool(false))
            gl->frameObject();
        gl->update();
        return QJsonObject{{QStringLiteral("ok"), true}};
    }
    if (cmd == QLatin1String("inspect_texture")) {
        if (!m_preview)
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Preview widget not ready")}};
        const QString title = args.value(QStringLiteral("title")).toString(QStringLiteral("Texture"));
        const QString path = args.value(QStringLiteral("path")).toString();
        m_preview->inspectTexture(title, path, {QStringLiteral("RGB"), QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("A")}, QColor(0x52, 0x80, 0xb8));
        return QJsonObject{{QStringLiteral("ok"), true}};
    }
    if (cmd == QLatin1String("return_to_3d")) {
        if (m_preview) m_preview->showFullMaterial();
        return QJsonObject{{QStringLiteral("ok"), true}};
    }
    if (cmd == QLatin1String("open_dialog")) {
        const QString d = args.value(QStringLiteral("dialog")).toString().toLower();
        if (d == QLatin1String("texture_sources")) QTimer::singleShot(0, this, &MainWindow::showTextureSourceSettings);
        else if (d == QLatin1String("editor_settings")) QTimer::singleShot(0, this, &MainWindow::showEditorSettings);
        else if (d == QLatin1String("compile_as")) QTimer::singleShot(0, this, &MainWindow::showCompileDialog);
        else if (d == QLatin1String("about")) {
            QTimer::singleShot(0, this, [this] {
                QMessageBox::about(this, tr("About PBRM Editor"),
                    tr("PBRM Editor\n\nAn editor for .pbrm materials, used by Fusion Shaders.\nIndependent C++20/Qt 6 implementation.\n\nDeveloped by Bungo"));
            });
        } else {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Unknown dialog: %1").arg(d)}};
        }
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("opened"), d}};
    }
    if (cmd == QLatin1String("screenshot")) {
        const QString outPng = args.value(QStringLiteral("outPng")).toString().trimmed();
        if (outPng.isEmpty())
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Missing 'outPng'")}};
        const bool viewportOnly = args.value(QStringLiteral("viewportOnly")).toBool(false);
        QWidget* target = (viewportOnly && m_preview && m_preview->canvas()) ? static_cast<QWidget*>(m_preview->canvas()) : static_cast<QWidget*>(this);
        QDir().mkpath(QFileInfo(outPng).absolutePath());
        const QPixmap pm = target->grab();
        const bool ok = pm.save(outPng, "PNG");
        return QJsonObject{
            {QStringLiteral("ok"), ok},
            {QStringLiteral("path"), QDir::toNativeSeparators(outPng)},
            {QStringLiteral("width"), pm.width()},
            {QStringLiteral("height"), pm.height()}
        };
    }
    if (cmd == QLatin1String("close_editor")) {
        QTimer::singleShot(50, this, &QWidget::close);
        return QJsonObject{{QStringLiteral("ok"), true}, {QStringLiteral("closing"), true}};
    }
    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Unknown live IPC command: %1").arg(cmd)}};
}

void MainWindow::buildTitleBar()
{
    m_titleBar = new QWidget(this);
    m_titleBar->setObjectName(QStringLiteral("CustomTitleBar"));
    m_titleBar->setFixedHeight(32);

    auto* row = new QHBoxLayout(m_titleBar);
    row->setContentsMargins(8, 0, 0, 0);
    row->setSpacing(6);

    auto* iconLabel = new QLabel(m_titleBar);
    iconLabel->setFixedSize(16, 16);
    iconLabel->setScaledContents(true);
    iconLabel->setPixmap(QPixmap(QStringLiteral(":/app-icon.png")).scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    row->addWidget(iconLabel, 0, Qt::AlignVCenter);

    m_menuBar = new QMenuBar(m_titleBar);
    m_menuBar->setObjectName(QStringLiteral("TitleMenuBar"));
    m_menuBar->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    row->addWidget(m_menuBar, 0, Qt::AlignVCenter);

    row->addStretch(1);

    m_titleLabel = new QLabel(m_titleBar);
    m_titleLabel->setObjectName(QStringLiteral("TitleBarText"));
    m_titleLabel->setAlignment(Qt::AlignCenter);
    row->addWidget(m_titleLabel, 0, Qt::AlignVCenter);

    row->addStretch(1);

    auto makeBtn = [this](const QString& objName, const QString& tip) {
        auto* btn = new QToolButton(m_titleBar);
        btn->setObjectName(objName);
        btn->setFixedSize(44, 32);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setToolTip(tip);
        return btn;
    };

    m_minButton = makeBtn(QStringLiteral("TitleBarButton"), tr("Minimize"));
    m_maxButton = makeBtn(QStringLiteral("TitleBarButton"), tr("Maximize"));
    m_closeButton = makeBtn(QStringLiteral("TitleBarCloseButton"), tr("Close"));

    connect(m_minButton, &QToolButton::clicked, this, &QWidget::showMinimized);
    connect(m_maxButton, &QToolButton::clicked, this, [this] {
        if (isMaximized()) showNormal();
        else showMaximized();
    });
    connect(m_closeButton, &QToolButton::clicked, this, &QWidget::close);

    auto* controls = new QWidget(m_titleBar);
    auto* ctrlRow = new QHBoxLayout(controls);
    ctrlRow->setContentsMargins(0, 0, 0, 0);
    ctrlRow->setSpacing(0);
    ctrlRow->addWidget(m_minButton);
    ctrlRow->addWidget(m_maxButton);
    ctrlRow->addWidget(m_closeButton);
    row->addWidget(controls, 0, Qt::AlignVCenter);

    updateTitleBarIcons();
    setMenuWidget(m_titleBar);
}

void MainWindow::updateTitleBarIcons()
{
    auto paintIcon = [](const std::function<void(QPainter&)>& fn) {
        QPixmap pm(24, 24);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        fn(p);
        return QIcon(pm);
    };
    const QColor fg(0xd4, 0xd8, 0xe0);

    if (m_minButton) {
        m_minButton->setIcon(paintIcon([fg](QPainter& p) {
            p.setPen(QPen(fg, 1.1));
            p.drawLine(QPointF(1.5, 6.0), QPointF(10.5, 6.0));
        }));
        m_minButton->setIconSize(QSize(12, 12));
    }
    if (m_maxButton) {
        const bool maxed = isMaximized();
        m_maxButton->setToolTip(maxed ? tr("Restore") : tr("Maximize"));
        m_maxButton->setIcon(paintIcon([fg, maxed](QPainter& p) {
            p.setPen(QPen(fg, 1.1));
            p.setBrush(Qt::NoBrush);
            if (maxed) {
                p.drawRect(QRectF(3.5, 1.5, 7.0, 7.0));
                p.setBrush(QColor(0x14, 0x15, 0x17));
                p.drawRect(QRectF(1.5, 3.5, 7.0, 7.0));
            } else {
                p.drawRect(QRectF(1.5, 1.5, 9.0, 9.0));
            }
        }));
        m_maxButton->setIconSize(QSize(12, 12));
    }
    if (m_closeButton) {
        m_closeButton->setIcon(paintIcon([fg](QPainter& p) {
            p.setPen(QPen(fg, 1.2, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(2.0, 2.0), QPointF(10.0, 10.0));
            p.drawLine(QPointF(10.0, 2.0), QPointF(2.0, 10.0));
        }));
        m_closeButton->setIconSize(QSize(12, 12));
    }
}

void MainWindow::changeEvent(QEvent* event)
{
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::WindowStateChange)
        updateTitleBarIcons();
}

void MainWindow::showEvent(QShowEvent* event)
{
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    if (!m_winFrameInitialized) {
        m_winFrameInitialized = true;
        HWND hwnd = reinterpret_cast<HWND>(winId());
        if (hwnd) {
            struct DwmMargins { int left, right, top, bottom; };
            using DwmExtendFn = long(__stdcall*)(void*, const DwmMargins*);
            static auto dwmExtend = reinterpret_cast<DwmExtendFn>(
                QLibrary::resolve(QStringLiteral("dwmapi"), "DwmExtendFrameIntoClientArea"));
            if (dwmExtend) {
                const DwmMargins m{0, 0, 0, 1};
                dwmExtend(hwnd, &m);
            }
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
#endif
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result)
{
#ifdef Q_OS_WIN
    if (eventType == "windows_generic_MSG" && message) {
        auto* msg = static_cast<MSG*>(message);
        if (msg->message == WM_NCCALCSIZE && msg->wParam == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
            if (IsZoomed(msg->hwnd)) {
                HMONITOR mon = MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                if (GetMonitorInfoW(mon, &mi))
                    params->rgrc[0] = mi.rcWork;
            }
            *result = 0;
            return true;
        }
        if (msg->message == WM_NCHITTEST) {
            const int x = GET_X_LPARAM(msg->lParam);
            const int y = GET_Y_LPARAM(msg->lParam);
            RECT wr{};
            GetWindowRect(msg->hwnd, &wr);
            if (!IsZoomed(msg->hwnd)) {
                const int b = qMax(5, int(6.0 * devicePixelRatioF()));
                const bool left = x >= wr.left && x < wr.left + b;
                const bool right = x <= wr.right && x > wr.right - b;
                const bool top = y >= wr.top && y < wr.top + b;
                const bool bottom = y <= wr.bottom && y > wr.bottom - b;
                if (top && left) { *result = HTTOPLEFT; return true; }
                if (top && right) { *result = HTTOPRIGHT; return true; }
                if (bottom && left) { *result = HTBOTTOMLEFT; return true; }
                if (bottom && right) { *result = HTBOTTOMRIGHT; return true; }
                if (left) { *result = HTLEFT; return true; }
                if (right) { *result = HTRIGHT; return true; }
                if (top) { *result = HTTOP; return true; }
                if (bottom) { *result = HTBOTTOM; return true; }
            }
            if (m_titleBar) {
                const QPoint local = m_titleBar->mapFromGlobal(QCursor::pos());
                if (m_titleBar->rect().contains(local)) {
                    const bool onMin = m_minButton && m_minButton->geometry().contains(m_minButton->parentWidget()->mapFrom(m_titleBar, local));
                    const bool onMax = m_maxButton && m_maxButton->geometry().contains(m_maxButton->parentWidget()->mapFrom(m_titleBar, local));
                    const bool onClose = m_closeButton && m_closeButton->geometry().contains(m_closeButton->parentWidget()->mapFrom(m_titleBar, local));
                    bool onMenu = false;
                    if (m_menuBar) {
                        const QPoint mp = m_menuBar->mapFrom(m_titleBar, local);
                        onMenu = m_menuBar->rect().contains(mp) && m_menuBar->actionAt(mp) != nullptr;
                    }
                    if (!onMin && !onMax && !onClose && !onMenu) {
                        *result = HTCAPTION;
                        return true;
                    }
                }
            }
        }
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::buildWindow()
{
    resize(1500, 900);
    setMinimumSize(1050, 650);
    buildTitleBar();

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("MainCanvas"));
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(3, 3, 3, 3);
    root->setSpacing(3);

    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(3);

    auto* topBar = new QFrame(central);
    topBar->setObjectName(QStringLiteral("TopBar"));
    auto* top = new QHBoxLayout(topBar);
    top->setContentsMargins(6, 6, 6, 6);
    // Workspace switcher: the Material Editor edits one .pbrm; the Material
    // Converter runs the FO4/FO76 batch pipeline (docs/FO4-Conversion.md).
    // The converter row is added by setConverterAvailable() only while the
    // experimental option is on, so a gated-off converter has no entry here.
    m_workspaceModeCombo = new QComboBox(topBar);
    m_workspaceModeCombo->setObjectName(QStringLiteral("WorkspaceModeCombo"));
    m_workspaceModeCombo->addItem(tr("Material Editor"));
    m_workspaceModeCombo->setItemData(0, tr("Edit the open .pbrm material."), Qt::ToolTipRole);
    m_workspaceModeCombo->setToolTip(tr("Switch between authoring a material and the batch converter."));
    connect(m_workspaceModeCombo, &QComboBox::currentIndexChanged, this, [this](int index) {
        setWorkspaceMode(index == 1);
    });
    top->addWidget(m_workspaceModeCombo);
    auto* modeSeparator = new QFrame(topBar);
    modeSeparator->setFrameShape(QFrame::VLine);
    modeSeparator->setFrameShadow(QFrame::Sunken);
    top->addWidget(modeSeparator);
    m_workspaceModeSeparator = modeSeparator;

    class MultiSelectTabBar final : public QTabBar {
    public:
        using QTabBar::QTabBar;
        QList<int> selectedIndices() const {
            QSet<int> all = m_selected;
            if (currentIndex() >= 0 && currentIndex() < count())
                all.insert(currentIndex());
            QList<int> list(all.cbegin(), all.cend());
            std::sort(list.begin(), list.end());
            return list;
        }
        bool isTabMultiSelected(int index) const {
            return m_selected.contains(index) || index == currentIndex();
        }
        void clearSecondarySelection() {
            m_selected.clear();
            syncTabColors();
            update();
        }
        void syncTabColors() {
            for (int i = 0; i < count(); ++i) {
                if (i == currentIndex())
                    setTabTextColor(i, QColor(0xff, 0xaa, 0x40));
                else if (m_selected.contains(i))
                    setTabTextColor(i, QColor(0xe0, 0x6c, 0x44));
                else
                    setTabTextColor(i, QColor());
            }
        }
    protected:
        void tabInserted(int index) override {
            QTabBar::tabInserted(index);
            m_selected.clear();
            syncTabColors();
        }
        void tabRemoved(int index) override {
            QTabBar::tabRemoved(index);
            m_selected.clear();
            syncTabColors();
        }
        void mousePressEvent(QMouseEvent* e) override {
            if (e->button() == Qt::LeftButton) {
                const int idx = tabAt(e->position().toPoint());
                if (idx >= 0) {
                    if (e->modifiers() & Qt::ControlModifier) {
                        if (currentIndex() >= 0) m_selected.insert(currentIndex());
                        if (m_selected.contains(idx) && idx != currentIndex())
                            m_selected.remove(idx);
                        else
                            m_selected.insert(idx);
                        syncTabColors();
                        update();
                        e->accept();
                        return;
                    }
                    if (e->modifiers() & Qt::ShiftModifier && currentIndex() >= 0) {
                        m_selected.clear();
                        const int lo = std::min(currentIndex(), idx);
                        const int hi = std::max(currentIndex(), idx);
                        for (int i = lo; i <= hi; ++i) m_selected.insert(i);
                        syncTabColors();
                        update();
                        e->accept();
                        return;
                    }
                    m_selected.clear();
                    m_selected.insert(idx);
                }
            }
            QTabBar::mousePressEvent(e);
            syncTabColors();
        }
        void paintEvent(QPaintEvent* e) override {
            QTabBar::paintEvent(e);
            QPainter p(this);
            p.setRenderHint(QPainter::Antialiasing, true);
            for (int i : m_selected) {
                if (i == currentIndex() || i < 0 || i >= count()) continue;
                const QRectF r = QRectF(tabRect(i)).adjusted(0.5, 0.5, -0.5, -0.5);
                p.setPen(QPen(QColor(0x4f, 0x79, 0xa6), 1.0));
                p.setBrush(QColor(0x2d, 0x48, 0x66, 55));
                p.drawRoundedRect(r, 4.0, 4.0);
            }
        }
    private:
        QSet<int> m_selected;
    };

    auto* multiTabBar = new MultiSelectTabBar(topBar);
    m_documentTabs = multiTabBar;
    m_documentTabs->setObjectName(QStringLiteral("DocumentTabs"));
    m_documentTabs->setTabsClosable(false);
    m_documentTabs->setMovable(true);
    m_documentTabs->setExpanding(false);
    m_documentTabs->setElideMode(Qt::ElideRight);
    m_documentTabs->setUsesScrollButtons(true);
    m_documentTabs->setDrawBase(false);
    m_documentTabs->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    top->addWidget(m_documentTabs, 0);

    constexpr int kTopActionHeight = 26;
    m_newTabButton = new QToolButton(topBar);
    m_newTabButton->setObjectName(QStringLiteral("NewTabButton"));
    m_newTabButton->setFixedSize(kTopActionHeight, kTopActionHeight);
    {
        QPixmap plusPm(28, 28);
        plusPm.setDevicePixelRatio(2.0);
        plusPm.fill(Qt::transparent);
        QPainter pp(&plusPm);
        pp.setRenderHint(QPainter::Antialiasing, true);
        pp.setPen(QPen(QColor(0xd8, 0xdc, 0xe4), 1.7, Qt::SolidLine, Qt::RoundCap));
        pp.drawLine(QPointF(7.0, 2.5), QPointF(7.0, 11.5));
        pp.drawLine(QPointF(2.5, 7.0), QPointF(11.5, 7.0));
        m_newTabButton->setIcon(QIcon(plusPm));
        m_newTabButton->setIconSize(QSize(14, 14));
    }
    m_newTabButton->setToolTip(tr("New OpenPBR material tab (Ctrl+N) — right-click for templates"));
    m_newTabButton->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_newTabButton, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (m_templateMenu)
            m_templateMenu->exec(m_newTabButton->mapToGlobal(pos));
    });
    top->addWidget(m_newTabButton, 0, Qt::AlignVCenter);
    top->addStretch(1);
    topRow->addWidget(topBar, 1);

    auto* actionsSegment = new QFrame(central);
    actionsSegment->setObjectName(QStringLiteral("TopBar"));
    auto* actionsRow = new QHBoxLayout(actionsSegment);
    actionsRow->setContentsMargins(6, 6, 6, 6);
    actionsRow->setSpacing(6);

    m_compileButton = new QPushButton(actionsSegment);
    m_compileButton->setObjectName(QStringLiteral("CompileButton"));
    m_compileButton->setFixedHeight(kTopActionHeight);
    m_compileButton->setText(tr("Compile"));
    m_compileButton->setToolTip(tr("Quick compile using saved target & packing defaults (Ctrl+B)."));
    connect(m_compileButton, &QPushButton::clicked, this, [this] {
        if (isCompiledReadOnly()) decompileToSourceDialog();
        else quickRecompile();
    });
    actionsRow->addWidget(m_compileButton);

    m_compileDropButton = new QPushButton(actionsSegment);
    m_compileDropButton->setObjectName(QStringLiteral("CompileAsButton"));
    m_compileDropButton->setFixedHeight(kTopActionHeight);
    m_compileDropButton->setText(tr("Compile As…"));
    m_compileDropButton->setToolTip(tr("Choose output folder & packing options before compiling (Ctrl+Shift+B)."));
    connect(m_compileDropButton, &QPushButton::clicked, this, &MainWindow::showCompileDialog);
    actionsRow->addWidget(m_compileDropButton);
    topRow->addWidget(actionsSegment, 0);
    root->addLayout(topRow);

    m_splitter = new QSplitter(Qt::Horizontal, central);
    m_splitter->setHandleWidth(3);

    // Left pane: .pbrm / .pbrmsrc folder-tree Material Browser (collapsible via splitter)
    auto* browserPanel = new QFrame(m_splitter);
    browserPanel->setObjectName(QStringLiteral("SidePanel"));
    auto* browserLayout = new QVBoxLayout(browserPanel);
    browserLayout->setContentsMargins(6, 6, 6, 6);
    browserLayout->setSpacing(6);
    auto* browserHead = new QHBoxLayout();
    browserHead->setContentsMargins(0, 0, 0, 0);
    browserHead->setSpacing(6);
    auto* browserTitle = new QLabel(tr("Workspace"), browserPanel);
    browserTitle->setObjectName(QStringLiteral("SectionTitle"));
    browserTitle->setToolTip(tr("Workspace containing your source mod folders (.pbrmsrc + lossless textures), kept outside your active mod folder."));
    auto* browserFolderBtn = new QToolButton(browserPanel);
    browserFolderBtn->setText(tr("Folder…"));
    browserFolderBtn->setToolTip(tr("Select your workspace folder containing your source mod folders (.pbrmsrc + textures).\nKeep this outside your active mod folder, then use Compile to build into your active mod folder."));
    browserHead->addWidget(browserTitle, 1);
    browserHead->addWidget(browserFolderBtn);
    browserLayout->addLayout(browserHead);

    m_browserRootLabel = new QLabel(browserPanel);
    m_browserRootLabel->setObjectName(QStringLiteral("Muted"));
    m_browserRootLabel->setWordWrap(false);
    browserLayout->addWidget(m_browserRootLabel);

    m_browserFilter = new QLineEdit(browserPanel);
    m_browserFilter->setPlaceholderText(tr("Filter .pbrm / .pbrmsrc…"));
    m_browserFilter->setClearButtonEnabled(true);
    browserLayout->addWidget(m_browserFilter);

    class MaterialBrowserTree final : public QTreeWidget {
    public:
        using QTreeWidget::QTreeWidget;
        std::function<void(const QString&)> onFolderDropped;
        std::function<bool()> hasRootSelected;
    protected:
        void paintEvent(QPaintEvent* e) override {
            QTreeWidget::paintEvent(e);
            if (topLevelItemCount() == 0 && (!hasRootSelected || !hasRootSelected())) {
                QPainter p(viewport());
                p.setPen(QColor(0x8c, 0x93, 0x9f));
                const QRect r = viewport()->rect().adjusted(16, 20, -16, -20);
                p.drawText(r, Qt::AlignCenter | Qt::TextWordWrap,
                    tr("Select your workspace folder\n\n"
                       "Keep your source mod folders (.pbrmsrc + textures) in a workspace folder outside your active mod folder, then use Compile to build into your active mod folder.\n\n"
                       "Click Folder… above or drop a folder here."));
            }
        }
        void dragEnterEvent(QDragEnterEvent* e) override {
            if (e->source() != this && e->mimeData()->hasUrls()) {
                for (const QUrl& u : e->mimeData()->urls()) {
                    if (u.isLocalFile() && QFileInfo(u.toLocalFile()).isDir()) {
                        e->acceptProposedAction();
                        return;
                    }
                }
            }
            QTreeWidget::dragEnterEvent(e);
        }
        void dragMoveEvent(QDragMoveEvent* e) override {
            if (e->source() != this && e->mimeData()->hasUrls()) {
                for (const QUrl& u : e->mimeData()->urls()) {
                    if (u.isLocalFile() && QFileInfo(u.toLocalFile()).isDir()) {
                        e->acceptProposedAction();
                        return;
                    }
                }
            }
            QTreeWidget::dragMoveEvent(e);
        }
        void dropEvent(QDropEvent* e) override {
            if (e->source() != this && e->mimeData()->hasUrls()) {
                for (const QUrl& u : e->mimeData()->urls()) {
                    if (u.isLocalFile() && QFileInfo(u.toLocalFile()).isDir()) {
                        if (onFolderDropped) onFolderDropped(QDir::fromNativeSeparators(u.toLocalFile()));
                        e->acceptProposedAction();
                        return;
                    }
                }
            }
            QTreeWidget::dropEvent(e);
        }
        QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
            QList<QUrl> urls;
            for (const QTreeWidgetItem* it : items) {
                const QString p = it ? it->data(0, Qt::UserRole).toString() : QString();
                if (!p.isEmpty() && QFileInfo(p).isFile())
                    urls.append(QUrl::fromLocalFile(p));
            }
            if (urls.isEmpty()) return nullptr;
            auto* md = new QMimeData();
            md->setUrls(urls);
            return md;
        }
    };
    class BlenderSelectionDelegate final : public QStyledItemDelegate {
    public:
        explicit BlenderSelectionDelegate(QTreeWidget* tree) : QStyledItemDelegate(tree), m_tree(tree) {}
        QWidget* createEditor(QWidget* parent, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            QWidget* ed = QStyledItemDelegate::createEditor(parent, option, index);
            if (auto* le = qobject_cast<QLineEdit*>(ed)) {
                le->setStyleSheet(QStringLiteral(
                    "QLineEdit { background: #1e2024; color: #ffaa40; border: 1px solid #4f79a6; border-radius: 3px; padding: 0px 3px; min-height: 0px; }"));
            }
            return ed;
        }
        void setEditorData(QWidget* editor, const QModelIndex& index) const override {
            QStyledItemDelegate::setEditorData(editor, index);
            if (auto* le = qobject_cast<QLineEdit*>(editor)) {
                const QString text = index.data(Qt::DisplayRole).toString();
                le->setText(text);
                const int dot = text.lastIndexOf(QLatin1Char('.'));
                if (dot > 0)
                    QTimer::singleShot(0, le, [le, dot] { le->setSelection(0, dot); });
                else
                    QTimer::singleShot(0, le, [le] { le->selectAll(); });
            }
        }
        void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
            QStyleOptionViewItem opt(option);
            initStyleOption(&opt, index);
            if (opt.state & QStyle::State_Selected) {
                const bool isPrimary = (m_tree && index == m_tree->currentIndex());
                painter->save();
                painter->fillRect(opt.rect, QColor(0x2d, 0x48, 0x66));
                painter->setPen(isPrimary ? QColor(0xff, 0xaa, 0x40) : QColor(0xe0, 0x6c, 0x44));
                painter->setFont(opt.font);
                const QRect textRect = opt.rect.adjusted(4, 0, -4, 0);
                const QString elided = painter->fontMetrics().elidedText(opt.text, Qt::ElideRight, textRect.width());
                painter->drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, elided);
                painter->restore();
                return;
            }
            QStyledItemDelegate::paint(painter, opt, index);
        }
    private:
        QTreeWidget* m_tree = nullptr;
    };

    auto* browserTree = new MaterialBrowserTree(browserPanel);
    browserTree->setAcceptDrops(true);
    browserTree->onFolderDropped = [this](const QString& dir) {
        m_browserRoot = dir;
        QSettings().setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        rebuildMaterialBrowser();
    };
    m_materialBrowser = browserTree;
    m_materialBrowser->setHeaderHidden(true);
    m_materialBrowser->setUniformRowHeights(true);
    m_materialBrowser->setIndentation(14);
    m_materialBrowser->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_materialBrowser->setDragEnabled(true);
    m_materialBrowser->setDragDropMode(QAbstractItemView::DragDrop);
    m_materialBrowser->setEditTriggers(QAbstractItemView::NoEditTriggers);
    auto* browserDelegate = new BlenderSelectionDelegate(m_materialBrowser);
    m_materialBrowser->setItemDelegate(browserDelegate);
    m_materialBrowser->setStyleSheet(QStringLiteral("QTreeWidget::item:selected { background: #2d4866; }"));
    m_materialBrowser->setContextMenuPolicy(Qt::CustomContextMenu);
    browserLayout->addWidget(m_materialBrowser, 1);

    const QString savedBrowserRoot = QSettings().value(QStringLiteral("Browser/rootFolder")).toString();
    if (!savedBrowserRoot.isEmpty() && QDir(savedBrowserRoot).exists()) {
        m_browserRoot = savedBrowserRoot;
    } else if (!m_recentDirectory.isEmpty() && QDir(m_recentDirectory).exists()) {
        m_browserRoot = m_recentDirectory;
    }
    browserTree->hasRootSelected = [this] {
        return !m_browserRoot.isEmpty() && QDir(m_browserRoot).exists();
    };
    connect(browserFolderBtn, &QToolButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Select Workspace Folder (Source Mod Folders)"), m_browserRoot);
        if (dir.isEmpty()) return;
        m_browserRoot = QDir::fromNativeSeparators(dir);
        QSettings().setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        rebuildMaterialBrowser();
    });
    m_browserWatcher = new QFileSystemWatcher(this);
    m_browserReloadTimer = new QTimer(this);
    m_browserReloadTimer->setSingleShot(true);
    m_browserReloadTimer->setInterval(250);
    connect(m_browserWatcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        m_browserReloadTimer->start();
    });
    connect(m_browserReloadTimer, &QTimer::timeout, this, &MainWindow::rebuildMaterialBrowser);
    auto* browserRefreshShortcut = new QShortcut(QKeySequence::Refresh, m_materialBrowser);
    browserRefreshShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(browserRefreshShortcut, &QShortcut::activated, this, &MainWindow::rebuildMaterialBrowser);

    const auto renameBrowserItem = [this](QTreeWidgetItem* item) {
        if (!item) return;
        const QString oldPath = item->data(0, Qt::UserRole).toString();
        if (oldPath.isEmpty() || !QFileInfo::exists(oldPath)) return;
        item->setFlags(item->flags() | Qt::ItemIsEditable);
        m_materialBrowser->editItem(item, 0);
    };

    connect(browserDelegate, &QAbstractItemDelegate::commitData, this, [this](QWidget* editor) {
        QTreeWidgetItem* item = m_materialBrowser ? m_materialBrowser->currentItem() : nullptr;
        auto* le = qobject_cast<QLineEdit*>(editor);
        if (!item || !le) return;
        item->setFlags(item->flags() & ~Qt::ItemIsEditable);
        const QString oldPath = item->data(0, Qt::UserRole).toString();
        if (oldPath.isEmpty()) return;
        const QFileInfo fi(oldPath);
        if (!fi.exists()) return;
        const bool isFile = fi.isFile();
        const QString origExt = isFile ? (QLatin1Char('.') + fi.suffix()) : QString();
        QString newName = le->text().trimmed();
        if (newName.isEmpty()) {
            item->setText(0, fi.fileName());
            return;
        }
        if (isFile && !origExt.isEmpty() && !newName.endsWith(origExt, Qt::CaseInsensitive))
            newName += origExt;
        const QString newPath = QDir::fromNativeSeparators(fi.absoluteDir().filePath(newName));
        if (QString::compare(QDir::fromNativeSeparators(oldPath), newPath, Qt::CaseInsensitive) == 0) {
            item->setText(0, fi.fileName());
            return;
        }
        if (QFileInfo::exists(newPath)) {
            item->setText(0, fi.fileName());
            statusBar()->showMessage(tr("Rename failed: \"%1\" already exists.").arg(newName), 4000);
            return;
        }
        const bool renamed = isFile
            ? QFile::rename(oldPath, newPath)
            : fi.absoluteDir().rename(fi.fileName(), newName);
        if (!renamed) {
            item->setText(0, fi.fileName());
            statusBar()->showMessage(tr("Could not rename \"%1\".").arg(fi.fileName()), 4000);
            return;
        }
        item->setText(0, newName);
        item->setData(0, Qt::UserRole, newPath);
        const QString oldNorm = QDir::fromNativeSeparators(oldPath);
        const QString oldPrefix = oldNorm + QLatin1Char('/');
        auto remapPath = [&](QString& p) {
            const QString norm = QDir::fromNativeSeparators(p);
            if (isFile && QString::compare(norm, oldNorm, Qt::CaseInsensitive) == 0) {
                p = newPath;
                return true;
            }
            if (!isFile && norm.startsWith(oldPrefix, Qt::CaseInsensitive)) {
                p = newPath + norm.mid(oldNorm.size());
                return true;
            }
            return false;
        };
        bool updatedAnyTab = false;
        for (int i = 0; i < m_tabs.size(); ++i) {
            QString p = (i == m_activeTab) ? m_document.fileName() : m_tabs[i].document.fileName();
            if (remapPath(p)) {
                if (i == m_activeTab) m_document.setFileName(p);
                m_tabs[i].document.setFileName(p);
                updatedAnyTab = true;
            }
        }
        if (updatedAnyTab) {
            refreshTabBar();
            updateWindowTitle();
        }
        QTimer::singleShot(0, this, &MainWindow::rebuildMaterialBrowser);
        statusBar()->showMessage(tr("Renamed to %1").arg(newName), 4000);
    });
    connect(browserDelegate, &QAbstractItemDelegate::closeEditor, this, [this](QWidget*, QAbstractItemDelegate::EndEditHint) {
        if (QTreeWidgetItem* item = m_materialBrowser ? m_materialBrowser->currentItem() : nullptr)
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
    });

    const auto deleteBrowserItems = [this](const QStringList& paths) {
        if (paths.isEmpty()) return;
        const QString prompt = paths.size() == 1
            ? tr("Move \"%1\" to the Recycle Bin?").arg(QFileInfo(paths.first()).fileName())
            : tr("Move %1 selected items to the Recycle Bin?").arg(paths.size());
        if (QMessageBox::question(this, tr("Delete"), prompt,
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        int removed = 0;
        for (const QString& p : paths) {
            if (QFile::moveToTrash(p)) {
                ++removed;
                const int tabIdx = findOpenTab(p);
                if (tabIdx >= 0) closeTab(tabIdx);
            }
        }
        rebuildMaterialBrowser();
        statusBar()->showMessage(tr("Moved %1 item(s) to Recycle Bin").arg(removed), 4000);
    };

    auto* browserRenameShortcut = new QShortcut(QKeySequence(Qt::Key_F2), m_materialBrowser);
    browserRenameShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(browserRenameShortcut, &QShortcut::activated, this, [this, renameBrowserItem] {
        renameBrowserItem(m_materialBrowser->currentItem());
    });
    auto* browserDeleteShortcut = new QShortcut(QKeySequence::Delete, m_materialBrowser);
    browserDeleteShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(browserDeleteShortcut, &QShortcut::activated, this, [this, deleteBrowserItems] {
        QStringList paths;
        for (QTreeWidgetItem* sel : m_materialBrowser->selectedItems()) {
            const QString p = sel->data(0, Qt::UserRole).toString();
            if (!p.isEmpty()) paths.append(p);
        }
        deleteBrowserItems(paths);
    });

    connect(m_browserFilter, &QLineEdit::textChanged, this, [this] { rebuildMaterialBrowser(); });
    connect(m_materialBrowser, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
        if (!item) return;
        const QString path = item->data(0, Qt::UserRole).toString();
        if (!path.isEmpty() && QFileInfo(path).isFile())
            openFile(path);
    });
    connect(m_materialBrowser, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int) {
        if (!item) return;
        const QString path = item->data(0, Qt::UserRole).toString();
        if (!path.isEmpty() && QFileInfo(path).isFile())
            openFile(path);
    });
    connect(m_materialBrowser, &QWidget::customContextMenuRequested, this, [this, renameBrowserItem, deleteBrowserItems](const QPoint& pos) {
        QTreeWidgetItem* clicked = m_materialBrowser->itemAt(pos);
        if (!clicked) {
            if (m_browserRoot.isEmpty() || !QDir(m_browserRoot).exists()) return;
            QMenu menu(m_materialBrowser);
            menu.addAction(tr("New .pbrmsrc Here…"), this, [this] {
                bool ok = false;
                QString name = QInputDialog::getText(this, tr("New Material"), tr("Material name:"),
                    QLineEdit::Normal, QStringLiteral("NewMaterial"), &ok).trimmed();
                if (!ok || name.isEmpty()) return;
                if (!name.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive))
                    name += QStringLiteral(".pbrmsrc");
                const QString fullPath = QDir(m_browserRoot).filePath(name);
                Pbr::MaterialDocument fresh;
                TexturePacker::SourceCompileTarget tgt;
                tgt.baseName = QFileInfo(fullPath).completeBaseName();
                QString err;
                if (!TexturePacker::saveSourceFile(fullPath, fresh, tgt, &err)) {
                    QMessageBox::critical(this, tr("Unable to create material"), err);
                    return;
                }
                rebuildMaterialBrowser();
                openFile(fullPath);
            });
            menu.addAction(tr("New Folder…"), this, [this] {
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"),
                    QLineEdit::Normal, QStringLiteral("NewFolder"), &ok).trimmed();
                if (!ok || name.isEmpty()) return;
                if (!QDir(m_browserRoot).mkdir(name)) {
                    QMessageBox::warning(this, tr("Create Folder Failed"), tr("Could not create folder \"%1\".").arg(name));
                    return;
                }
                rebuildMaterialBrowser();
            });
            menu.addSeparator();
            menu.addAction(tr("Refresh"), this, &MainWindow::rebuildMaterialBrowser);
            menu.addAction(tr("Show Root Folder in Explorer"), this, [this] {
                QProcess::startDetached(QStringLiteral("explorer.exe"), {QDir::toNativeSeparators(m_browserRoot)});
            });
            menu.exec(m_materialBrowser->viewport()->mapToGlobal(pos));
            return;
        }
        QStringList selectedFiles;
        QStringList selectedAll;
        for (QTreeWidgetItem* sel : m_materialBrowser->selectedItems()) {
            const QString p = sel->data(0, Qt::UserRole).toString();
            if (p.isEmpty()) continue;
            selectedAll.append(p);
            if (QFileInfo(p).isFile())
                selectedFiles.append(p);
        }
        const QString path = clicked->data(0, Qt::UserRole).toString();
        if (path.isEmpty()) return;
        const QFileInfo fi(path);
        QMenu menu(m_materialBrowser);
        if (!selectedFiles.isEmpty()) {
            const QString openLabel = selectedFiles.size() > 1
                ? tr("Open %1 Selected Materials").arg(selectedFiles.size())
                : tr("Open");
            menu.addAction(openLabel, this, [this, selectedFiles] {
                for (const QString& f : selectedFiles) openFile(f);
            });
            menu.addSeparator();
            if (selectedFiles.size() == 1) {
                menu.addAction(tr("Rename…\tF2"), this, [clicked, renameBrowserItem] { renameBrowserItem(clicked); });
                menu.addAction(tr("Duplicate…"), this, [this, path] {
                    const QFileInfo sfi(path);
                    const QString ext = QLatin1Char('.') + sfi.suffix();
                    bool ok = false;
                    QString name = QInputDialog::getText(this, tr("Duplicate Material"), tr("New name:"),
                        QLineEdit::Normal, sfi.completeBaseName() + QStringLiteral("_Copy"), &ok).trimmed();
                    if (!ok || name.isEmpty()) return;
                    if (!name.endsWith(ext, Qt::CaseInsensitive)) name += ext;
                    const QString dst = sfi.absoluteDir().filePath(name);
                    if (QFileInfo::exists(dst)) {
                        QMessageBox::warning(this, tr("Duplicate Failed"), tr("\"%1\" already exists.").arg(name));
                        return;
                    }
                    if (!QFile::copy(path, dst)) {
                        QMessageBox::critical(this, tr("Duplicate Failed"), tr("Could not copy file."));
                        return;
                    }
                    rebuildMaterialBrowser();
                    openFile(dst);
                });
            }
            menu.addAction(selectedAll.size() > 1 ? tr("Delete %1 Items…\tDel").arg(selectedAll.size()) : tr("Delete…\tDel"),
                this, [selectedAll, deleteBrowserItems] { deleteBrowserItems(selectedAll); });
            menu.addSeparator();
            menu.addAction(tr("Show in Explorer"), this, [path] {
                QProcess::startDetached(QStringLiteral("explorer.exe"),
                    {QStringLiteral("/select,") + QDir::toNativeSeparators(path)});
            });
            menu.addAction(selectedFiles.size() > 1 ? tr("Copy Paths") : tr("Copy Path"), this, [selectedFiles] {
                QStringList native;
                for (const QString& f : selectedFiles) native.append(QDir::toNativeSeparators(f));
                if (QClipboard* cb = QApplication::clipboard()) cb->setText(native.join(QLatin1Char('\n')));
            });
        } else if (fi.isDir()) {
            menu.addAction(tr("New .pbrmsrc Here…"), this, [this, path] {
                bool ok = false;
                QString name = QInputDialog::getText(this, tr("New Material"), tr("Material name:"),
                    QLineEdit::Normal, QStringLiteral("NewMaterial"), &ok).trimmed();
                if (!ok || name.isEmpty()) return;
                if (!name.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive))
                    name += QStringLiteral(".pbrmsrc");
                const QString fullPath = QDir(path).filePath(name);
                Pbr::MaterialDocument fresh;
                TexturePacker::SourceCompileTarget tgt;
                tgt.baseName = QFileInfo(fullPath).completeBaseName();
                QString err;
                if (!TexturePacker::saveSourceFile(fullPath, fresh, tgt, &err)) {
                    QMessageBox::critical(this, tr("Unable to create material"), err);
                    return;
                }
                rebuildMaterialBrowser();
                openFile(fullPath);
            });
            menu.addAction(tr("New Folder…"), this, [this, path] {
                bool ok = false;
                const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"),
                    QLineEdit::Normal, QStringLiteral("NewFolder"), &ok).trimmed();
                if (!ok || name.isEmpty()) return;
                if (!QDir(path).mkdir(name)) {
                    QMessageBox::warning(this, tr("Create Folder Failed"), tr("Could not create folder \"%1\".").arg(name));
                    return;
                }
                rebuildMaterialBrowser();
            });
            menu.addSeparator();
            menu.addAction(tr("Rename…\tF2"), this, [clicked, renameBrowserItem] { renameBrowserItem(clicked); });
            menu.addAction(tr("Delete…\tDel"), this, [selectedAll, deleteBrowserItems] { deleteBrowserItems(selectedAll); });
            menu.addSeparator();
            menu.addAction(tr("Copy Path"), this, [path] {
                if (QClipboard* cb = QApplication::clipboard()) cb->setText(QDir::toNativeSeparators(path));
            });
            menu.addAction(tr("Show in Explorer"), this, [path] {
                QProcess::startDetached(QStringLiteral("explorer.exe"), {QDir::toNativeSeparators(path)});
            });
        }
        if (!menu.isEmpty()) menu.addSeparator();
        menu.addAction(tr("Refresh\tF5"), this, &MainWindow::rebuildMaterialBrowser);
        menu.exec(m_materialBrowser->viewport()->mapToGlobal(pos));
    });
    if (m_browserRootLabel) {
        m_browserRootLabel->setText(m_browserRoot.isEmpty() ? tr("No workspace folder selected") : QDir::toNativeSeparators(m_browserRoot));
        m_browserRootLabel->setToolTip(QDir::toNativeSeparators(m_browserRoot));
    }
    QTimer::singleShot(0, this, &MainWindow::rebuildMaterialBrowser);

    auto* editorPane = new QWidget(m_splitter);
    editorPane->setObjectName(QStringLiteral("EditorPane"));
    auto* editorLayout = new QVBoxLayout(editorPane);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->setSpacing(3);

    m_search = new QLineEdit(editorPane);
    m_search->setPlaceholderText(tr("Search all material settings…"));
    m_search->setClearButtonEnabled(true);
    m_searchCompleter = new QCompleter(this);
    m_searchCompleter->setCaseSensitivity(Qt::CaseInsensitive);
    m_searchCompleter->setFilterMode(Qt::MatchContains);
    m_searchCompleter->setCompletionMode(QCompleter::PopupCompletion);
    m_search->setCompleter(m_searchCompleter);
    editorLayout->addWidget(m_search);

    m_navigation = new QListWidget(editorPane);
    m_navigation->hide();

    class TabbedPaneHost final : public QWidget {
    public:
        TabbedPaneHost(QWidget* tabBar, QWidget* pane, QWidget* parent)
            : QWidget(parent), m_tabBar(tabBar), m_pane(pane)
        {
            m_tabBar->setParent(this);
            m_pane->setParent(this);
            m_tabBar->raise();
        }
    protected:
        void resizeEvent(QResizeEvent* e) override
        {
            QWidget::resizeEvent(e);
            relayout();
        }
        void showEvent(QShowEvent* e) override
        {
            QWidget::showEvent(e);
            relayout();
        }
    private:
        void relayout()
        {
            const int barH = qMax(26, m_tabBar->sizeHint().height());
            m_tabBar->setGeometry(0, 0, width(), barH);
            m_pane->setGeometry(0, barH - 1, width(), qMax(0, height() - barH + 1));
            m_tabBar->raise();
        }
        QWidget* m_tabBar = nullptr;
        QWidget* m_pane = nullptr;
    };

    auto* pagesPanel = new QFrame(editorPane);
    pagesPanel->setObjectName(QStringLiteral("PagesPanel"));
    auto* pagesOuter = new QVBoxLayout(pagesPanel);
    pagesOuter->setContentsMargins(6, 6, 6, 6);
    pagesOuter->setSpacing(0);

    m_navBar = new QFrame(pagesPanel);
    m_navBar->setObjectName(QStringLiteral("NavBarStrip"));
    m_navBarLayout = new QHBoxLayout(m_navBar);
    m_navBarLayout->setContentsMargins(0, 0, 0, 0);
    m_navBarLayout->setSpacing(0);

    auto* pagesTabPane = new QFrame(pagesPanel);
    pagesTabPane->setObjectName(QStringLiteral("PagesTabPane"));
    auto* pagesLayout = new QVBoxLayout(pagesTabPane);
    pagesLayout->setContentsMargins(4, 4, 4, 4);
    pagesLayout->setSpacing(6);

    m_compiledBanner = new QFrame(pagesTabPane);
    m_compiledBanner->setObjectName(QStringLiteral("Card"));
    auto* bannerRow = new QHBoxLayout(m_compiledBanner);
    bannerRow->setContentsMargins(10, 6, 8, 6);
    bannerRow->setSpacing(10);
    auto* bannerText = new QLabel(
        tr("<b>Compiled .pbrm (Read-Only)</b> — Decompile to .pbrmsrc first to edit textures or material settings."),
        m_compiledBanner);
    bannerText->setWordWrap(true);
    auto* decompileBtn = new QPushButton(tr("Decompile to .pbrmsrc…"), m_compiledBanner);
    decompileBtn->setObjectName(QStringLiteral("DecompileButton"));
    connect(decompileBtn, &QPushButton::clicked, this, &MainWindow::decompileToSourceDialog);
    bannerRow->addWidget(bannerText, 1);
    bannerRow->addWidget(decompileBtn, 0);
    m_compiledBanner->setVisible(false);
    pagesLayout->addWidget(m_compiledBanner, 0);

    m_pages = new QStackedWidget(pagesTabPane);
    pagesLayout->addWidget(m_pages, 1);
    pagesOuter->addWidget(new TabbedPaneHost(m_navBar, pagesTabPane, pagesPanel), 1);
    editorLayout->addWidget(pagesPanel, 1);

    m_preview = new MaterialPreviewWidget(m_splitter, false, m_textureRoot);
    m_splitter->addWidget(browserPanel);
    m_splitter->addWidget(editorPane);
    m_splitter->addWidget(m_preview);
    m_splitter->setCollapsible(0, true);
    m_splitter->setCollapsible(1, false);
    m_splitter->setSizes({235, 770, 495});
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 2);
    m_splitter->setStretchFactor(2, 1);
    m_workspaceStack = new QStackedWidget(central);
    m_workspaceStack->setObjectName(QStringLiteral("WorkspaceStack"));
    m_workspaceStack->addWidget(m_splitter);
    // ConvertWorkspace is constructed lazily on first switch to converter mode
    // so launching straight into the Material Editor pays zero converter cost.
    root->addWidget(m_workspaceStack, 1);
    setCentralWidget(central);

    // Start with one default OpenPBR material tab
    m_tabs.clear();
    m_tabs.push_back(OpenTab{m_document, QStringLiteral("Primary UV Textures")});
    m_activeTab = 0;
    refreshTabBar();

    connect(m_documentTabs, &QTabBar::currentChanged, this, [this](int index) {
        if (index >= 0 && index < m_tabs.size() && index != m_activeTab) switchToTab(index);
    });
    connect(m_documentTabs, &QTabBar::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_documentTabs, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (from < 0 || from >= m_tabs.size() || to < 0 || to >= m_tabs.size()) return;
        syncActiveTabToList();
        m_tabs.move(from, to);
        m_activeTab = m_documentTabs->currentIndex();
        saveOpenTabsSession();
    });
    auto showEmptyTabBarMenu = [this](const QPoint& globalPos) {
        QMenu menu(this);
        menu.addAction(tr("New Material Tab"), this, &MainWindow::newDocument);
        menu.addAction(tr("Open Material…"), this, &MainWindow::openDocument);
        auto* tplSub = menu.addMenu(tr("New from Template"));
        for (const QString& name : materialTemplateNames())
            tplSub->addAction(name, this, [this, name] { applyMaterialTemplate(name); });
        if (!m_tabs.isEmpty()) {
            menu.addSeparator();
            menu.addAction(tr("Close All Tabs"), this, [this] {
                for (int i = m_tabs.size() - 1; i >= 0; --i) closeTab(i);
            });
        }
        menu.exec(globalPos);
    };
    topBar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(topBar, &QWidget::customContextMenuRequested, this, [topBar, showEmptyTabBarMenu](const QPoint& pos) {
        showEmptyTabBarMenu(topBar->mapToGlobal(pos));
    });
    connect(m_documentTabs, &QTabBar::tabBarDoubleClicked, this, [this](int index) {
        if (index < 0) newDocument();
    });
    m_documentTabs->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_documentTabs, &QWidget::customContextMenuRequested, this, [this, showEmptyTabBarMenu, multiTabBar](const QPoint& pos) {
        const int idx = m_documentTabs->tabAt(pos);
        if (idx < 0 || idx >= m_tabs.size()) {
            showEmptyTabBarMenu(m_documentTabs->mapToGlobal(pos));
            return;
        }
        if (!multiTabBar->isTabMultiSelected(idx) && idx != m_activeTab) {
            multiTabBar->clearSecondarySelection();
            switchToTab(idx);
        }
        const QList<int> selTabs = multiTabBar->selectedIndices();
        const QString filePath = m_document.fileName();
        const bool hasFile = !filePath.isEmpty() && QFileInfo::exists(filePath);
        const bool readOnly = isCompiledReadOnly();

        QMenu menu(m_documentTabs);
        if (selTabs.size() > 1) {
            menu.addAction(tr("Save %1 Selected Tabs").arg(selTabs.size()), this, [this, selTabs] {
                const int prev = m_activeTab;
                for (int i : selTabs) {
                    if (i < 0 || i >= m_tabs.size()) continue;
                    switchToTab(i);
                    saveDocument();
                }
                if (prev >= 0 && prev < m_tabs.size()) switchToTab(prev);
            });
            menu.addAction(tr("Close %1 Selected Tabs").arg(selTabs.size()), this, [this, selTabs, multiTabBar] {
                QList<int> desc = selTabs;
                std::sort(desc.begin(), desc.end(), std::greater<int>());
                multiTabBar->clearSecondarySelection();
                for (int i : desc) {
                    if (i >= 0 && i < m_tabs.size()) closeTab(i);
                }
            });
            menu.addSeparator();
        }
        if (readOnly) {
            menu.addAction(tr("Decompile to .pbrmsrc…"), this, &MainWindow::decompileToSourceDialog);
        } else {
            menu.addAction(tr("Compile / Auto-Pack…"), this, &MainWindow::showCompileDialog);
            menu.addAction(tr("Quick Recompile"), this, &MainWindow::quickRecompile);
        }
        menu.addSeparator();
        menu.addAction(tr("Copy as New…"), this, [this, filePath] {
            const QFileInfo fi(filePath);
            const QString defaultDir = !filePath.isEmpty() ? fi.absolutePath()
                : (!m_recentDirectory.isEmpty() ? m_recentDirectory : QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
            const QString defaultName = !filePath.isEmpty() ? (fi.completeBaseName() + QStringLiteral("_Copy")) : QStringLiteral("NewMaterial");

            QDialog dlg(this);
            dlg.setWindowTitle(tr("Copy Material as New"));
            dlg.resize(480, 140);
            auto* form = new QFormLayout(&dlg);
            auto* nameEdit = new QLineEdit(defaultName, &dlg);
            nameEdit->selectAll();
            form->addRow(tr("New name"), nameEdit);

            auto* dirRow = new QHBoxLayout();
            auto* dirEdit = new QLineEdit(QDir::fromNativeSeparators(defaultDir), &dlg);
            auto* browseBtn = new QPushButton(tr("Browse…"), &dlg);
            connect(browseBtn, &QPushButton::clicked, &dlg, [&dlg, dirEdit] {
                const QString chosen = QFileDialog::getExistingDirectory(&dlg, tr("Choose Destination Folder"), dirEdit->text());
                if (!chosen.isEmpty()) dirEdit->setText(QDir::fromNativeSeparators(chosen));
            });
            dirRow->addWidget(dirEdit, 1);
            dirRow->addWidget(browseBtn);
            form->addRow(tr("Folder"), dirRow);

            auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
            connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            form->addRow(buttons);
            if (dlg.exec() != QDialog::Accepted) return;

            QString newName = nameEdit->text().trimmed();
            if (newName.isEmpty()) return;
            const QString ext = filePath.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
                ? QStringLiteral(".pbrm") : QStringLiteral(".pbrmsrc");
            if (!newName.endsWith(ext, Qt::CaseInsensitive)) newName += ext;
            const QString destDir = dirEdit->text().trimmed();
            if (destDir.isEmpty()) return;
            QDir().mkpath(destDir);
            const QString destPath = QDir(destDir).filePath(newName);
            QString err;
            Pbr::MaterialDocument copyDoc = m_document;
            if (!copyDoc.save(destPath, &err)) {
                QMessageBox::critical(this, tr("Unable to copy material"), err);
                return;
            }
            openFile(destPath);
            statusBar()->showMessage(tr("Copied material to %1").arg(QFileInfo(destPath).fileName()), 4000);
        });
        QAction* explorerAct = menu.addAction(tr("Show in Explorer"), this, [filePath] {
            QProcess::startDetached(QStringLiteral("explorer.exe"),
                {QStringLiteral("/select,") + QDir::toNativeSeparators(filePath)});
        });
        explorerAct->setEnabled(hasFile);
        menu.addSeparator();
        menu.addAction(tr("Close Tab"), this, [this, idx] { closeTab(idx); });
        QAction* closeOthers = menu.addAction(tr("Close Other Tabs"), this, [this, idx] {
            for (int i = m_tabs.size() - 1; i >= 0; --i) {
                if (i != idx) closeTab(i);
            }
        });
        closeOthers->setEnabled(m_tabs.size() > 1);
        menu.addAction(tr("Close All Tabs"), this, [this] {
            for (int i = m_tabs.size() - 1; i >= 0; --i) closeTab(i);
        });
        menu.exec(m_documentTabs->mapToGlobal(pos));
    });
    connect(m_newTabButton, &QToolButton::clicked, this, &MainWindow::newDocument);
    connect(m_navigation, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item->data(Qt::UserRole + 3).toBool()) { toggleNavigationSection(item); return; }
        if (!item->data(Qt::UserRole).toBool()) return;
        const QString pageName = item->data(Qt::UserRole + 2).toString().isEmpty()
            ? item->text() : item->data(Qt::UserRole + 2).toString();
        showPage(pageName);
    });
    connect(m_search, &QLineEdit::textChanged, this, &MainWindow::filterCurrentPage);
    connect(m_searchCompleter, qOverload<const QString&>(&QCompleter::activated), this, &MainWindow::openSearchResult);
    connect(m_search, &QLineEdit::returnPressed, this, [this] {
        const QString query = m_search->text().trimmed();
        if (query.isEmpty()) return;
        for (auto it = m_searchTargets.cbegin(); it != m_searchTargets.cend(); ++it) {
            if (it.key().contains(query, Qt::CaseInsensitive)) { openSearchResult(it.key()); return; }
        }
    });

    // Read last so the stack the fallback switches to already exists.
    setConverterAvailable(QSettings().value(QStringLiteral("Interface/experimentalConverter"), false).toBool());
}

void MainWindow::setConverterAvailable(bool available)
{
    m_converterAvailable = available;
    const bool listed = m_workspaceModeCombo->count() > 1;
    if (available && !listed) {
        const QSignalBlocker blocker(m_workspaceModeCombo);
        m_workspaceModeCombo->addItem(tr("Material Converter"));
        m_workspaceModeCombo->setItemData(1, tr("Batch-convert FO4/FO76 .bgsm/.bgem materials and textures to PBR siblings."), Qt::ToolTipRole);
    } else if (!available && listed) {
        // Leave the converter BEFORE the row disappears: removing the current
        // item would otherwise leave the stack and the window title behind on
        // a workspace the switcher can no longer name.
        if (m_workspaceModeCombo->currentIndex() == 1) setWorkspaceMode(false);
        const QSignalBlocker blocker(m_workspaceModeCombo);
        m_workspaceModeCombo->removeItem(1);
    }
    // A switcher with one destination is dead UI, so the whole control goes
    // away with it and the converter has no visible entry point at all.
    m_workspaceModeCombo->setVisible(available);
    if (m_workspaceModeSeparator) m_workspaceModeSeparator->setVisible(available);
}

void MainWindow::showConverter()
{
    setConverterAvailable(true);
    setWorkspaceMode(true);
}

ConvertWorkspace* MainWindow::ensureConvertWorkspace()
{
    if (!m_convertWorkspace) {
        m_convertWorkspace = new ConvertWorkspace(m_workspaceStack);
        m_workspaceStack->addWidget(m_convertWorkspace);
        connect(m_convertWorkspace, &ConvertWorkspace::openInAuthorRequested, this, [this](const QString& pbrmPath) {
            if (maybeSave() && openFile(pbrmPath)) setWorkspaceMode(false);
        });
    }
    return m_convertWorkspace;
}

void MainWindow::ensureWorkspaceBuilt()
{
    if (m_pageByName.isEmpty()) rebuildWorkspace();
}

void MainWindow::setWorkspaceMode(bool convert)
{
    if (convert && !m_converterAvailable) convert = false;
    if (convert) ensureConvertWorkspace();
    if (m_workspaceModeCombo->currentIndex() != (convert ? 1 : 0)) {
        const QSignalBlocker blocker(m_workspaceModeCombo);
        m_workspaceModeCombo->setCurrentIndex(convert ? 1 : 0);
    }
    m_workspaceStack->setCurrentIndex(convert ? 1 : 0);
    // Document tabs and settings search act on the editor document; keep
    // them visibly inert while the converter queue owns the window.
    if (m_documentTabs) m_documentTabs->setEnabled(!convert);
    if (m_newTabButton) m_newTabButton->setEnabled(!convert);
    m_search->setEnabled(!convert);
    updateWindowTitle();
}

void MainWindow::buildMenus()
{
    QMenuBar* mb = m_menuBar ? m_menuBar : menuBar();
    auto* file = mb->addMenu(tr("&File"));
    auto* newAction = file->addAction(tr("&New"), QKeySequence::New, this, &MainWindow::newDocument);
    newAction->setStatusTip(tr("Create a new PBRM material."));
    auto* openAction = file->addAction(tr("&Open…"), QKeySequence::Open, this, &MainWindow::openDocument);
    openAction->setStatusTip(tr("Open a PBRM version 4 material."));
    m_recentMenu = file->addMenu(tr("Open &Recent"));
    rebuildRecentMenu();
    file->addSeparator();
    file->addAction(tr("&Save"), QKeySequence::Save, this, &MainWindow::saveDocument);
    file->addAction(tr("Save &As…"), QKeySequence::SaveAs, this, &MainWindow::saveDocumentAs);
    file->addSeparator();
    file->addAction(tr("C&ompile / Auto-Pack to v7 .pbrm…"), QKeySequence(QStringLiteral("Ctrl+Shift+B")), this, &MainWindow::showCompileDialog);
    file->addAction(tr("&Quick Recompile"), QKeySequence(QStringLiteral("Ctrl+B")), this, &MainWindow::quickRecompile);
    file->addAction(tr("&Decompile / Unpack to .pbrmsrc…"), this, &MainWindow::decompileToSourceDialog);
    file->addAction(tr("&Close Tab"), QKeySequence::Close, this, [this] { closeTab(m_activeTab); });
    m_templateMenu = file->addMenu(tr("New from &Template"));
    rebuildTemplateMenu();
    file->addAction(tr("Export Material as &JSON…"), this, [this] {
        const QString suggested = m_document.fileName().isEmpty()
            ? m_recentDirectory + QStringLiteral("/material.json") : m_document.fileName() + QStringLiteral(".json");
        const QString fileName = QFileDialog::getSaveFileName(this, tr("Export material JSON"), suggested, tr("JSON (*.json)"));
        if (fileName.isEmpty()) return;
        QFile out(fileName);
        if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            out.write(QJsonDocument(m_document.toJson()).toJson(QJsonDocument::Indented));
            statusBar()->showMessage(tr("Exported readable JSON to %1").arg(QFileInfo(fileName).fileName()), 4000);
        }
    });
    file->addSeparator();
    file->addAction(tr("E&xit"), QKeySequence::Quit, this, &QWidget::close);

    auto* edit = mb->addMenu(tr("&Edit"));
    edit->addAction(m_undoStack->createUndoAction(this, tr("&Undo")));
    edit->addAction(m_undoStack->createRedoAction(this, tr("&Redo")));

    auto* settings = mb->addMenu(tr("&Settings"));
    settings->addAction(tr("Texture Sources…"), this, &MainWindow::showTextureSourceSettings);
    settings->addAction(tr("Repair Texture Paths…"), this, &MainWindow::showPathRepairTool);
    settings->addAction(tr("Batch Operations…"), this, &MainWindow::showBatchOperations);
    settings->addAction(tr("Preview Cubemaps…"), this, &MainWindow::showEditorSettings);
    settings->addAction(tr("Texture Browser…"), this, [this] { TextureBrowserDialog(m_textureRoot, this).exec(); });
    // Upscaling: one policy for a whole conversion run, plus where the neural
    // upscaler lives. The policy is expressed against each material's OWN
    // highest-resolution map, so a single choice covers a batch of mixed sizes.
    auto* upscaling = settings->addMenu(tr("Upscaling"));
    struct PolicyEntry { const char* label; int value; };
    static const PolicyEntry policies[] = {{QT_TR_NOOP("Off"), 0},
        {QT_TR_NOOP("Match the highest map"), 1}, {QT_TR_NOOP("2x the highest map"), 2},
        {QT_TR_NOOP("4x the highest map"), 3}};
    auto* policyGroup = new QActionGroup(this);
    const int activePolicy = QSettings().value(QStringLiteral("Convert/upscalePolicy"), 0).toInt();
    for (const PolicyEntry& entry : policies) {
        QAction* action = upscaling->addAction(tr(entry.label));
        action->setCheckable(true);
        action->setChecked(entry.value == activePolicy);
        policyGroup->addAction(action);
        const int value = entry.value;
        connect(action, &QAction::triggered, this, [this, value] {
            QSettings().setValue(QStringLiteral("Convert/upscalePolicy"), value);
            statusBar()->showMessage(value == 0
                ? tr("Upscaling off — maps convert at the size they ship")
                : tr("Under-sized maps will be raised on the next conversion"), 5000);
        });
    }
    upscaling->addSeparator();
    // One model per map role, chosen once. Without this the model was a
    // substring guess against whatever happened to be installed, which is not
    // something anyone could see, predict, or change.
    upscaling->addAction(tr("Standard Models…"), this, [this] { showUpscaleModelsDialog(); });
    upscaling->addAction(tr("Choose Upscaler…"), this, [this] {
        const QString fileName = QFileDialog::getOpenFileName(this, tr("Choose the upscaler executable"),
            Upscaler::binaryPath(), tr("Executable (*.exe)"));
        if (fileName.isEmpty()) return;
        Upscaler::setBinaryPath(fileName);
        const QStringList found = Upscaler::models();
        // A binary with no models beside it is inert, and that is worth saying
        // now rather than after a batch has quietly fallen back to Lanczos.
        if (found.isEmpty())
            QMessageBox::warning(this, tr("No models found"),
                tr("No .param models sit beside %1, so upscaling will fall back to Lanczos.").arg(fileName));
        else
            statusBar()->showMessage(tr("Upscaler ready — %1 model(s) available").arg(found.size()), 8000);
    });

    // Runtime-owned surface state definitions: export the built-in defaults
    // as the starter JSON asset, or preview a modded definitions file.
    auto* stateDefinitions = settings->addMenu(tr("Surface State Definitions"));
    stateDefinitions->addAction(tr("Export Starter Definitions…"), this, [this] {
        const QString fileName = QFileDialog::getSaveFileName(this, tr("Export Surface State Definitions"),
            QStringLiteral("SurfaceStates.json"), tr("Surface State Definitions (*.json)"));
        if (fileName.isEmpty()) return;
        QString error;
        if (!Pbr::saveSurfaceStateDefinitions(fileName, Pbr::surfaceStatePresets(), &error))
            QMessageBox::warning(this, tr("Export failed"), error);
        else statusBar()->showMessage(tr("Exported built-in state definitions to %1").arg(fileName), 5000);
    });
    stateDefinitions->addAction(tr("Load Definitions…"), this, [this] {
        const QString fileName = QFileDialog::getOpenFileName(this, tr("Load Surface State Definitions"),
            QString(), tr("Surface State Definitions (*.json)"));
        if (fileName.isEmpty()) return;
        QVector<Pbr::SurfaceStateSpec> states;
        QString error;
        if (!Pbr::loadSurfaceStateDefinitions(fileName, &states, &error)) {
            QMessageBox::warning(this, tr("Load failed"), error);
            return;
        }
        QSettings().setValue(QStringLiteral("surfaceStates/definitionsPath"), fileName);
        m_preview->setMaterial(m_document);
        statusBar()->showMessage(tr("Previewing %1 state definition(s) from %2").arg(states.size()).arg(fileName), 5000);
    });
    stateDefinitions->addAction(tr("Use Built-in Defaults"), this, [this] {
        QSettings().remove(QStringLiteral("surfaceStates/definitionsPath"));
        m_preview->setMaterial(m_document);
        statusBar()->showMessage(tr("Previewing the built-in surface state definitions"), 5000);
    });
    settings->addSeparator();
    auto* interfaceMode = settings->addMenu(tr("Interface Mode"));
    auto* modeGroup = new QActionGroup(interfaceMode);
    modeGroup->setExclusive(true);
    auto* basicMode = interfaceMode->addAction(tr("Basic"));
    auto* advancedMode = interfaceMode->addAction(tr("Advanced"));
    basicMode->setCheckable(true); advancedMode->setCheckable(true);
    basicMode->setChecked(!m_advancedInterface); advancedMode->setChecked(m_advancedInterface);
    basicMode->setToolTip(tr("Show the common material-authoring controls."));
    advancedMode->setToolTip(tr("Show uncommon controls and expert pages."));
    modeGroup->addAction(basicMode); modeGroup->addAction(advancedMode);
    connect(basicMode, &QAction::triggered, this, [this] { setAdvancedInterface(false); });
    connect(advancedMode, &QAction::triggered, this, [this] { setAdvancedInterface(true); });

    auto* addFeature = settings->addMenu(tr("Add Feature…"));
    const auto exposeFeature = [this](const QString& page) {
        if (!m_pageByName.contains(page)) {
            QMessageBox::information(this, tr("Feature unavailable"),
                tr("%1 is not available for the selected shader type.").arg(page));
            return;
        }
        if (!m_advancedInterface) setAdvancedInterface(true);
        showPage(page);
    };
    addFeature->addAction(tr("Dynamic Normals"), this, [this] {
        if (!m_pageByName.contains(QStringLiteral("Geometry"))) {
            QMessageBox::information(this, tr("Feature unavailable"),
                tr("Dynamic Normals is not available for the selected shader type."));
            return;
        }
        showPage(QStringLiteral("Geometry"));
        if (auto* tabs = qobject_cast<QTabWidget*>(m_pageByName.value(QStringLiteral("Geometry")))) {
            for (int i = 0; i < tabs->count(); ++i) {
                if (tabs->tabText(i) == tr("Dynamic Normals")) {
                    tabs->setCurrentIndex(i);
                    break;
                }
            }
        }
    });
    addFeature->addAction(tr("Advanced Rendering"), this, [exposeFeature] { exposeFeature(QStringLiteral("Advanced")); });

    auto* view = mb->addMenu(tr("&View"));
    m_previewAction = view->addAction(tr("Material Preview"));
    m_previewAction->setCheckable(true); m_previewAction->setChecked(QSettings().value(QStringLiteral("Interface/showPreview"), true).toBool());
    m_previewAction->setShortcut(QKeySequence(Qt::Key_F9));
    connect(m_previewAction, &QAction::toggled, this, [this](bool visible) { m_preview->setVisible(visible); QSettings().setValue(QStringLiteral("Interface/showPreview"), visible); });
    m_preview->setVisible(m_previewAction->isChecked());
    view->addSeparator();
    view->addAction(tr("Expand Texture Cards"), this, [this] { setCurrentTextureCardsExpanded(true); });
    view->addAction(tr("Collapse Texture Cards"), this, [this] { setCurrentTextureCardsExpanded(false); });

    auto* help = mb->addMenu(tr("&Help"));
    help->addAction(tr("About PBRM Editor"), this, [this] {
        QMessageBox::about(this, tr("About PBRM Editor"),
            tr("PBRM Editor\n\nAn editor for .pbrm materials, used by Fusion Shaders.\nIndependent C++20/Qt 6 implementation.\n\nDeveloped by Bungo"));
    });

    // Build stamp so "which exe am I actually running?" is answerable at a
    // glance. Read from the executable's own timestamp at RUNTIME: __TIME__
    // froze at mainwindow.o's last compile and lied whenever later builds only
    // touched other translation units.
    const QDateTime linkTime = QFileInfo(QCoreApplication::applicationFilePath()).lastModified();
    auto* version = new QLabel(tr("Vulkan 1.2 - OpenPBR / PBRM v7 - build %1").arg(linkTime.toString(QStringLiteral("MMM d yyyy HH:mm:ss"))), this);
    version->setObjectName(QStringLiteral("VersionBadge"));
    version->setToolTip(tr("Independent C++20/Qt 6 PBRM v7 editor. The build stamp identifies the running binary."));
    statusBar()->addPermanentWidget(version);
}

void MainWindow::showTextureSourceSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Texture Sources"));
    dialog.resize(820, 650);
    auto* outer = new QVBoxLayout(&dialog);
    outer->setSpacing(6);
    auto* intro = new QLabel(tr("Texture paths are saved relative to these sources. Loose mod folders have priority in list order, followed by the Fallout 4 base directory. Loose files override matching BA2 entries; archives use their own list order."), &dialog);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    QSettings settings;
    auto* gameRow = new QWidget(&dialog);
    auto* gameRowLayout = new QHBoxLayout(gameRow);
    gameRowLayout->setContentsMargins(0, 0, 0, 0);
    gameRowLayout->setSpacing(6);
    auto* gamePath = new QLineEdit(settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString(), gameRow);
    gamePath->setPlaceholderText(tr("Fallout 4 Data or Data\\Textures directory"));
    auto* autoDetectGame = new QPushButton(tr("Auto-Detect"), gameRow);
    autoDetectGame->setToolTip(tr("Locate Fallout 4 Data folder and vanilla texture BA2 archives from the Windows registry."));
    auto* browseGame = new QPushButton(tr("Browse…"), gameRow);
    gameRowLayout->addWidget(gamePath, 1);
    gameRowLayout->addWidget(autoDetectGame);
    gameRowLayout->addWidget(browseGame);
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(6);
    form->addRow(tr("Fallout 4 textures"), gameRow);
    outer->addLayout(form);

    const auto addPathList = [&](const QString& title, const QStringList& initial, bool archives) {
        auto* heading = new QLabel(title, &dialog);
        heading->setObjectName(QStringLiteral("SectionTitle"));
        outer->addWidget(heading);
        auto* list = new QListWidget(&dialog);
        for (const QString& path : initial) list->addItem(QDir::toNativeSeparators(path));
        outer->addWidget(list, 1);
        auto* controls = new QHBoxLayout();
        auto* add = new QPushButton(archives ? tr("Add BA2…") : tr("Add Mod Folder…"), &dialog);
        auto* remove = new QPushButton(tr("Remove"), &dialog);
        auto* up = new QPushButton(tr("Move Up"), &dialog);
        auto* down = new QPushButton(tr("Move Down"), &dialog);
        controls->addWidget(add); controls->addWidget(remove); controls->addWidget(up); controls->addWidget(down); controls->addStretch();
        outer->addLayout(controls);
        connect(add, &QPushButton::clicked, &dialog, [&, list, archives] {
            if (archives) {
                const QStringList paths = QFileDialog::getOpenFileNames(&dialog, tr("Add Fallout 4 texture archives"),
                    gamePath->text(), tr("Fallout 4 BA2 archives (*.ba2)"));
                for (const QString& path : paths) {
                    const QString native = QDir::toNativeSeparators(path);
                    if (list->findItems(native, Qt::MatchFixedString).isEmpty()) list->addItem(native);
                }
            } else {
                const QString path = QFileDialog::getExistingDirectory(&dialog, tr("Add mod or Textures folder"), m_textureRoot);
                if (!path.isEmpty()) {
                    const QString native = QDir::toNativeSeparators(path);
                    if (list->findItems(native, Qt::MatchFixedString).isEmpty()) list->addItem(native);
                }
            }
        });
        connect(remove, &QPushButton::clicked, &dialog, [list] { delete list->takeItem(list->currentRow()); });
        connect(up, &QPushButton::clicked, &dialog, [list] {
            const int row = list->currentRow();
            if (row <= 0) return;
            auto* item = list->takeItem(row); list->insertItem(row - 1, item); list->setCurrentRow(row - 1);
        });
        connect(down, &QPushButton::clicked, &dialog, [list] {
            const int row = list->currentRow();
            if (row < 0 || row + 1 >= list->count()) return;
            auto* item = list->takeItem(row); list->insertItem(row + 1, item); list->setCurrentRow(row + 1);
        });
        return list;
    };

    QStringList mods = settings.value(QStringLiteral("TextureSources/modFolders")).toStringList();
    const QString legacy = settings.value(QStringLiteral("textureRoot")).toString();
    if (mods.isEmpty() && !legacy.isEmpty()) mods.append(legacy);
    auto* modList = addPathList(tr("Loose mod texture folders — highest priority first"), mods, false);
    auto* archiveList = addPathList(tr("Fallout 4 BA2 texture archives — highest priority first"),
        settings.value(QStringLiteral("TextureSources/archives")).toStringList(), true);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    outer->addWidget(buttons);

    connect(autoDetectGame, &QPushButton::clicked, &dialog, [&] {
        QString installDir;
#ifdef Q_OS_WIN
        const QStringList regKeys{
            QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Bethesda Softworks\\Fallout4"),
            QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Bethesda Softworks\\Fallout4")
        };
        for (const QString& key : regKeys) {
            QSettings reg(key, QSettings::NativeFormat);
            const QString candidate = reg.value(QStringLiteral("Installed Path")).toString().trimmed();
            if (!candidate.isEmpty() && QDir(candidate).exists()) {
                installDir = candidate;
                break;
            }
        }
#endif
        if (installDir.isEmpty()) {
            QMessageBox::information(&dialog, tr("Auto-Detect Fallout 4"),
                tr("Could not locate Fallout 4 in the Windows registry. Use Browse… to pick your Data folder manually."));
            return;
        }
        const QDir dataDir(QDir(installDir).filePath(QStringLiteral("Data")));
        const QString resolvedData = dataDir.exists() ? dataDir.absolutePath() : installDir;
        gamePath->setText(QDir::toNativeSeparators(resolvedData));
        int addedBa2 = 0;
        if (dataDir.exists()) {
            const QStringList ba2s = dataDir.entryList({QStringLiteral("*Textures*.ba2")}, QDir::Files, QDir::Name);
            for (const QString& f : ba2s) {
                const QString native = QDir::toNativeSeparators(dataDir.filePath(f));
                if (archiveList->findItems(native, Qt::MatchFixedString).isEmpty()) {
                    archiveList->addItem(native);
                    ++addedBa2;
                }
            }
        }
        QMessageBox::information(&dialog, tr("Auto-Detect Fallout 4"),
            tr("Detected Fallout 4 Data folder:\n%1\n\nAdded %2 texture BA2 archive(s).")
                .arg(QDir::toNativeSeparators(resolvedData)).arg(addedBa2));
    });
    connect(browseGame, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getExistingDirectory(&dialog, tr("Select Fallout 4 Data or Textures directory"), gamePath->text());
        if (!path.isEmpty()) gamePath->setText(QDir::toNativeSeparators(path));
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;

    const auto values = [](QListWidget* list) {
        QStringList result;
        for (int i = 0; i < list->count(); ++i) result.append(list->item(i)->text());
        return result;
    };
    const QStringList modPaths = values(modList);
    settings.setValue(QStringLiteral("TextureSources/fallout4Textures"), gamePath->text().trimmed());
    settings.setValue(QStringLiteral("TextureSources/modFolders"), modPaths);
    settings.setValue(QStringLiteral("TextureSources/archives"), values(archiveList));
    settings.remove(QStringLiteral("textureRoot"));
    TextureArchive::clearCache();
    m_textureRoot = modPaths.value(0, gamePath->text().trimmed());
    m_preview->setTextureRoot(m_textureRoot);
    rebuildWorkspace(m_currentPage);
    statusBar()->showMessage(tr("Texture sources updated"), 2500);
}

void MainWindow::showEditorSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Editor Settings"));
    dialog.resize(680, 420);
    auto* outer = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(tr("Preview cubemaps are editor preferences only. They are never serialized into a material."), &dialog);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    QSettings settings(PreviewEnvironmentSettings::filePath(), QSettings::IniFormat);
    PreviewEnvironmentSettings::migrateLegacy(settings);
    auto* form = new QFormLayout();
    auto* defaultRow = new QWidget(&dialog);
    auto* defaultLayout = new QHBoxLayout(defaultRow);
    defaultLayout->setContentsMargins(0, 0, 0, 0);
    auto* defaultPath = new QLineEdit(settings.value(QStringLiteral("PreviewCubemaps/defaultPath"),
        QStringLiteral("Shared/Cubemaps/mipblur_DefaultOutside1.dds")).toString(), defaultRow);
    auto* browseDefault = new QPushButton(tr("Browse…"), defaultRow);
    defaultLayout->addWidget(defaultPath, 1); defaultLayout->addWidget(browseDefault);
    form->addRow(tr("Default preview cubemap"), defaultRow);
    QSettings appSettings;
    auto* autosaveRow = new QWidget(&dialog);
    auto* autosaveLayout = new QHBoxLayout(autosaveRow);
    autosaveLayout->setContentsMargins(0, 0, 0, 0);
    auto* autosaveEnabled = new QCheckBox(tr("Write a recovery snapshot every"), autosaveRow);
    autosaveEnabled->setChecked(appSettings.value(QStringLiteral("Interface/autosaveEnabled"), false).toBool());
    autosaveEnabled->setToolTip(tr("Periodically snapshots a modified material to a .pbrm.autosave sidecar. The real file is only written when you save."));
    auto* autosaveMinutes = new QSpinBox(autosaveRow);
    autosaveMinutes->setRange(1, 60);
    autosaveMinutes->setSuffix(tr(" min"));
    autosaveMinutes->setValue(qBound(1, appSettings.value(QStringLiteral("Interface/autosaveMinutes"), 3).toInt(), 60));
    autosaveMinutes->setEnabled(autosaveEnabled->isChecked());
    connect(autosaveEnabled, &QCheckBox::toggled, autosaveMinutes, &QWidget::setEnabled);
    autosaveLayout->addWidget(autosaveEnabled);
    autosaveLayout->addWidget(autosaveMinutes);
    autosaveLayout->addStretch();
    form->addRow(tr("Autosave"), autosaveRow);
    auto* jsonSidecar = new QCheckBox(tr("Write a .pbrm.json sidecar on save"), &dialog);
    jsonSidecar->setChecked(appSettings.value(QStringLiteral("Interface/jsonSidecar"), false).toBool());
    jsonSidecar->setToolTip(tr("Writes a readable JSON mirror next to the material so version-control diffs are reviewable. The .pbrm stays authoritative; the sidecar is never read back."));
    form->addRow(tr("Version control"), jsonSidecar);
    // Opt-in gate for the FO4/FO76 batch converter. Off by default: the
    // workspace is unfinished, so it stays out of the interface entirely
    // until someone asks for it here.
    auto* experimentalConverter = new QCheckBox(tr("Experimental: Material Converter"), &dialog);
    experimentalConverter->setChecked(appSettings.value(QStringLiteral("Interface/experimentalConverter"), false).toBool());
    experimentalConverter->setToolTip(tr("EXPERIMENTAL and unfinished. Adds the Material Converter — the FO4/FO76 .bgsm/.bgem batch pipeline and its node graph — to the workspace dropdown. While this is off the converter is not offered anywhere in the interface, and turning it off returns the window to the Material Editor."));
    form->addRow(tr("Experimental"), experimentalConverter);
    outer->addLayout(form);

    auto* customLabel = new QLabel(tr("Custom preview cubemaps"), &dialog);
    customLabel->setObjectName(QStringLiteral("SectionTitle"));
    outer->addWidget(customLabel);
    auto* customList = new QListWidget(&dialog);
    const QStringList names = settings.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
    const QStringList paths = settings.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
    for (int i = 0; i < qMin(names.size(), paths.size()); ++i) {
        auto* item = new QListWidgetItem(QStringLiteral("%1 — %2").arg(names[i], paths[i]), customList);
        item->setData(Qt::UserRole, names[i]); item->setData(Qt::UserRole + 1, paths[i]);
    }
    outer->addWidget(customList, 1);
    auto* customButtons = new QHBoxLayout();
    auto* add = new QPushButton(tr("Add…"), &dialog);
    auto* remove = new QPushButton(tr("Remove"), &dialog);
    customButtons->addWidget(add); customButtons->addWidget(remove); customButtons->addStretch();
    outer->addLayout(customButtons);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    outer->addWidget(buttons);

    connect(browseDefault, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Select default preview cubemap"), defaultPath->text(), tr("Preview environments (*.dds *.exr *.hdr *.png *.jpg);;OpenEXR environment (*.exr);;DDS cubemap (*.dds);;All files (*.*)"));
        if (!path.isEmpty()) defaultPath->setText(QDir::toNativeSeparators(path));
    });
    connect(add, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Add preview cubemap"), {}, tr("Preview environments (*.dds *.exr *.hdr *.png *.jpg);;OpenEXR environment (*.exr);;DDS cubemap (*.dds);;All files (*.*)"));
        if (path.isEmpty()) return;
        bool ok = false;
        const QString suggested = QFileInfo(path).completeBaseName();
        const QString name = QInputDialog::getText(&dialog, tr("Cubemap name"), tr("Name"), QLineEdit::Normal, suggested, &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        auto* item = new QListWidgetItem(QStringLiteral("%1 — %2").arg(name, QDir::toNativeSeparators(path)), customList);
        item->setData(Qt::UserRole, name); item->setData(Qt::UserRole + 1, QDir::toNativeSeparators(path));
    });
    connect(remove, &QPushButton::clicked, &dialog, [customList] { delete customList->takeItem(customList->currentRow()); });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;

    QStringList savedNames, savedPaths;
    for (int i = 0; i < customList->count(); ++i) {
        savedNames.append(customList->item(i)->data(Qt::UserRole).toString());
        savedPaths.append(customList->item(i)->data(Qt::UserRole + 1).toString());
    }
    settings.setValue(QStringLiteral("PreviewCubemaps/defaultPath"), defaultPath->text().trimmed());
    settings.setValue(QStringLiteral("PreviewCubemaps/names"), savedNames);
    settings.setValue(QStringLiteral("PreviewCubemaps/paths"), savedPaths);
    appSettings.setValue(QStringLiteral("Interface/autosaveEnabled"), autosaveEnabled->isChecked());
    appSettings.setValue(QStringLiteral("Interface/autosaveMinutes"), autosaveMinutes->value());
    appSettings.setValue(QStringLiteral("Interface/jsonSidecar"), jsonSidecar->isChecked());
    appSettings.setValue(QStringLiteral("Interface/experimentalConverter"), experimentalConverter->isChecked());
    setConverterAvailable(experimentalConverter->isChecked());
    applyAutosaveSettings();
    m_preview->reloadPreviewCubemaps();
}

void MainWindow::showPathRepairTool()
{
    struct BrokenEntry { QString uvSet; QString key; QString path; };
    const auto collectBroken = [this] {
        QVector<BrokenEntry> broken;
        const auto scan = [this, &broken](const QString& setName, const QJsonObject& set) {
            for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
                const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
                if (state.path.trimmed().isEmpty()) continue;
                if (TextureImage::resolvePath(state.path, m_textureRoot).isEmpty())
                    broken.append({setName, it.key(), state.path});
            }
        };
        for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")})
            scan(set, m_document.textureSet(set));
        const QJsonObject resources = m_document.toJson().value(QStringLiteral("resources")).toObject();
        for (auto it = resources.constBegin(); it != resources.constEnd(); ++it)
            scan(it.key(), it.value().toObject());
        return broken;
    };

    const QVector<BrokenEntry> broken = collectBroken();
    if (broken.isEmpty()) {
        QMessageBox::information(this, tr("Repair Texture Paths"),
            tr("Every authored texture path resolves against the configured sources."));
        return;
    }

    QDialog dialog(this);
    dialog.setWindowTitle(tr("Repair Texture Paths"));
    dialog.resize(860, 420);
    auto* outer = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(tr("%1 texture path(s) no longer resolve. Propose fixes by filename search or a prefix rewrite, then apply them as one undoable change.").arg(broken.size()), &dialog);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto* table = new QTreeWidget(&dialog);
    table->setHeaderLabels({tr("Input"), tr("Authored path"), tr("Proposed fix")});
    table->setRootIsDecorated(false);
    table->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    for (const BrokenEntry& entry : broken) {
        auto* item = new QTreeWidgetItem(table);
        item->setText(0, entry.uvSet + QStringLiteral(" - ") + entry.key);
        item->setText(1, entry.path);
        item->setData(0, Qt::UserRole, entry.uvSet);
        item->setData(0, Qt::UserRole + 1, entry.key);
    }
    outer->addWidget(table, 1);

    auto* actions = new QHBoxLayout();
    auto* findByName = new QPushButton(tr("Find by Filename"), &dialog);
    findByName->setToolTip(tr("Searches every configured loose folder and BA2 archive for files with the same name."));
    auto* replacePrefix = new QPushButton(tr("Replace Prefix…"), &dialog);
    replacePrefix->setToolTip(tr("Rewrites the beginning of each broken path, e.g. after renaming a mod folder."));
    actions->addWidget(findByName);
    actions->addWidget(replacePrefix);
    actions->addStretch();
    outer->addLayout(actions);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* applyButton = buttons->addButton(tr("Apply Fixes"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Cancel);
    applyButton->setEnabled(false);
    outer->addWidget(buttons);

    const auto refreshApply = [table, applyButton] {
        bool any = false;
        for (int i = 0; i < table->topLevelItemCount(); ++i)
            if (!table->topLevelItem(i)->text(2).isEmpty()) { any = true; break; }
        applyButton->setEnabled(any);
    };
    connect(findByName, &QPushButton::clicked, &dialog, [this, table, refreshApply] {
        const QVector<TextureImage::Resource> resources = TextureImage::enumerate(m_textureRoot);
        for (int i = 0; i < table->topLevelItemCount(); ++i) {
            QTreeWidgetItem* item = table->topLevelItem(i);
            const QString fileName = QFileInfo(item->text(1)).fileName();
            for (const TextureImage::Resource& resource : resources) {
                if (QFileInfo(resource.path).fileName().compare(fileName, Qt::CaseInsensitive) == 0) {
                    item->setText(2, resource.path);
                    break;
                }
            }
        }
        refreshApply();
    });
    connect(replacePrefix, &QPushButton::clicked, &dialog, [this, table, refreshApply, &dialog] {
        bool ok = false;
        const QString from = QInputDialog::getText(&dialog, tr("Replace Prefix"), tr("Path prefix to replace"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || from.isEmpty()) return;
        const QString to = QInputDialog::getText(&dialog, tr("Replace Prefix"), tr("Replacement prefix"), QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok) return;
        for (int i = 0; i < table->topLevelItemCount(); ++i) {
            QTreeWidgetItem* item = table->topLevelItem(i);
            const QString path = item->text(1);
            if (!path.startsWith(from, Qt::CaseInsensitive)) continue;
            const QString candidate = to + path.mid(from.size());
            if (!TextureImage::resolvePath(candidate, m_textureRoot).isEmpty())
                item->setText(2, candidate);
        }
        refreshApply();
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;

    QVector<std::tuple<QString, QString, QString>> fixes;
    for (int i = 0; i < table->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = table->topLevelItem(i);
        if (item->text(2).isEmpty()) continue;
        fixes.append({item->data(0, Qt::UserRole).toString(), item->data(0, Qt::UserRole + 1).toString(), item->text(2)});
    }
    if (fixes.isEmpty()) return;
    applyDocumentChange(tr("Repair %1 texture path(s)").arg(fixes.size()), [this, fixes] {
        for (const auto& [uvSet, key, newPath] : fixes) {
            Pbr::TextureSlotState state = m_document.textureSlot(uvSet, key);
            state.path = newPath;
            m_document.setTextureSlot(uvSet, key, state);
        }
    });
    rebuildWorkspace(m_currentPage);
    statusBar()->showMessage(tr("Repaired %1 texture path(s)").arg(fixes.size()), 4000);
}

void MainWindow::showBatchOperations()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Batch Operations"));
    dialog.resize(820, 520);
    auto* outer = new QVBoxLayout(&dialog);
    auto* intro = new QLabel(tr("Applies one operation to every .pbrm under a folder. Dry Run reports what would change; Apply saves atomically. Autosave sidecars are never touched."), &dialog);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto* form = new QFormLayout();
    auto* folderRow = new QWidget(&dialog);
    auto* folderLayout = new QHBoxLayout(folderRow);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    auto* folderEdit = new QLineEdit(m_recentDirectory, folderRow);
    auto* folderBrowse = new QPushButton(tr("Browse…"), folderRow);
    folderLayout->addWidget(folderEdit, 1);
    folderLayout->addWidget(folderBrowse);
    form->addRow(tr("Folder"), folderRow);
    auto* operation = new QComboBox(&dialog);
    operation->addItem(tr("Repair broken texture paths (by filename)"));
    operation->addItem(tr("Set a setting key"));
    operation->addItem(tr("Re-save (normalize legacy fields)"));
    operation->addItem(tr("Extract legacy surface states to definitions JSON"));
    operation->addItem(tr("Strip legacy surface state data"));
    form->addRow(tr("Operation"), operation);
    auto* sectionEdit = new QLineEdit(&dialog);
    sectionEdit->setPlaceholderText(tr("e.g. Shading/Core"));
    auto* keyEdit = new QLineEdit(&dialog);
    keyEdit->setPlaceholderText(tr("e.g. specularAa"));
    auto* valueEdit = new QLineEdit(&dialog);
    valueEdit->setPlaceholderText(tr("true, false, a number, or text"));
    form->addRow(tr("Section"), sectionEdit);
    form->addRow(tr("Key"), keyEdit);
    form->addRow(tr("Value"), valueEdit);
    outer->addLayout(form);
    auto* report = new QPlainTextEdit(&dialog);
    report->setReadOnly(true);
    outer->addWidget(report, 1);
    auto* buttons = new QDialogButtonBox(&dialog);
    auto* dryRunButton = buttons->addButton(tr("Dry Run"), QDialogButtonBox::ActionRole);
    auto* applyButton = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Close);
    outer->addWidget(buttons);

    const auto updateFieldState = [operation, sectionEdit, keyEdit, valueEdit] {
        const bool settingOp = operation->currentIndex() == 1;
        sectionEdit->setEnabled(settingOp);
        keyEdit->setEnabled(settingOp);
        valueEdit->setEnabled(settingOp);
    };
    updateFieldState();
    connect(operation, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [updateFieldState](int) { updateFieldState(); });
    connect(folderBrowse, &QPushButton::clicked, &dialog, [&dialog, folderEdit] {
        const QString folder = QFileDialog::getExistingDirectory(&dialog, tr("Choose material folder"), folderEdit->text());
        if (!folder.isEmpty()) folderEdit->setText(folder);
    });

    const auto runBatch = [this, folderEdit, operation, sectionEdit, keyEdit, valueEdit, report](bool apply) {
        report->clear();
        QStringList files;
        QDirIterator it(folderEdit->text().trimmed(), {QStringLiteral("*.pbrm")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) files.append(it.next());
        if (files.isEmpty()) { report->appendPlainText(tr("No .pbrm files found.")); return; }

        QVector<TextureImage::Resource> resources;
        if (operation->currentIndex() == 0) resources = TextureImage::enumerate(m_textureRoot);
        QJsonValue settingValue;
        if (operation->currentIndex() == 1) {
            const QString raw = valueEdit->text().trimmed();
            bool isNumber = false;
            const double number = raw.toDouble(&isNumber);
            if (raw.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) settingValue = true;
            else if (raw.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) settingValue = false;
            else if (isNumber) settingValue = number;
            else settingValue = raw;
            if (sectionEdit->text().trimmed().isEmpty() || keyEdit->text().trimmed().isEmpty()) {
                report->appendPlainText(tr("Section and key are required for the setting operation."));
                return;
            }
        }

        int changed = 0, failed = 0;
        for (const QString& file : files) {
            Pbr::MaterialDocument document;
            QString error;
            if (!document.load(file, &error)) {
                report->appendPlainText(tr("%1: load failed: %2").arg(file, error));
                ++failed;
                continue;
            }
            const QJsonObject before = document.toJson();
            QStringList notes;
            if (operation->currentIndex() == 0) {
                for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
                    const QJsonObject set = document.textureSet(setName);
                    for (auto slotIt = set.constBegin(); slotIt != set.constEnd(); ++slotIt) {
                        auto state = Pbr::TextureSlotState::fromJson(slotIt.value().toObject());
                        if (state.path.trimmed().isEmpty()) continue;
                        if (!TextureImage::resolvePath(state.path, m_textureRoot).isEmpty()) continue;
                        const QString fileName = QFileInfo(state.path).fileName();
                        for (const TextureImage::Resource& resource : resources) {
                            if (QFileInfo(resource.path).fileName().compare(fileName, Qt::CaseInsensitive) != 0) continue;
                            notes << tr("%1/%2: %3 -> %4").arg(setName, slotIt.key(), state.path, resource.path);
                            state.path = resource.path;
                            document.setTextureSlot(setName, slotIt.key(), state);
                            break;
                        }
                    }
                }
            } else if (operation->currentIndex() == 1) {
                document.setSetting(sectionEdit->text().trimmed(), keyEdit->text().trimmed(), settingValue);
            } else if (operation->currentIndex() == 3) {
                // Extract: materialize this material's legacy per-material
                // states as a standalone definitions JSON beside the file, so
                // the authored tuning survives the strip.
                if (Pbr::hasLegacySurfaceStateGroups(document)) {
                    const QFileInfo info(file);
                    const QString target = info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".SurfaceStates.json");
                    const int stateCount = Pbr::resolveSurfaceStates(document).size();
                    if (apply) {
                        if (Pbr::extractLegacyStates(document, target, &error))
                            notes << tr("extracted %1 state(s) to %2").arg(stateCount).arg(target);
                        else
                            notes << tr("extraction FAILED: %1").arg(error);
                    } else {
                        notes << tr("would extract %1 state(s) to %2").arg(stateCount).arg(target);
                    }
                }
            } else if (operation->currentIndex() == 4) {
                // Strip: remove legacy state groups, retired response slots,
                // and retired layer-mask keys. Constants were already folded
                // into their v5 homes by the load-time migration.
                const int removed = Pbr::stripLegacySurfaceData(document);
                if (removed > 0) notes << tr("stripped %1 legacy surface item(s)").arg(removed);
            }
            const bool wouldChange = document.toJson() != before;
            // Extraction writes a sidecar JSON, never the material itself.
            const bool reportOnly = operation->currentIndex() == 3;
            if (reportOnly && notes.isEmpty()) continue;
            if (!reportOnly && !wouldChange && operation->currentIndex() != 2) continue;
            ++changed;
            if (apply && !reportOnly) {
                if (!document.save(file, &error)) {
                    report->appendPlainText(tr("%1: save failed: %2").arg(file, error));
                    ++failed; --changed;
                    continue;
                }
            }
            report->appendPlainText((apply ? tr("%1: updated") : tr("%1: would update")).arg(file)
                + (notes.isEmpty() ? QString() : QStringLiteral("\n  ") + notes.join(QStringLiteral("\n  "))));
        }
        report->appendPlainText(tr("— %1 file(s) scanned, %2 %3, %4 failed")
            .arg(files.size()).arg(changed).arg(apply ? tr("updated") : tr("would update")).arg(failed));
        if (apply && m_document.fileName().isEmpty() == false && files.contains(QDir::toNativeSeparators(m_document.fileName())))
            openFile(m_document.fileName());
    };
    connect(dryRunButton, &QPushButton::clicked, &dialog, [runBatch] { runBatch(false); });
    connect(applyButton, &QPushButton::clicked, &dialog, [runBatch] { runBatch(true); });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
}

void MainWindow::applyAutosaveSettings()
{
    QSettings settings;
    const bool enabled = settings.value(QStringLiteral("Interface/autosaveEnabled"), false).toBool();
    const int minutes = qBound(1, settings.value(QStringLiteral("Interface/autosaveMinutes"), 3).toInt(), 60);
    if (enabled) {
        m_autosaveTimer->start(minutes * 60 * 1000);
    } else {
        m_autosaveTimer->stop();
    }
}

void MainWindow::performAutosave()
{
    // Recovery snapshot beside the material; never touches the real file.
    if (!m_document.modified() || m_document.fileName().isEmpty()) return;
    const QString sidecar = autosaveFileName(m_document.fileName());
    QString error;
    if (m_document.save(sidecar, &error))
        statusBar()->showMessage(tr("Autosaved recovery snapshot"), 2000);
}

void MainWindow::setAdvancedInterface(bool enabled)
{
    if (m_advancedInterface == enabled) return;
    m_advancedInterface = enabled;
    QSettings().setValue(QStringLiteral("Interface/advanced"), enabled);
    const QString page = (!enabled && m_currentPage == QStringLiteral("Advanced"))
        ? QStringLiteral("Overview") : m_currentPage;
    rebuildWorkspace(page);
}

void MainWindow::setCurrentTextureCardsExpanded(bool expanded)
{
    QWidget* page = m_pages->currentWidget();
    if (!page) return;
    for (TextureSlotWidget* card : page->findChildren<TextureSlotWidget*>())
        card->setExpanded(expanded);
    for (OpenPbrInputCard* card : page->findChildren<OpenPbrInputCard*>())
        card->setExpanded(expanded);
    statusBar()->showMessage(expanded ? tr("Texture cards expanded") : tr("Texture cards collapsed"), 1800);
}

void MainWindow::rebuildWorkspace(const QString& preferredPage)
{
    // Rebuilding tears every page down; remember each page's active sub-tab
    // and scroll offset so toggles and undo steps do not bounce the user.
    QHash<QString, int> tabIndices;
    QHash<QString, int> scrollOffsets;
    for (auto it = m_pageByName.cbegin(); it != m_pageByName.cend(); ++it) {
        QWidget* scope = it.value();
        if (auto* tabs = qobject_cast<QTabWidget*>(scope)) {
            tabIndices.insert(it.key(), tabs->currentIndex());
            scope = tabs->currentWidget();
        }
        if (scope) {
            if (auto* scroll = scope->findChild<QScrollArea*>())
                scrollOffsets.insert(it.key(), scroll->verticalScrollBar()->value());
        }
    }

    while (m_pages->count() > 0) {
        QWidget* page = m_pages->widget(0);
        m_pages->removeWidget(page);
        page->deleteLater();
    }
    m_pageByName.clear();
    m_pageFactories.clear();
    m_searchIndexDirty = true;

    const auto registerPage = [this](const QString& name, std::function<QWidget*()> factory) {
        m_pageFactories.insert(name, std::move(factory));
    };
    registerPage(QStringLiteral("Overview"), [this] { return createOverviewPage(); });
    registerPage(QStringLiteral("Header"), [this] { return createHeaderPage(); });
    const Pbr::ShaderMode mode = m_document.shaderMode();
    const bool landscape = mode == Pbr::ShaderMode::LandscapeSurface;
    if (!landscape) {
        registerPage(QStringLiteral("Primary UV Textures"), [this] { return createUvPage(QStringLiteral("UV0")); });
        registerPage(QStringLiteral("Secondary UV Textures"), [this] { return createUvPage(QStringLiteral("UV1")); });
        registerPage(QStringLiteral("Tertiary UV Textures"), [this] { return createUvPage(QStringLiteral("UV2")); });
    }
    const bool specializedMaterial = mode == Pbr::ShaderMode::GlassSurface
        || mode == Pbr::ShaderMode::WaterSurface
        || mode == Pbr::ShaderMode::UnlitEffect
        || mode == Pbr::ShaderMode::SimpleLitEffect
        || mode == Pbr::ShaderMode::PhysicallyLitEffect
        || mode == Pbr::ShaderMode::AllFeatures;
    if (specializedMaterial)
        registerPage(QStringLiteral("Material"), [this] { return createMaterialPage(); });

    const bool all = mode == Pbr::ShaderMode::AllFeatures;
    if (all) registerPage(QStringLiteral("Vegetation"), [this] { return createVegetationPage(); });
    if (mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect || mode == Pbr::ShaderMode::PhysicallyLitEffect || all)
        registerPage(QStringLiteral("Particles"), [this] { return createParticlesPage(); });
    if (landscape || all) registerPage(QStringLiteral("Landscape"), [this] { return createLandscapePage(); });
    registerPage(QStringLiteral("Advanced"), [this] { return createAdvancedPage(); });

    // Compiled .pbrm files are read-only: grey out all authoring controls (while
    // leaving QScrollArea/QTabWidget enabled for inspection) and show the banner
    // prompting the user to decompile to .pbrmsrc first.
    const bool readOnly = isCompiledReadOnly();
    if (readOnly)
        registerPage(QStringLiteral("Compiled Maps"), [this] { return createCompiledMapsPage(); });
    if (m_compiledBanner) m_compiledBanner->setVisible(readOnly);
    if (m_compileButton) {
        m_compileButton->setObjectName(readOnly ? QStringLiteral("DecompileButton") : QStringLiteral("CompileButton"));
        m_compileButton->style()->unpolish(m_compileButton);
        m_compileButton->style()->polish(m_compileButton);
        m_compileButton->setText(readOnly ? tr("Decompile…") : tr("Compile"));
        m_compileButton->setToolTip(readOnly
            ? tr("Decompile this compiled .pbrm into an editable .pbrmsrc and unpacked PNG textures.")
            : tr("Quick compile using saved target & packing defaults (Ctrl+B)."));
    }
    if (m_compileDropButton)
        m_compileDropButton->setVisible(!readOnly);

    rebuildNavigation();
    ensurePageMaterialized(QStringLiteral("Overview"));
    const QString fallback = landscape ? QStringLiteral("Landscape") : QStringLiteral("Overview");
    showPage(m_pageFactories.contains(preferredPage) ? preferredPage : fallback);
    for (auto it = tabIndices.cbegin(); it != tabIndices.cend(); ++it) {
        if (auto* tabs = qobject_cast<QTabWidget*>(m_pageByName.value(it.key(), nullptr))) {
            if (tabs->count() > 0)
                tabs->setCurrentIndex(std::clamp(it.value(), 0, tabs->count() - 1));
        }
    }
    filterCurrentPage(m_search->text());
    m_preview->setMaterial(m_document);
    updateTextureWatcher();
    for (auto it = scrollOffsets.cbegin(); it != scrollOffsets.cend(); ++it) {
        QWidget* scope = m_pageByName.value(it.key(), nullptr);
        if (auto* tabs = qobject_cast<QTabWidget*>(scope))
            scope = tabs->currentWidget();
        if (!scope) continue;
        if (auto* scroll = scope->findChild<QScrollArea*>()) {
            // Restore after the layout settles so ranges are final.
            const int offset = it.value();
            QTimer::singleShot(0, scroll, [scroll, offset] { scroll->verticalScrollBar()->setValue(offset); });
        }
    }
}

void MainWindow::updateTextureWatcher()
{
    QSet<QString> wanted;
    const auto collect = [this, &wanted](const QJsonObject& set) {
        const auto watchPath = [this, &wanted](const QString& path) {
            if (path.trimmed().isEmpty()) return;
            const QString resolved = TextureImage::resolvePath(path, m_textureRoot);
            // Only loose files can change under us; BA2 entries resolve elsewhere.
            if (!resolved.isEmpty() && QFileInfo::exists(resolved))
                wanted.insert(QDir::cleanPath(resolved));
        };
        for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
            const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
            watchPath(state.path);
            for (const char* swapKey : {"swapR", "swapG", "swapB", "swapA"}) {
                const QString swapPath = state.values.value(QLatin1String(swapKey)).toObject().value(QStringLiteral("path")).toString();
                watchPath(swapPath);
            }
        }
    };
    for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")})
        collect(m_document.textureSet(set));
    const QJsonObject resources = m_document.toJson().value(QStringLiteral("resources")).toObject();
    for (auto it = resources.constBegin(); it != resources.constEnd(); ++it)
        collect(it.value().toObject());

    const QStringList watched = m_textureWatcher->files();
    if (!watched.isEmpty()) m_textureWatcher->removePaths(watched);
    if (!wanted.isEmpty()) m_textureWatcher->addPaths(QStringList(wanted.cbegin(), wanted.cend()));
}

void MainWindow::handleWatchedTextureChanged(const QString& absolutePath)
{
    m_pendingTextureReloads.insert(absolutePath);
    // Replace-by-rename drops the watch; re-arm once the new file exists.
    if (QFileInfo::exists(absolutePath) && !m_textureWatcher->files().contains(absolutePath))
        m_textureWatcher->addPath(absolutePath);
    m_textureReloadTimer->start();
}

void MainWindow::updateBrowserWatcher()
{
    if (!m_browserWatcher) return;
    const QStringList existing = m_browserWatcher->directories();
    if (!existing.isEmpty()) m_browserWatcher->removePaths(existing);
    if (m_browserRoot.isEmpty() || !QDir(m_browserRoot).exists()) return;

    QStringList dirs{QDir::cleanPath(m_browserRoot)};
    constexpr int kMaxWatchedDirs = 512;
    QDirIterator it(m_browserRoot, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && dirs.size() < kMaxWatchedDirs)
        dirs.append(QDir::cleanPath(it.next()));
    m_browserWatcher->addPaths(dirs);
}

void MainWindow::rebuildMaterialBrowser()
{
    if (!m_materialBrowser) return;

    // Preserve expanded folders, selection, current item, and scroll offset across auto-reloads.
    QSet<QString> expandedPaths;
    QSet<QString> selectedPaths;
    QString currentPath;
    const int scrollVal = m_materialBrowser->verticalScrollBar() ? m_materialBrowser->verticalScrollBar()->value() : 0;
    const bool hadItems = m_materialBrowser->topLevelItemCount() > 0;
    if (hadItems) {
        if (QTreeWidgetItem* cur = m_materialBrowser->currentItem())
            currentPath = cur->data(0, Qt::UserRole).toString();
        for (QTreeWidgetItem* sel : m_materialBrowser->selectedItems()) {
            const QString p = sel->data(0, Qt::UserRole).toString();
            if (!p.isEmpty()) selectedPaths.insert(p);
        }
        std::function<void(QTreeWidgetItem*)> collectExpanded = [&](QTreeWidgetItem* item) {
            if (!item) return;
            if (item->isExpanded()) {
                const QString p = item->data(0, Qt::UserRole).toString();
                if (!p.isEmpty()) expandedPaths.insert(p);
            }
            for (int i = 0; i < item->childCount(); ++i) collectExpanded(item->child(i));
        };
        for (int i = 0; i < m_materialBrowser->topLevelItemCount(); ++i)
            collectExpanded(m_materialBrowser->topLevelItem(i));
    }

    m_materialBrowser->clear();
    if (m_browserRoot.isEmpty() || !QDir(m_browserRoot).exists()) {
        if (m_browserRootLabel) m_browserRootLabel->setText(tr("No workspace folder selected"));
        updateBrowserWatcher();
        return;
    }
    if (m_browserRootLabel) {
        m_browserRootLabel->setText(QDir::toNativeSeparators(m_browserRoot));
        m_browserRootLabel->setToolTip(QDir::toNativeSeparators(m_browserRoot));
    }
    const QString filter = m_browserFilter ? m_browserFilter->text().trimmed() : QString();
    const QDir rootDir(m_browserRoot);

    QHash<QString, QTreeWidgetItem*> folderNodes;
    auto ensureFolderNode = [&](const QString& relDir) -> QTreeWidgetItem* {
        if (relDir.isEmpty() || relDir == QLatin1String(".")) return nullptr;
        if (auto* existing = folderNodes.value(relDir, nullptr)) return existing;
        const QStringList parts = relDir.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        QString accum;
        QTreeWidgetItem* parent = nullptr;
        for (const QString& part : parts) {
            accum = accum.isEmpty() ? part : (accum + QLatin1Char('/') + part);
            if (auto* found = folderNodes.value(accum, nullptr)) {
                parent = found;
                continue;
            }
            auto* node = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_materialBrowser);
            node->setText(0, part);
            node->setData(0, Qt::UserRole, rootDir.filePath(accum));
            node->setForeground(0, QColor(0xa6, 0xae, 0xbc));
            folderNodes.insert(accum, node);
            parent = node;
        }
        return parent;
    };

    QDirIterator it(m_browserRoot, {QStringLiteral("*.pbrmsrc"), QStringLiteral("*.pbrm")},
                    QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
    QStringList files;
    while (it.hasNext()) {
        const QString f = it.next();
        if (!filter.isEmpty() && !QFileInfo(f).fileName().contains(filter, Qt::CaseInsensitive)
            && !rootDir.relativeFilePath(f).contains(filter, Qt::CaseInsensitive))
            continue;
        files.append(f);
    }
    files.sort(Qt::CaseInsensitive);

    QTreeWidgetItem* restoredCurrent = nullptr;
    for (const QString& full : files) {
        const QString rel = QDir::fromNativeSeparators(rootDir.relativeFilePath(full));
        const QString relDir = QFileInfo(rel).path();
        QTreeWidgetItem* parent = ensureFolderNode(relDir);
        auto* leaf = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(m_materialBrowser);
        const QString name = QFileInfo(full).fileName();
        leaf->setText(0, name);
        leaf->setToolTip(0, QDir::toNativeSeparators(full));
        leaf->setData(0, Qt::UserRole, full);
        const bool isSrc = name.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
        leaf->setForeground(0, isSrc ? QColor(0xe6, 0xe9, 0xef) : QColor(0xd4, 0xa8, 0x62));
        if (selectedPaths.contains(full)) leaf->setSelected(true);
        if (full == currentPath) restoredCurrent = leaf;
    }

    if (!filter.isEmpty()) {
        m_materialBrowser->expandAll();
    } else if (hadItems) {
        for (auto itNode = folderNodes.cbegin(); itNode != folderNodes.cend(); ++itNode) {
            const QString p = itNode.value()->data(0, Qt::UserRole).toString();
            if (expandedPaths.contains(p)) itNode.value()->setExpanded(true);
            if (selectedPaths.contains(p)) itNode.value()->setSelected(true);
            if (p == currentPath) restoredCurrent = itNode.value();
        }
    } else if (m_materialBrowser->topLevelItemCount() <= 8) {
        for (int i = 0; i < m_materialBrowser->topLevelItemCount(); ++i)
            m_materialBrowser->topLevelItem(i)->setExpanded(true);
    }

    if (restoredCurrent)
        m_materialBrowser->setCurrentItem(restoredCurrent, 0, QItemSelectionModel::NoUpdate);
    if (hadItems && m_materialBrowser->verticalScrollBar())
        m_materialBrowser->verticalScrollBar()->setValue(scrollVal);

    updateBrowserWatcher();
}

void MainWindow::rebuildNavigation()
{
    QSignalBlocker navigationBlock(m_navigation);
    m_navigation->clear();
    addNavigationSection(tr("WORKSPACE"));
    addNavigationPage(QStringLiteral("Overview"));
    addNavigationPage(QStringLiteral("Header"));
    if (m_pageFactories.contains(QStringLiteral("Primary UV Textures"))) {
        addNavigationSection(tr("TEXTURES"));
        addNavigationPage(QStringLiteral("Primary UV Textures"));
        addUvLayerToggleItem(QStringLiteral("Secondary"), m_document.secondaryUvEnabled(),
            [this](bool checked) { m_document.setSecondaryUvEnabled(checked); });
        addUvLayerToggleItem(QStringLiteral("Tertiary"), m_document.tertiaryUvEnabled(),
            [this](bool checked) { m_document.setTertiaryUvEnabled(checked); });
    }
    const bool hasMaterialSection = m_pageFactories.contains(QStringLiteral("Material"))
        || m_pageFactories.contains(QStringLiteral("Particles"))
        || m_pageFactories.contains(QStringLiteral("Vegetation"))
        || m_pageFactories.contains(QStringLiteral("Landscape"));
    if (hasMaterialSection) {
        addNavigationSection(tr("MATERIAL"));
        if (m_pageFactories.contains(QStringLiteral("Material")))
            addNavigationPage(QStringLiteral("Material"));
        for (const QString& name : {QStringLiteral("Particles"), QStringLiteral("Vegetation"), QStringLiteral("Landscape")})
            if (m_pageFactories.contains(name)) addNavigationPage(name);
    }

    // Populate the horizontal navigation bar above the search box.
    if (m_navBarLayout) {
        m_navButtons.clear();
        while (QLayoutItem* li = m_navBarLayout->takeAt(0)) {
            if (QWidget* w = li->widget()) w->deleteLater();
            delete li;
        }
        auto addNavBtn = [this](const QString& pageName, const QString& label) {
            auto* btn = new QToolButton(m_navBar);
            btn->setObjectName(QStringLiteral("NavBarButton"));
            btn->setText(label);
            btn->setCheckable(true);
            btn->setChecked(pageName == m_currentPage);
            connect(btn, &QToolButton::clicked, this, [this, pageName] { showPage(pageName); });
            m_navBarLayout->addWidget(btn);
            m_navButtons.insert(pageName, btn);
        };
        auto addUvLayerBtn = [this](const QString& layerName, bool enabled) {
            const QString pageName = layerName + QStringLiteral(" UV Textures");
            auto* btn = new QToolButton(m_navBar);
            btn->setObjectName(QStringLiteral("NavBarButton"));
            btn->setText(layerName + QStringLiteral(" UV"));
            btn->setCheckable(true);
            btn->setChecked(pageName == m_currentPage);
            if (!enabled) btn->setProperty("inactiveLayer", true);
            connect(btn, &QToolButton::clicked, this, [this, pageName] { showPage(pageName); });
            m_navBarLayout->addWidget(btn);
            m_navButtons.insert(pageName, btn);
        };

        addNavBtn(QStringLiteral("Overview"), tr("Overview"));
        addNavBtn(QStringLiteral("Header"), tr("Header"));
        if (m_pageFactories.contains(QStringLiteral("Primary UV Textures"))) {
            addNavBtn(QStringLiteral("Primary UV Textures"), tr("Primary UV"));
            addUvLayerBtn(QStringLiteral("Secondary"), m_document.secondaryUvEnabled());
            addUvLayerBtn(QStringLiteral("Tertiary"), m_document.tertiaryUvEnabled());
        }
        if (m_pageFactories.contains(QStringLiteral("Compiled Maps")))
            addNavBtn(QStringLiteral("Compiled Maps"), tr("Compiled Maps"));
        if (hasMaterialSection) {
            if (m_pageFactories.contains(QStringLiteral("Material")))
                addNavBtn(QStringLiteral("Material"), tr("Material"));
            for (const QString& name : {QStringLiteral("Particles"), QStringLiteral("Vegetation"), QStringLiteral("Landscape")})
                if (m_pageFactories.contains(name)) addNavBtn(name, name);
        }
        m_navBarLayout->addStretch(1);
    }
}

void MainWindow::addUvLayerToggleItem(const QString& layerName, bool layerEnabled, const std::function<void(bool)>& setLayerEnabled)
{
    const QString pageName = layerName + QStringLiteral(" UV Textures");
    auto* item = new QListWidgetItem(pageName, m_navigation);
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setData(Qt::UserRole, true);
    item->setData(Qt::UserRole + 2, pageName);
    item->setData(Qt::UserRole + 4, m_navigationSection);
    item->setHidden(QSettings().value(QStringLiteral("Interface/collapsedNavigationSections")).toStringList().contains(m_navigationSection));
    item->setToolTip(layerEnabled
        ? tr("%1 UV is enabled and will be stored as an active material layer.").arg(layerName)
        : tr("%1 UV is disabled. Check this box to activate it; authored settings remain accessible.").arg(layerName));

    auto* row = new QWidget(m_navigation);
    row->setStyleSheet(QStringLiteral("background: transparent;"));
    auto* rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(7, 0, 5, 0);
    rowLayout->setSpacing(6);
    auto* enabled = new QCheckBox(row);
    enabled->setChecked(layerEnabled);
    enabled->setEnabled(!isCompiledReadOnly());
    enabled->setToolTip(item->toolTip());
    auto* label = new QLabel(pageName, row);
    label->setStyleSheet(layerEnabled
        ? QStringLiteral("color: #e6e8eb; background: transparent;")
        : QStringLiteral("color: #777c84; background: transparent;"));
    rowLayout->addWidget(enabled);
    rowLayout->addWidget(label, 1);
    item->setSizeHint(QSize(0, 28));
    m_navigation->setItemWidget(item, row);
    item->setText(QString());
    connect(enabled, &QCheckBox::toggled, this, [this, item, label, layerName, pageName, setLayerEnabled](bool checked) {
        applyDocumentChange(tr("Toggle %1 UV").arg(layerName), [setLayerEnabled, checked] { setLayerEnabled(checked); });
        label->setStyleSheet(checked
            ? QStringLiteral("color: #e6e8eb; background: transparent;")
            : QStringLiteral("color: #777c84; background: transparent;"));
        item->setToolTip(checked
            ? tr("%1 UV is enabled and will be stored as an active material layer.").arg(layerName)
            : tr("%1 UV is disabled. Its authored settings are preserved but the layer is inactive.").arg(layerName));
        updateWindowTitle();
        QTimer::singleShot(0, this, [this, pageName] { rebuildWorkspace(pageName); });
    });
}

void MainWindow::addNavigationSection(const QString& title)
{
    m_navigationSection = title;
    const QStringList collapsed = QSettings().value(QStringLiteral("Interface/collapsedNavigationSections")).toStringList();
    const bool isCollapsed = collapsed.contains(title);
    auto* item = new QListWidgetItem(title, m_navigation);
    item->setIcon(disclosureArrowIcon(!isCollapsed, 12, QColor(168, 174, 181)));
    item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    item->setData(Qt::UserRole + 3, true);
    item->setData(Qt::UserRole + 4, title);
    item->setToolTip(tr("Click to expand or collapse this sidebar group."));
    item->setForeground(QColor(168, 174, 181));
    QFont font = item->font(); font.setBold(true); font.setPointSizeF(8.0); item->setFont(font);
}

void MainWindow::addNavigationPage(const QString& title)
{
    QString display = title;
    auto* item = new QListWidgetItem(display, m_navigation);
    item->setData(Qt::UserRole, true);
    item->setData(Qt::UserRole + 2, title);
    item->setData(Qt::UserRole + 4, m_navigationSection);
    item->setToolTip(tr("Open the %1 settings page.").arg(title));
    const QStringList collapsed = QSettings().value(QStringLiteral("Interface/collapsedNavigationSections")).toStringList();
    item->setHidden(collapsed.contains(m_navigationSection));
    if (title == QStringLiteral("Overview")) {
        const int severity = validationSeverity();
        if (severity > 0) {
            item->setText(title + (severity > 1 ? QStringLiteral("   ●") : QStringLiteral("   ●")));
            item->setForeground(severity > 1 ? QColor(255, 132, 132) : QColor(255, 181, 74));
            item->setToolTip(severity > 1 ? tr("Open Overview — validation has blocking errors.") : tr("Open Overview — validation has warnings."));
        }
    }
}

void MainWindow::toggleNavigationSection(QListWidgetItem* item)
{
    const QString section = item->data(Qt::UserRole + 4).toString();
    QStringList collapsed = QSettings().value(QStringLiteral("Interface/collapsedNavigationSections")).toStringList();
    if (collapsed.contains(section)) collapsed.removeAll(section); else collapsed.append(section);
    QSettings().setValue(QStringLiteral("Interface/collapsedNavigationSections"), collapsed);
    rebuildNavigation();
    showPage(m_currentPage);
}

int MainWindow::validationSeverity() const
{
    int severity = (TextureImage::searchRoots(m_textureRoot).isEmpty() && TextureImage::archivePaths().isEmpty()) ? 1 : 0;
    const auto inspectSet = [this, &severity](const QJsonObject& set) {
        for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
            const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
            if (state.enabled && !state.path.trimmed().isEmpty() && TextureImage::resolvePath(state.path, m_textureRoot).isEmpty()) severity = 2;
        }
    };
    inspectSet(m_document.textureSet(QStringLiteral("UV0")));
    if (m_document.secondaryUvEnabled()) inspectSet(m_document.textureSet(QStringLiteral("UV1")));
    if (m_document.tertiaryUvEnabled()) inspectSet(m_document.textureSet(QStringLiteral("UV2")));
    const QJsonObject resources = m_document.toJson().value(QStringLiteral("resources")).toObject();
    for (auto it = resources.constBegin(); it != resources.constEnd(); ++it) inspectSet(it.value().toObject());
    return severity;
}

void MainWindow::applyReadOnlyToPage(const QString& name, QWidget* page)
{
    if (!page || !isCompiledReadOnly()
        || name == QLatin1String("Overview")
        || name == QLatin1String("Compiled Maps")
        || name == QLatin1String("Hotspots"))
        return;
    // Disable editing widgets while keeping card thumbnails (inspectOnly) and
    // disclosure/collapse buttons interactive so users can inspect maps and fold cards.
    auto disableEditors = [](QWidget* root) {
        if (!root) return;
        for (QLineEdit* w : root->findChildren<QLineEdit*>()) w->setEnabled(false);
        for (QComboBox* w : root->findChildren<QComboBox*>()) w->setEnabled(false);
        for (QAbstractSpinBox* w : root->findChildren<QAbstractSpinBox*>()) w->setEnabled(false);
        for (QCheckBox* w : root->findChildren<QCheckBox*>()) {
            if (w->property("inspectOnly").toBool()) continue;
            w->setEnabled(false);
        }
        for (ColorRampWidget* w : root->findChildren<ColorRampWidget*>()) w->setEnabled(false);
        for (QPushButton* w : root->findChildren<QPushButton*>()) {
            if (w->property("inspectOnly").toBool()) continue;
            w->setEnabled(false);
        }
        for (QToolButton* w : root->findChildren<QToolButton*>()) {
            if (w->property("inspectOnly").toBool()
                || w->objectName() == QLatin1String("DisclosureButton"))
                continue;
            w->setEnabled(false);
        }
    };
    if (auto* directScroll = qobject_cast<QScrollArea*>(page))
        disableEditors(directScroll->widget());
    for (QScrollArea* scroll : page->findChildren<QScrollArea*>())
        disableEditors(scroll->widget());
}

QWidget* MainWindow::ensurePageMaterialized(const QString& title)
{
    if (QWidget* existing = m_pageByName.value(title, nullptr)) return existing;
    auto it = m_pageFactories.constFind(title);
    if (it == m_pageFactories.cend() || !it.value()) return nullptr;
    QWidget* page = it.value()();
    if (!page) return nullptr;
    m_pageByName.insert(title, page);
    m_pages->addWidget(page);
    applyReadOnlyToPage(title, page);
    return page;
}

void MainWindow::ensureAllPagesMaterialized()
{
    for (auto it = m_pageFactories.cbegin(); it != m_pageFactories.cend(); ++it)
        ensurePageMaterialized(it.key());
}

void MainWindow::showPage(const QString& title)
{
    QWidget* page = ensurePageMaterialized(title);
    if (!page) return;
    m_currentPage = title;
    m_pages->setCurrentWidget(page);
    for (int i = 0; i < m_navigation->count(); ++i) {
        QListWidgetItem* item = m_navigation->item(i);
        const QString pageName = item->data(Qt::UserRole + 2).toString().isEmpty()
            ? item->text() : item->data(Qt::UserRole + 2).toString();
        if (item->data(Qt::UserRole).toBool() && pageName == title) {
            m_navigation->setCurrentItem(item);
            break;
        }
    }
    for (auto it = m_navButtons.cbegin(); it != m_navButtons.cend(); ++it) {
        if (it.value()) it.value()->setChecked(it.key() == title);
    }
    filterCurrentPage(m_search->text());
}

void MainWindow::filterCurrentPage(const QString& text)
{
    const QString query = text.trimmed();
    if (!query.isEmpty() && m_searchIndexDirty) {
        ensureAllPagesMaterialized();
        refreshSearchIndex();
        m_searchIndexDirty = false;
    }
    QWidget* page = m_pages->currentWidget();
    if (!page) return;
    for (QFrame* card : page->findChildren<QFrame*>(QStringLiteral("Card"), Qt::FindChildrenRecursively)) {
        const QString searchable = card->property("searchText").toString() + QStringLiteral(" ") + card->toolTip();
        card->setVisible(query.isEmpty() || searchable.contains(query, Qt::CaseInsensitive));
    }
    if (!query.isEmpty()) {
        if (auto* tabs = qobject_cast<QTabWidget*>(page)) {
            auto hasVisibleCard = [](QWidget* tabPage) {
                if (!tabPage) return false;
                for (QFrame* card : tabPage->findChildren<QFrame*>(QStringLiteral("Card"), Qt::FindChildrenRecursively))
                    if (!card->isHidden()) return true;
                return false;
            };
            if (!hasVisibleCard(tabs->currentWidget())) {
                for (int i = 0; i < tabs->count(); ++i) {
                    if (hasVisibleCard(tabs->widget(i))) {
                        tabs->setCurrentIndex(i);
                        break;
                    }
                }
            }
        }
    }
}

void MainWindow::refreshSearchIndex()
{
    m_searchTargets.clear();
    QStringList entries;
    for (auto pageIt = m_pageByName.cbegin(); pageIt != m_pageByName.cend(); ++pageIt) {
        const QString pageName = pageIt.key();
        const auto cards = pageIt.value()->findChildren<QFrame*>(QStringLiteral("Card"), Qt::FindChildrenRecursively);
        for (QFrame* card : cards) {
            QString title;
            const auto headings = card->findChildren<QLabel*>(QStringLiteral("SectionTitle"), Qt::FindChildrenRecursively);
            if (!headings.isEmpty()) title = headings.first()->text();
            if (title.isEmpty()) title = pageName;
            QString display = pageName + QStringLiteral(" › ") + title;
            int suffix = 2;
            while (m_searchTargets.contains(display))
                display = pageName + QStringLiteral(" › ") + title + QStringLiteral(" (%1)").arg(suffix++);
            const QString query = title + QStringLiteral(" ") + card->property("searchText").toString();
            m_searchTargets.insert(display, qMakePair(pageName, query));
            entries.append(display);
        }
    }
    entries.sort(Qt::CaseInsensitive);
    m_searchCompleter->setModel(new QStringListModel(entries, m_searchCompleter));
}

void MainWindow::openSearchResult(const QString& displayText)
{
    const auto target = m_searchTargets.value(displayText);
    if (target.first.isEmpty()) return;
    showPage(target.first);
    const QString focused = displayText.section(QStringLiteral(" › "), 1, 1).section(QStringLiteral(" ("), 0, 0);
    m_search->setText(focused);
    m_search->selectAll();
}

void MainWindow::applyDocumentChange(const QString& description, const std::function<void()>& mutation)
{
    const Pbr::MaterialDocument before = m_document;
    mutation();
    const Pbr::MaterialDocument after = m_document;
    if (before.toJson() == after.toJson()) return;
    m_undoStack->push(new DocumentCommand(description, before, after,
        [this](const Pbr::MaterialDocument& document) { restoreDocument(document); }));
    m_preview->setMaterial(m_document);
    updateWindowTitle();
}

void MainWindow::restoreDocument(const Pbr::MaterialDocument& document)
{
    const QString page = m_currentPage;
    m_document = document;
    rebuildWorkspace(page);
    updateWindowTitle();
}

void MainWindow::copyUvLayer(const QString& uvSet)
{
    QJsonObject settings;
    settings.insert(QStringLiteral("coordinates"), m_document.settingGroup(uvSet));
    settings.insert(QStringLiteral("animation"), m_document.settingGroup(uvSet + QStringLiteral("/Animation")));
    if (uvSet == QStringLiteral("UV1") || uvSet == QStringLiteral("UV2"))
        settings.insert(QStringLiteral("composition"), m_document.settingGroup(uvSet + QStringLiteral("/Composition")));
    QJsonObject payload{
        {QStringLiteral("schema"), QStringLiteral("FO4.PBRM.UVLayer")},
        {QStringLiteral("source"), uvSet},
        {QStringLiteral("textures"), m_document.textureSet(uvSet)},
        {QStringLiteral("settings"), settings}
    };
    const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    auto* mime = new QMimeData();
    mime->setData(QStringLiteral("application/x-fo4-pbrm-uv-layer"), json);
    mime->setText(QString::fromUtf8(json));
    QApplication::clipboard()->setMimeData(mime);
    statusBar()->showMessage(tr("%1 copied").arg(uvSet), 2500);
}

void MainWindow::pasteUvLayer(const QString& uvSet)
{
    const QMimeData* mime = QApplication::clipboard()->mimeData();
    const QByteArray json = mime->hasFormat(QStringLiteral("application/x-fo4-pbrm-uv-layer"))
        ? mime->data(QStringLiteral("application/x-fo4-pbrm-uv-layer")) : mime->text().toUtf8();
    const QJsonDocument parsed = QJsonDocument::fromJson(json);
    const QJsonObject payload = parsed.object();
    if (!parsed.isObject() || payload.value(QStringLiteral("schema")).toString() != QStringLiteral("FO4.PBRM.UVLayer")) {
        QMessageBox::warning(this, tr("Paste UV Layer"), tr("The clipboard does not contain a PBRM UV layer."));
        return;
    }
    const QString source = payload.value(QStringLiteral("source")).toString();
    const auto layerPrefix = [](const QString& set) {
        if (set == QStringLiteral("UV1")) return QStringLiteral("secondary");
        if (set == QStringLiteral("UV2")) return QStringLiteral("tertiary");
        return QStringLiteral("primary");
    };
    const QString targetPrefix = layerPrefix(uvSet);
    QJsonObject remapped;
    const QJsonObject textures = payload.value(QStringLiteral("textures")).toObject();
    for (auto it = textures.begin(); it != textures.end(); ++it) {
        QString key = it.key();
        if (source != uvSet) {
            for (const QString& fromPrefix : {QStringLiteral("primary"), QStringLiteral("secondary"), QStringLiteral("tertiary")}) {
                if (fromPrefix != targetPrefix && key.startsWith(fromPrefix)) {
                    key.replace(0, fromPrefix.size(), targetPrefix);
                    break;
                }
            }
        }
        remapped.insert(key, it.value());
    }
    const QJsonObject settings = payload.value(QStringLiteral("settings")).toObject();
    applyDocumentChange(tr("Paste %1 layer").arg(uvSet), [this, uvSet, remapped, settings] {
        m_document.setTextureSet(uvSet, remapped);
        m_document.setSettingGroup(uvSet, settings.value(QStringLiteral("coordinates")).toObject());
        m_document.setSettingGroup(uvSet + QStringLiteral("/Animation"), settings.value(QStringLiteral("animation")).toObject());
        if (uvSet == QStringLiteral("UV1") || uvSet == QStringLiteral("UV2"))
            m_document.setSettingGroup(uvSet + QStringLiteral("/Composition"), settings.value(QStringLiteral("composition")).toObject());
    });
    rebuildWorkspace(uvLayerPageName(uvSet));
}

void MainWindow::resetUvLayer(const QString& uvSet)
{
    if (QMessageBox::question(this, tr("Reset UV Layer"), tr("Reset every texture and setting in %1?").arg(uvSet),
        QMessageBox::Reset | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Reset) return;
    applyDocumentChange(tr("Reset %1 layer").arg(uvSet), [this, uvSet] {
        m_document.clearTextureSet(uvSet);
        m_document.clearSettingGroup(uvSet);
        m_document.clearSettingGroup(uvSet + QStringLiteral("/Animation"));
        if (uvSet == QStringLiteral("UV1") || uvSet == QStringLiteral("UV2"))
            m_document.clearSettingGroup(uvSet + QStringLiteral("/Composition"));
    });
    rebuildWorkspace(uvLayerPageName(uvSet));
}

void MainWindow::syncActiveTabToList()
{
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size()) {
        m_tabs[m_activeTab].document = m_document;
        if (!m_currentPage.isEmpty()) m_tabs[m_activeTab].currentPage = m_currentPage;
    }
}

int MainWindow::findOpenTab(const QString& fileName) const
{
    if (fileName.trimmed().isEmpty()) return -1;
    const QString target = QDir::cleanPath(QFileInfo(fileName).absoluteFilePath());
    for (int i = 0; i < m_tabs.size(); ++i) {
        const QString path = (i == m_activeTab) ? m_document.fileName() : m_tabs[i].document.fileName();
        if (!path.isEmpty() && QDir::cleanPath(QFileInfo(path).absoluteFilePath()).compare(target, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

void MainWindow::refreshTabBar()
{
    if (!m_documentTabs) return;
    QSignalBlocker block(m_documentTabs);
    while (m_documentTabs->count() > m_tabs.size())
        m_documentTabs->removeTab(m_documentTabs->count() - 1);
    while (m_documentTabs->count() < m_tabs.size())
        m_documentTabs->addTab(QString());
    for (int i = 0; i < m_tabs.size(); ++i) {
        const Pbr::MaterialDocument& doc = (i == m_activeTab) ? m_document : m_tabs[i].document;
        const QString base = doc.fileName().isEmpty() ? tr("Untitled") : QFileInfo(doc.fileName()).fileName();
        m_documentTabs->setTabText(i, doc.modified() ? (base + QStringLiteral(" •")) : base);
        m_documentTabs->setTabToolTip(i, doc.fileName().isEmpty() ? tr("Untitled OpenPBR material") : QDir::toNativeSeparators(doc.fileName()));
        if (!m_documentTabs->tabButton(i, QTabBar::RightSide)) {
            auto* holder = new QWidget(m_documentTabs);
            auto* holderLayout = new QHBoxLayout(holder);
            holderLayout->setContentsMargins(4, 0, 5, 0);
            holderLayout->setSpacing(0);
            auto* closeBtn = new QToolButton(holder);
            closeBtn->setObjectName(QStringLiteral("TabCloseButton"));
            {
                auto makeX = [](const QColor& col) {
                    QPixmap pm(20, 20);
                    pm.setDevicePixelRatio(2.0);
                    pm.fill(Qt::transparent);
                    QPainter p(&pm);
                    p.setRenderHint(QPainter::Antialiasing, true);
                    p.setPen(QPen(col, 1.4, Qt::SolidLine, Qt::RoundCap));
                    p.drawLine(QPointF(2.2, 2.2), QPointF(7.8, 7.8));
                    p.drawLine(QPointF(7.8, 2.2), QPointF(2.2, 7.8));
                    return pm;
                };
                QIcon icon;
                icon.addPixmap(makeX(QColor(0xa8, 0xae, 0xb8)), QIcon::Normal);
                icon.addPixmap(makeX(QColor(0xff, 0xff, 0xff)), QIcon::Active);
                closeBtn->setIcon(icon);
                closeBtn->setIconSize(QSize(10, 10));
            }
            closeBtn->setFixedSize(16, 16);
            closeBtn->setAutoRaise(true);
            closeBtn->setFocusPolicy(Qt::NoFocus);
            closeBtn->setToolTip(tr("Close tab (Ctrl+W)"));
            holderLayout->addWidget(closeBtn, 0, Qt::AlignCenter);
            connect(closeBtn, &QToolButton::clicked, this, [this, holder] {
                for (int t = 0; t < m_documentTabs->count(); ++t) {
                    if (m_documentTabs->tabButton(t, QTabBar::RightSide) == holder) {
                        closeTab(t);
                        break;
                    }
                }
            });
            m_documentTabs->setTabButton(i, QTabBar::RightSide, holder);
        }
    }
    if (m_activeTab >= 0 && m_activeTab < m_documentTabs->count())
        m_documentTabs->setCurrentIndex(m_activeTab);
    for (int i = 0; i < m_documentTabs->count(); ++i)
        m_documentTabs->setTabTextColor(i, (i == m_activeTab) ? QColor(0xff, 0xaa, 0x40) : QColor());
}

void MainWindow::saveOpenTabsSession() const
{
    QStringList paths;
    for (int i = 0; i < m_tabs.size(); ++i) {
        const QString p = (i == m_activeTab) ? m_document.fileName() : m_tabs[i].document.fileName();
        if (!p.isEmpty()) paths.append(p);
    }
    QSettings settings;
    settings.setValue(QStringLiteral("openTabs"), paths);
    settings.setValue(QStringLiteral("activeTabFile"), m_document.fileName());
}

static QString inferTextureRootForMaterial(const QString& materialPath)
{
    if (materialPath.trimmed().isEmpty()) return {};
    QDir dir = QFileInfo(materialPath).absoluteDir();
    while (dir.exists()) {
        if (dir.dirName().compare(QLatin1String("Materials"), Qt::CaseInsensitive) == 0) {
            QDir parent = dir;
            if (parent.cdUp()) {
                for (const QString& cand : {QStringLiteral("Textures"), QStringLiteral("textures")}) {
                    if (parent.exists(cand))
                        return QDir::cleanPath(parent.filePath(cand));
                }
                return QDir::cleanPath(parent.absolutePath());
            }
        }
        if (!dir.cdUp()) break;
    }
    return {};
}

void MainWindow::switchToTab(int index)
{
    if (index < 0 || index >= m_tabs.size() || index == m_activeTab) return;
    syncActiveTabToList();
    m_activeTab = index;
    m_document = m_tabs[m_activeTab].document;
    if (const QString inferred = inferTextureRootForMaterial(m_document.fileName()); !inferred.isEmpty()) {
        m_textureRoot = inferred;
        if (m_preview) m_preview->setTextureRoot(m_textureRoot);
    }
    const bool wasModified = m_document.modified();
    {
        const QSignalBlocker blk(m_undoStack);
        m_undoStack->clear();
        m_undoStack->setClean();
    }
    m_document.setModified(wasModified);
    rebuildWorkspace(m_tabs[m_activeTab].currentPage);
    m_preview->showFullMaterial();
    updateWindowTitle();
    saveOpenTabsSession();
}

void MainWindow::closeTab(int index)
{
    if (index < 0 || index >= m_tabs.size()) return;
    if (!maybeSaveTab(index)) return;
    const QString closedPath = (index == m_activeTab) ? m_document.fileName() : m_tabs[index].document.fileName();
    if (!closedPath.isEmpty()) QFile::remove(autosaveFileName(closedPath));

    if (m_tabs.size() == 1) {
        m_document.reset();
        m_tabs[0] = OpenTab{m_document, QStringLiteral("Primary UV Textures")};
        m_activeTab = 0;
        m_undoStack->clear();
        m_undoStack->setClean();
        rebuildWorkspace();
        m_preview->showFullMaterial();
        updateWindowTitle();
        saveOpenTabsSession();
        return;
    }

    syncActiveTabToList();
    m_tabs.removeAt(index);
    if (index < m_activeTab) {
        --m_activeTab;
        refreshTabBar();
        saveOpenTabsSession();
        return;
    }
    m_activeTab = std::min(m_activeTab, int(m_tabs.size()) - 1);
    m_document = m_tabs[m_activeTab].document;
    const bool wasModified = m_document.modified();
    {
        const QSignalBlocker blk(m_undoStack);
        m_undoStack->clear();
        m_undoStack->setClean();
    }
    m_document.setModified(wasModified);
    rebuildWorkspace(m_tabs[m_activeTab].currentPage);
    m_preview->showFullMaterial();
    updateWindowTitle();
    saveOpenTabsSession();
}

void MainWindow::newDocument()
{
    syncActiveTabToList();
    Pbr::MaterialDocument fresh;
    m_tabs.push_back(OpenTab{fresh, QStringLiteral("Primary UV Textures")});
    m_activeTab = int(m_tabs.size()) - 1;
    m_document = fresh;
    m_undoStack->clear();
    m_undoStack->setClean();
    rebuildWorkspace();
    m_preview->showFullMaterial();
    updateWindowTitle();
    saveOpenTabsSession();
}

void MainWindow::openDocument()
{
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Open PBR material"), m_recentDirectory, tr("PBR materials (*.pbrm *.pbrmsrc);;All files (*.*)"));
    for (const QString& fileName : files)
        if (!fileName.isEmpty()) openFile(fileName);
}

bool MainWindow::openFile(const QString& fileName)
{
    const int existing = findOpenTab(fileName);
    if (existing >= 0) {
        switchToTab(existing);
        return true;
    }

    const QString sidecar = autosaveFileName(fileName);
    bool restoredFromAutosave = false;
    if (!sidecar.isEmpty() && QFileInfo::exists(sidecar)
        && QFileInfo(sidecar).lastModified() > QFileInfo(fileName).lastModified()) {
        const auto answer = QMessageBox::question(this, tr("Recover material"),
            tr("A newer autosave snapshot exists for %1.\nRestore the recovered changes?").arg(QFileInfo(fileName).fileName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes);
        if (answer == QMessageBox::Yes) restoredFromAutosave = true;
        else QFile::remove(sidecar);
    }
    Pbr::MaterialDocument loaded;
    QString error;
    if (!loaded.load(restoredFromAutosave ? sidecar : fileName, &error)) {
        if (restoredFromAutosave) {
            QFile::remove(sidecar);
            QMessageBox::warning(this, tr("Autosave recovery failed"),
                tr("The autosave snapshot could not be read (%1). Opening the last saved file instead.").arg(error));
            restoredFromAutosave = false;
            if (!loaded.load(fileName, &error)) {
                QMessageBox::critical(this, tr("Unable to open material"), error);
                return false;
            }
        } else {
            QMessageBox::critical(this, tr("Unable to open material"), error);
            return false;
        }
    }
    if (restoredFromAutosave) {
        loaded.setFileName(fileName);
        loaded.setModified(true);
        statusBar()->showMessage(tr("Restored autosaved changes — save to keep them"), 6000);
    }

    const bool reuseCurrent = (m_activeTab >= 0 && m_activeTab < m_tabs.size()
                               && m_document.fileName().isEmpty() && !m_document.modified());
    if (reuseCurrent) {
        m_document = loaded;
        m_tabs[m_activeTab] = OpenTab{loaded, QStringLiteral("Primary UV Textures")};
    } else {
        syncActiveTabToList();
        m_tabs.push_back(OpenTab{loaded, QStringLiteral("Primary UV Textures")});
        m_activeTab = int(m_tabs.size()) - 1;
        m_document = loaded;
    }

    updateRecentDirectory(fileName);
    addRecentFile(fileName);
    if (const QString inferred = inferTextureRootForMaterial(fileName); !inferred.isEmpty()) {
        m_textureRoot = inferred;
        if (m_preview) m_preview->setTextureRoot(m_textureRoot);
    }
    const bool wasModified = m_document.modified();
    {
        const QSignalBlocker blk(m_undoStack);
        m_undoStack->clear();
        m_undoStack->setClean();
    }
    m_document.setModified(wasModified);
    rebuildWorkspace();
    m_preview->showFullMaterial();
    updateWindowTitle();
    saveOpenTabsSession();
    statusBar()->showMessage(tr("Opened %1").arg(QFileInfo(fileName).fileName()), 4000);
    return true;
}

bool MainWindow::isCompiledReadOnly() const
{
    const QString fn = m_document.fileName();
    return !fn.isEmpty() && fn.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive);
}

bool MainWindow::saveDocument()
{
    if (isCompiledReadOnly()) {
        QMessageBox::information(this, tr("Compiled material is read-only"),
            tr("Compiled .pbrm files cannot be edited directly.\n\nUse \"Decompile to .pbrmsrc…\" first to unpack the textures and edit the source material."));
        return false;
    }
    if (m_document.fileName().isEmpty()) return saveDocumentAs();
    QString error;
    const bool isSource = m_document.fileName().endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
    bool savedOk = false;
    if (isSource) {
        TexturePacker::SourceCompileTarget existingTarget;
        TexturePacker::loadSourceFile(m_document.fileName(), nullptr, &existingTarget);
        savedOk = TexturePacker::saveSourceFile(m_document.fileName(), m_document, existingTarget, &error);
    } else {
        savedOk = m_document.save(m_document.fileName(), &error);
    }
    if (!savedOk) {
        QMessageBox::critical(this, tr("Unable to save material"), error);
        return false;
    }
    m_document.setModified(false);
    syncActiveTabToList();
    QFile::remove(autosaveFileName(m_document.fileName()));
    if (QSettings().value(QStringLiteral("Interface/jsonSidecar"), false).toBool()) {
        // Version-control aid: a readable mirror of the payload. Never read back.
        QFile sidecar(m_document.fileName() + QStringLiteral(".json"));
        if (sidecar.open(QIODevice::WriteOnly | QIODevice::Truncate))
            sidecar.write(QJsonDocument(m_document.toJson()).toJson(QJsonDocument::Indented));
    }
    addRecentFile(m_document.fileName());
    m_undoStack->setClean();
    updateWindowTitle();
    saveOpenTabsSession();
    statusBar()->showMessage(tr("Saved %1").arg(QFileInfo(m_document.fileName()).fileName()), 4000);
    return true;
}

bool MainWindow::saveDocumentAs()
{
    QString baseDirectory = m_recentDirectory;
    if (baseDirectory.isEmpty()) baseDirectory = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    QString suggested = m_document.fileName().isEmpty() ? baseDirectory + QStringLiteral("/material.pbrmsrc") : m_document.fileName();
    QString fileName = QFileDialog::getSaveFileName(this, tr("Save PBR source material"), suggested,
        tr("PBR source materials (*.pbrmsrc);;All files (*)"));
    if (fileName.isEmpty()) return false;
    if (!fileName.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) fileName += QStringLiteral(".pbrmsrc");
    const bool wasReadOnly = isCompiledReadOnly();
    const QString previousFileName = m_document.fileName();
    m_document.setFileName(fileName);
    if (!saveDocument()) {
        m_document.setFileName(previousFileName);
        return false;
    }
    updateRecentDirectory(fileName);
    if (wasReadOnly)
        rebuildWorkspace(m_currentPage);
    return true;
}

bool MainWindow::maybeSaveTab(int index)
{
    if (index < 0 || index >= m_tabs.size()) return true;
    const bool mod = (index == m_activeTab) ? m_document.modified() : m_tabs[index].document.modified();
    if (!mod) return true;
    if (index != m_activeTab) switchToTab(index);
    const QString name = m_document.fileName().isEmpty() ? tr("Untitled") : QFileInfo(m_document.fileName()).fileName();
    const auto answer = QMessageBox::warning(this, tr("Unsaved material"),
        tr("Save changes to %1?").arg(name),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (answer == QMessageBox::Cancel) return false;
    if (answer == QMessageBox::Save) return saveDocument();
    return true;
}

bool MainWindow::maybeSave()
{
    return maybeSaveTab(m_activeTab);
}

void MainWindow::showUpscaleModelsDialog()
{
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("UpscaleModelsDialog"));
    dialog.setWindowTitle(tr("Standard Upscale Models"));
    auto* layout = new QVBoxLayout(&dialog);

    auto* intro = new QLabel(tr("Which trained model runs for each kind of map. A graph's "
                                "Upscale nodes use these unless a node names a model itself."), &dialog);
    intro->setWordWrap(true);
    intro->setObjectName(QStringLiteral("Muted"));
    layout->addWidget(intro);

    // Where the weights live. Defaulting to the folder beside the binary is
    // only a convention — the official Real-ESRGAN release ships no models at
    // all, so a working install is one that was assembled by hand and the
    // weights can be anywhere. Hardcoding it made a good install report "no
    // models found", which reads exactly like a broken one.
    auto* folderRow = new QHBoxLayout();
    folderRow->addWidget(new QLabel(tr("Models folder"), &dialog));
    auto* folderEdit = new QLineEdit(Upscaler::modelsPath(), &dialog);
    folderEdit->setReadOnly(true);
    folderRow->addWidget(folderEdit, 1);
    auto* browse = new QPushButton(tr("Browse…"), &dialog);
    folderRow->addWidget(browse);
    auto* resetFolder = new QPushButton(tr("Default"), &dialog);
    resetFolder->setToolTip(tr("Back to the models folder beside the upscaler binary."));
    folderRow->addWidget(resetFolder);
    layout->addLayout(folderRow);

    const QStringList installed = Upscaler::models();
    if (installed.isEmpty()) {
        auto* warning = new QLabel(tr("No models are installed beside the configured upscaler, "
                                      "so every map resamples with Lanczos. Set one under "
                                      "<b>Choose Upscaler…</b> first."), &dialog);
        warning->setWordWrap(true);
        layout->addWidget(warning);
    }

    auto* table = new QTreeWidget(&dialog);
    table->setObjectName(QStringLiteral("UpscaleModelTable"));
    table->setHeaderLabels({tr("Map"), tr("Model"), tr("Scale")});
    table->setRootIsDecorated(false);
    table->setUniformRowHeights(true);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    table->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    table->header()->setSectionResizeMode(1, QHeaderView::Stretch);
    table->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    layout->addWidget(table, 1);

    // Kept so Restore Suggested can reset every row without rebuilding the
    // dialog, and so OK can write them all in one pass.
    struct Row { Upscaler::MapSlot slot; QComboBox* combo; QTreeWidgetItem* item; };
    QVector<Row> rows;
    for (const Upscaler::MapSlot slot : Upscaler::allSlots()) {
        auto* item = new QTreeWidgetItem(table);
        item->setText(0, Upscaler::slotLabel(slot));
        auto* combo = new QComboBox(table);
        // Lanczos first and always available: it is a legitimate choice, not
        // the absence of one, and for a normal with no normal-trained model
        // installed it is the only correct answer.
        combo->addItem(tr("Lanczos (no model)"), QString());
        for (const QString& model : installed) combo->addItem(model, model);
        const QString active = Upscaler::modelForSlot(slot);
        const int found = combo->findData(active);
        combo->setCurrentIndex(found >= 0 ? found : 0);
        WheelFocusGuard::install(combo);
        table->setItemWidget(item, 1, combo);
        const auto describe = [item, combo] {
            const QString model = combo->currentData().toString();
            const int scale = Upscaler::modelNativeScale(model);
            // The scale is worth showing: a model only runs at the size it was
            // trained for, and anything else is resampled from that.
            item->setText(2, model.isEmpty() ? tr("any")
                : scale ? QStringLiteral("%1×").arg(scale) : tr("unstated"));
        };
        describe();
        QObject::connect(combo, &QComboBox::currentIndexChanged, &dialog, describe);
        if (!Upscaler::slotModelIsPinned(slot))
            item->setToolTip(0, tr("Suggested, not chosen — picking anything here pins it."));
        rows.append({slot, combo, item});
    }

    // Restoration is a separate axis: a 1:1 de-block that runs BEFORE any
    // enlargement. One setting rather than nine, because BC artifacts are BC
    // artifacts whatever the map means.
    auto* restoreRow = new QHBoxLayout();
    restoreRow->addWidget(new QLabel(tr("Restore (1:1)"), &dialog));
    auto* restoreCombo = new QComboBox(&dialog);
    restoreCombo->setToolTip(tr("Removes block-compression artifacts without resizing. "
                                "Only 1× models are listed — anything else would change the size."));
    restoreCombo->addItem(tr("Off"), QString());
    for (const QString& model : installed)
        if (Upscaler::modelNativeScale(model) == 1) restoreCombo->addItem(model, model);
    const int restoreFound = restoreCombo->findData(Upscaler::restorationModel());
    restoreCombo->setCurrentIndex(restoreFound >= 0 ? restoreFound : 0);
    WheelFocusGuard::install(restoreCombo);
    restoreRow->addWidget(restoreCombo, 1);
    if (restoreCombo->count() == 1)
        restoreRow->addWidget(new QLabel(tr("no 1× models installed"), &dialog));
    layout->addLayout(restoreRow);

    auto* hint = new QLabel(tr("Reflectance feeds the metal inference: a model that invents "
                               "detail there changes what converts as metal, not only how it looks."), &dialog);
    hint->setWordWrap(true);
    hint->setObjectName(QStringLiteral("Muted"));
    layout->addWidget(hint);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel
        | QDialogButtonBox::RestoreDefaults, &dialog);
    buttons->button(QDialogButtonBox::RestoreDefaults)->setText(tr("Restore Suggested"));
    connect(buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, &dialog, [&rows] {
        for (const Row& row : rows) {
            const int found = row.combo->findData(Upscaler::suggestedModelForSlot(row.slot));
            row.combo->setCurrentIndex(found >= 0 ? found : 0);
        }
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(560, 420);

    // The folder is applied immediately rather than on OK: changing it changes
    // which models exist, and every combo above was filled from the old list.
    // Re-opening the dialog is the honest way to show the new one.
    connect(browse, &QPushButton::clicked, &dialog, [this, &dialog, folderEdit] {
        const QString chosen = QFileDialog::getExistingDirectory(&dialog,
            tr("Choose the folder holding the .param/.bin models"), folderEdit->text());
        if (chosen.isEmpty()) return;
        Upscaler::setModelsPath(chosen);
        folderEdit->setText(chosen);
        dialog.accept();
        QTimer::singleShot(0, this, [this] { showUpscaleModelsDialog(); });
    });
    connect(resetFolder, &QPushButton::clicked, &dialog, [this, &dialog] {
        Upscaler::clearModelsPath();
        dialog.accept();
        QTimer::singleShot(0, this, [this] { showUpscaleModelsDialog(); });
    });

    if (dialog.exec() != QDialog::Accepted) return;
    for (const Row& row : rows) Upscaler::setModelForSlot(row.slot, row.combo->currentData().toString());
    Upscaler::setRestorationModel(restoreCombo->currentData().toString());
    statusBar()->showMessage(tr("Standard upscale models saved"), 5000);
}

void MainWindow::scanConverterSources()
{
    ensureConvertWorkspace()->scanNow();
}

void MainWindow::selectFirstConvertMaterial()
{
    // A scanned-but-unselected converter shows a placeholder where the graph
    // goes, so every capture of the canvas has to pick a row first.
    ensureConvertWorkspace()->selectFirstMaterial();
}

void MainWindow::updateWindowTitle()
{
    // In the converter the authored document is not what is on screen, and
    // showing its name there is actively misleading.
    if (m_workspaceStack && m_workspaceStack->currentIndex() == 1) {
        const QString source = m_convertWorkspace ? m_convertWorkspace->sourceLabel() : QString();
        const QString title = source.isEmpty()
                ? tr("Material Converter - PBRM Editor")
                : tr("%1 - Material Converter - PBRM Editor").arg(source);
        setWindowTitle(title);
        if (m_titleLabel) m_titleLabel->setText(title);
        return;
    }
    const QString name = m_document.fileName().isEmpty() ? tr("Untitled") : QFileInfo(m_document.fileName()).fileName();
    const QString title = tr("%1%2 - PBRM Editor").arg(name, m_document.modified() ? QStringLiteral(" *") : QString());
    setWindowTitle(title);
    if (m_titleLabel) m_titleLabel->setText(title);
    refreshTabBar();
}

void MainWindow::updateRecentDirectory(const QString& fileName)
{
    m_recentDirectory = QFileInfo(fileName).absolutePath();
    QSettings settings;
    settings.setValue(QStringLiteral("recentDirectory"), m_recentDirectory);
}

void MainWindow::addRecentFile(const QString& fileName)
{
    if (fileName.trimmed().isEmpty()) return;
    const QString canonical = QDir::toNativeSeparators(QFileInfo(fileName).absoluteFilePath());
    QSettings settings;
    QStringList recent = settings.value(QStringLiteral("recentFiles")).toStringList();
    recent.removeAll(canonical);
    recent.prepend(canonical);
    while (recent.size() > 10) recent.removeLast();
    settings.setValue(QStringLiteral("recentFiles"), recent);
    settings.setValue(QStringLiteral("lastFile"), canonical);
    rebuildRecentMenu();
}

void MainWindow::rebuildTemplateMenu()
{
    if (!m_templateMenu) return;
    m_templateMenu->clear();
    for (const QString& name : materialTemplateNames())
        m_templateMenu->addAction(name, this, [this, name] { applyMaterialTemplate(name); });
    QSettings settings;
    const QStringList userNames = settings.value(QStringLiteral("Templates/names")).toStringList();
    const QStringList userPayloads = settings.value(QStringLiteral("Templates/payloads")).toStringList();
    if (!userNames.isEmpty()) m_templateMenu->addSeparator();
    for (int i = 0; i < qMin(userNames.size(), userPayloads.size()); ++i) {
        const QString name = userNames[i];
        const QString payload = userPayloads[i];
        m_templateMenu->addAction(name, this, [this, name, payload] {
            if (!maybeSave()) return;
            const QJsonDocument json = QJsonDocument::fromJson(payload.toUtf8());
            QString error;
            Pbr::MaterialDocument templateDocument;
            if (!json.isObject() || !templateDocument.fromJson(json.object(), &error)) {
                QMessageBox::warning(this, tr("User template"), tr("The stored template could not be loaded: %1").arg(error));
                return;
            }
            m_document = templateDocument;
            m_document.setFileName(QString());
            m_document.setModified(true);
            m_undoStack->clear();
            rebuildWorkspace();
            updateWindowTitle();
            statusBar()->showMessage(tr("Created material from template %1").arg(name), 3000);
        });
    }
    m_templateMenu->addSeparator();
    m_templateMenu->addAction(tr("Save Current as Template…"), this, &MainWindow::saveCurrentAsTemplate);
    if (!userNames.isEmpty()) {
        auto* removeMenu = m_templateMenu->addMenu(tr("Remove User Template"));
        for (const QString& name : userNames) {
            removeMenu->addAction(name, this, [this, name] {
                QSettings settings;
                QStringList names = settings.value(QStringLiteral("Templates/names")).toStringList();
                QStringList payloads = settings.value(QStringLiteral("Templates/payloads")).toStringList();
                const int index = names.indexOf(name);
                if (index >= 0 && index < payloads.size()) { names.removeAt(index); payloads.removeAt(index); }
                settings.setValue(QStringLiteral("Templates/names"), names);
                settings.setValue(QStringLiteral("Templates/payloads"), payloads);
                rebuildTemplateMenu();
            });
        }
    }
}

void MainWindow::saveCurrentAsTemplate()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Save as Template"), tr("Template name"),
        QLineEdit::Normal, tr("My Material"), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    QSettings settings;
    QStringList names = settings.value(QStringLiteral("Templates/names")).toStringList();
    QStringList payloads = settings.value(QStringLiteral("Templates/payloads")).toStringList();
    const QString payload = QString::fromUtf8(QJsonDocument(m_document.toJson()).toJson(QJsonDocument::Compact));
    const int existing = names.indexOf(name);
    if (existing >= 0 && existing < payloads.size()) payloads[existing] = payload;
    else { names.append(name); payloads.append(payload); }
    settings.setValue(QStringLiteral("Templates/names"), names);
    settings.setValue(QStringLiteral("Templates/payloads"), payloads);
    rebuildTemplateMenu();
    statusBar()->showMessage(tr("Saved template %1").arg(name), 3000);
}

void MainWindow::rebuildRecentMenu()
{
    if (!m_recentMenu) return;
    m_recentMenu->clear();
    QSettings settings;
    QStringList recent = settings.value(QStringLiteral("recentFiles")).toStringList();
    recent.erase(std::remove_if(recent.begin(), recent.end(), [](const QString& file) { return !QFileInfo::exists(file); }), recent.end());
    settings.setValue(QStringLiteral("recentFiles"), recent);
    if (recent.isEmpty()) {
        auto* empty = m_recentMenu->addAction(tr("No recent materials"));
        empty->setEnabled(false);
        return;
    }
    for (const QString& fileName : recent) {
        auto* action = m_recentMenu->addAction(QFileInfo(fileName).fileName());
        action->setToolTip(fileName);
        connect(action, &QAction::triggered, this, [this, fileName] {
            openFile(fileName);
        });
    }
    m_recentMenu->addSeparator();
    m_recentMenu->addAction(tr("Clear Recent"), this, [this] {
        QSettings().remove(QStringLiteral("recentFiles"));
        rebuildRecentMenu();
    });
}

void MainWindow::restoreLastSession()
{
    QSettings settings;
    const QStringList openTabs = settings.value(QStringLiteral("openTabs")).toStringList();
    QVector<OpenTab> restored;
    restored.reserve(openTabs.size());
    for (const QString& path : openTabs) {
        if (path.isEmpty() || !QFileInfo::exists(path)) continue;
        Pbr::MaterialDocument loaded;
        QString err;
        if (loaded.load(path, &err))
            restored.push_back(OpenTab{loaded, QStringLiteral("Primary UV Textures")});
    }
    if (restored.isEmpty()) {
        const QString lastFile = settings.value(QStringLiteral("lastFile")).toString();
        if (!lastFile.isEmpty() && QFileInfo::exists(lastFile)) openFile(lastFile);
        return;
    }
    m_tabs = std::move(restored);
    const QString activeFile = settings.value(QStringLiteral("activeTabFile")).toString();
    int idx = findOpenTab(activeFile);
    if (idx < 0) idx = int(m_tabs.size()) - 1;
    m_activeTab = idx;
    m_document = m_tabs[m_activeTab].document;
    updateRecentDirectory(m_document.fileName());
    m_undoStack->clear();
    refreshTabBar();
    rebuildWorkspace(m_tabs[m_activeTab].currentPage);
    updateWindowTitle();
    updateTextureWatcher();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event)
{
    // Texture drops onto slot widgets are handled by the widgets themselves;
    // this window-level handler claims one or more .pbrm material files.
    const QList<QUrl> urls = event->mimeData()->urls();
    bool anyPbrm = false;
    for (const QUrl& url : urls) {
        if (!url.isLocalFile()) continue;
        const QString p = url.toLocalFile();
        if (p.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
            || p.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive))
            anyPbrm = true;
    }
    if (anyPbrm) event->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* event)
{
    const QList<QUrl> urls = event->mimeData()->urls();
    bool accepted = false;
    for (const QUrl& url : urls) {
        if (!url.isLocalFile()) continue;
        const QString fileName = url.toLocalFile();
        if (!fileName.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)
            && !fileName.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive)) continue;
        accepted = true;
        openFile(fileName);
    }
    if (accepted) event->acceptProposedAction();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    syncActiveTabToList();
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (!maybeSaveTab(i)) {
            event->ignore();
            return;
        }
    }
    saveOpenTabsSession();
    for (const OpenTab& tab : m_tabs) {
        if (!tab.document.fileName().isEmpty())
            QFile::remove(autosaveFileName(tab.document.fileName()));
    }
    event->accept();
}

namespace {

bool confirmCompileSafetyWarnings(QWidget* parent,
                                  const QString& outPbrmPath,
                                  const QString& currentSrcPath,
                                  const QVector<TexturePacker::PackInput>& inputs,
                                  const TexturePacker::PackPlan& plan,
                                  const QString& browserRoot,
                                  QSet<QString>* outProtectedStaleFiles = nullptr)
{
    const QString normOutPbrm = QDir::cleanPath(QDir::fromNativeSeparators(outPbrmPath)).toLower();
    const int outMatIdx = normOutPbrm.indexOf(QStringLiteral("/materials/"));
    const QString outPbrmRelLower = (outMatIdx > 0) ? normOutPbrm.mid(outMatIdx + 11) : QString();
    const QString normCurSrc = QDir::cleanPath(QDir::fromNativeSeparators(currentSrcPath)).toLower();
    QStringList warnings;

    // 0. Check for aspect ratio mismatches across active inputs and non-power-of-two / non-4px-aligned sizes.
    int refW = 0, refH = 0;
    QString refName;
    for (const auto& in : inputs) {
        if (in.width <= 0 || in.height <= 0) continue;
        if (in.paramName == QLatin1String("base_color") || refW == 0) {
            refW = in.width;
            refH = in.height;
            refName = in.paramName;
            if (in.paramName == QLatin1String("base_color")) break;
        }
    }
    auto isPow2 = [](int v) -> bool { return v > 0 && (v & (v - 1)) == 0; };
    for (const auto& in : inputs) {
        if (in.width <= 0 || in.height <= 0) continue;
        if ((in.width % 4) != 0 || (in.height % 4) != 0) {
            warnings.append(QObject::tr(
                "Invalid BCn size: \"%1\" is %2x%3 (not a multiple of 4 pixels — BC4/BC5/BC7 requires 4x4 block alignment).")
                .arg(in.paramName).arg(in.width).arg(in.height));
        } else if (!isPow2(in.width) || !isPow2(in.height)) {
            warnings.append(QObject::tr(
                "Non-power-of-two texture: \"%1\" is %2x%3 (mipmaps and BCn compression work best with power-of-two dimensions).")
                .arg(in.paramName).arg(in.width).arg(in.height));
        }
        if (refW > 0 && refH > 0 && in.paramName != refName) {
            const double refRatio = double(refW) / double(refH);
            const double curRatio = double(in.width) / double(in.height);
            if (std::abs(refRatio - curRatio) > 0.02) {
                warnings.append(QObject::tr(
                    "Aspect ratio mismatch: \"%1\" (%2x%3, %4:1) does not match \"%5\" (%6x%7, %8:1) — textures may stretch or misalign on the mesh.")
                    .arg(in.paramName).arg(in.width).arg(in.height).arg(curRatio, 0, 'f', 2)
                    .arg(refName).arg(refW).arg(refH).arg(refRatio, 0, 'f', 2));
            }
        }
    }

    // 1. Check for BC5 -> BC7 normal compression downgrade against existing compiled .pbrm.
    bool oldNormalWasStandalone = false;
    QHash<QString, QPair<QString, QString>> oldBindings; // param -> {relPath, swizzle}
    if (QFileInfo::exists(outPbrmPath)) {
        QFile pf(outPbrmPath);
        if (pf.open(QIODevice::ReadOnly)) {
            const QByteArray raw = pf.readAll();
            if (raw.size() >= 12 && raw.left(4) == "PBRM") {
                quint32 ver = 0, sz = 0;
                std::memcpy(&ver, raw.constData() + 4, 4);
                std::memcpy(&sz, raw.constData() + 8, 4);
                if (ver == 7 && qint64(12) + qint64(sz) <= raw.size()) {
                    const QJsonObject root = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
                    const QJsonArray textures = root.value(QStringLiteral("textures")).toArray();
                    const QJsonObject inputs = root.value(QStringLiteral("inputs")).toObject();
                    QHash<int, int> texRefCount;
                    int normalTexIdx = -1;
                    for (auto it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
                        if (!it.value().isObject()) continue;
                        const QJsonObject bind = it.value().toObject();
                        const int ti = bind.value(QStringLiteral("tex")).toInt(-1);
                        if (ti >= 0 && ti < textures.size()) {
                            texRefCount[ti] = texRefCount.value(ti, 0) + 1;
                            oldBindings.insert(it.key(), {
                                QDir::fromNativeSeparators(textures.at(ti).toString().trimmed()),
                                bind.value(QStringLiteral("swizzle")).toString().toLower()
                            });
                            if (it.key() == QLatin1String("geometry_normal"))
                                normalTexIdx = ti;
                        }
                    }
                    if (normalTexIdx >= 0 && texRefCount.value(normalTexIdx, 0) == 1)
                        oldNormalWasStandalone = true;
                }
            }
        }
    }

    if (oldNormalWasStandalone) {
        const auto nit = plan.bindings.constFind(QStringLiteral("geometry_normal"));
        if (nit != plan.bindings.constEnd() && nit->texIndex >= 0 && nit->texIndex < plan.outputs.size()) {
            const auto& nOut = plan.outputs[nit->texIndex];
            if (nOut.format == TextureWriter::DdsFormat::Bc7 && nOut.assignments.size() > 1) {
                warnings.append(QObject::tr(
                    "Normal compression downgrade: geometry_normal was previously compiled as standalone BC5, "
                    "and is now being packed into BC7 (%1) with other channels — this may cause normal artifacts on fine detail.")
                    .arg(nOut.fileName));
            }
        }
    }

    // 2. Scan all loaded mod folders & workspace for .pbrmsrc materials linking inputs from this .pbrm.
    QStringList searchRoots;
    auto addRoot = [&](const QString& dir) {
        const QString c = QDir::cleanPath(QDir::fromNativeSeparators(dir.trimmed()));
        if (c.isEmpty() || !QDir(c).exists()) return;
        for (const QString& existing : searchRoots) {
            if (existing.compare(c, Qt::CaseInsensitive) == 0) return;
        }
        searchRoots.append(c);
    };
    if (!currentSrcPath.isEmpty()) addRoot(QFileInfo(currentSrcPath).absolutePath());
    addRoot(browserRoot);
    QSettings settings;
    for (const QString& mf : settings.value(QStringLiteral("Compile/modFolders")).toStringList())
        addRoot(mf);
    for (const QString& tf : settings.value(QStringLiteral("TextureSources/modFolders")).toStringList()) {
        QDir d(tf);
        if (d.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0)
            d.cdUp();
        addRoot(d.absolutePath());
    }

    QSet<QString> visitedSrc;
    for (const QString& rootDir : searchRoots) {
        QDirIterator it(rootDir, {QStringLiteral("*.pbrmsrc")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString srcFile = it.next();
            const QString normSrc = QDir::cleanPath(QDir::fromNativeSeparators(srcFile)).toLower();
            if (normSrc == normCurSrc || visitedSrc.contains(normSrc)) continue;
            visitedSrc.insert(normSrc);

            QFile f(srcFile);
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QJsonObject rootObj = QJsonDocument::fromJson(f.readAll()).object();
            const QJsonObject docObj = rootObj.value(QStringLiteral("document")).toObject();
            const QJsonObject primaryUv = docObj.value(QStringLiteral("primaryUv")).toObject();
            for (auto sit = primaryUv.constBegin(); sit != primaryUv.constEnd(); ++sit) {
                const QJsonObject vals = sit.value().toObject().value(QStringLiteral("values")).toObject();
                for (auto vit = vals.constBegin(); vit != vals.constEnd(); ++vit) {
                    if (!vit.key().startsWith(QLatin1String("link_")) || !vit.value().isObject())
                        continue;
                    const QString paramName = vit.key().mid(5);
                    const QJsonObject linkObj = vit.value().toObject();
                    const QString linkedPbrm = QDir::cleanPath(QDir::fromNativeSeparators(
                        linkObj.value(QStringLiteral("sourcePbrm")).toString().trimmed())).toLower();
                    QString linkedRel = QDir::fromNativeSeparators(
                        linkObj.value(QStringLiteral("sourcePbrmRelative")).toString().trimmed()).toLower();
                    if (linkedRel.isEmpty()) {
                        const int lmIdx = linkedPbrm.indexOf(QStringLiteral("/materials/"));
                        if (lmIdx > 0) linkedRel = linkedPbrm.mid(lmIdx + 11);
                    }
                    const bool matchesAbs = !linkedPbrm.isEmpty() && linkedPbrm == normOutPbrm;
                    const bool matchesRel = !linkedRel.isEmpty() && !outPbrmRelLower.isEmpty() && linkedRel == outPbrmRelLower;
                    if (!matchesAbs && !matchesRel)
                        continue;

                    const QString matLabel = QFileInfo(srcFile).fileName();
                    const auto newBind = plan.bindings.constFind(paramName);
                    if (newBind == plan.bindings.constEnd() || newBind->texIndex < 0 || newBind->texIndex >= plan.outputs.size()) {
                        warnings.append(QObject::tr(
                            "Broken link: \"%1\" reuses \"%2\" from this material, which was removed or disabled — compiling will break it.")
                            .arg(matLabel, paramName));
                    } else {
                        const auto& newOut = plan.outputs[newBind->texIndex];
                        const QString newRel = QDir::fromNativeSeparators(newOut.relativePath);
                        const QString newSwz = newBind->swizzle.toLower();
                        const QString prevRel = QDir::fromNativeSeparators(linkObj.value(QStringLiteral("relativePath")).toString().trimmed());
                        const QString prevSwz = linkObj.value(QStringLiteral("swizzle")).toString().toLower();
                        if (newRel.compare(prevRel, Qt::CaseInsensitive) != 0 || newSwz != prevSwz) {
                            warnings.append(QObject::tr(
                                "Repacked dependency: \"%1\" reuses \"%2\" from this material (%3 [%4] -> %5 [%6]) — recompile \"%1\" afterward to update its link.")
                                .arg(matLabel, paramName, QFileInfo(prevRel).fileName(), prevSwz.toUpper(),
                                     newOut.fileName, newSwz.toUpper()));
                        }
                    }
                }
            }
        }
    }

    // 3. Also scan compiled *.pbrm files across all loaded mod folders & workspace in case a shipped
    //    material (with no .pbrmsrc) directly references a .dds that this compile is removing or repacking.
    QHash<QString, QString> oldTexByNormRel; // lower relPath -> fileName
    for (auto it = oldBindings.constBegin(); it != oldBindings.constEnd(); ++it) {
        const QString rel = it.value().first.toLower();
        if (!rel.isEmpty())
            oldTexByNormRel.insert(rel, QFileInfo(rel).fileName());
    }
    QSet<QString> newRelPaths;
    QHash<QString, QString> newParamRel;
    QHash<QString, QString> newParamSwz;
    for (auto it = plan.bindings.constBegin(); it != plan.bindings.constEnd(); ++it) {
        if (it->texIndex >= 0 && it->texIndex < plan.outputs.size()) {
            const QString rel = QDir::fromNativeSeparators(plan.outputs[it->texIndex].relativePath).toLower();
            newRelPaths.insert(rel);
            newParamRel.insert(it.key(), rel);
            newParamSwz.insert(it.key(), it->swizzle.toLower());
        }
    }
    QSet<QString> removedOldRels;
    for (auto it = oldTexByNormRel.constBegin(); it != oldTexByNormRel.constEnd(); ++it) {
        if (!newRelPaths.contains(it.key()))
            removedOldRels.insert(it.key());
    }

    if (!removedOldRels.isEmpty() || !oldBindings.isEmpty()) {
        QSet<QString> visitedPbrm;
        for (const QString& rootDir : searchRoots) {
            QDirIterator it(rootDir, {QStringLiteral("*.pbrm")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString pbrmFile = it.next();
                const QString normP = QDir::cleanPath(QDir::fromNativeSeparators(pbrmFile)).toLower();
                if (normP == normOutPbrm || visitedPbrm.contains(normP)) continue;
                visitedPbrm.insert(normP);

                QFile f(pbrmFile);
                if (!f.open(QIODevice::ReadOnly)) continue;
                const QByteArray raw = f.readAll();
                if (raw.size() < 12 || raw.left(4) != "PBRM") continue;
                quint32 ver = 0, sz = 0;
                std::memcpy(&ver, raw.constData() + 4, 4);
                std::memcpy(&sz, raw.constData() + 8, 4);
                if (ver != 7 || qint64(12) + qint64(sz) > raw.size()) continue;

                const QJsonObject rootObj = QJsonDocument::fromJson(raw.mid(12, int(sz))).object();
                const QJsonArray textures = rootObj.value(QStringLiteral("textures")).toArray();
                const QString pbrmLabel = QFileInfo(pbrmFile).fileName();
                for (const QJsonValue& tv : textures) {
                    const QString rel = QDir::fromNativeSeparators(tv.toString().trimmed()).toLower();
                    if (removedOldRels.contains(rel)) {
                        const QString refFile = QFileInfo(rel).fileName();
                        if (outProtectedStaleFiles)
                            outProtectedStaleFiles->insert(refFile.toLower());
                        warnings.append(QObject::tr(
                            "Compiled material \"%1\" references \"%2\", which this compile is replacing — \"%2\" will be kept on disk so \"%1\" does not break.")
                            .arg(pbrmLabel, refFile));
                    }
                }
            }
        }
    }

    if (warnings.isEmpty())
        return true;

    const QString body = QObject::tr("Please review the following warnings before compiling:\n\n• %1\n\nContinue compiling anyway?")
        .arg(warnings.join(QStringLiteral("\n• ")));
    const auto choice = QMessageBox::warning(
        parent,
        QObject::tr("Compile Safety Warning"),
        body,
        QMessageBox::Yes | QMessageBox::Cancel,
        QMessageBox::Cancel);
    return choice == QMessageBox::Yes;
}

} // namespace

void MainWindow::showCompileDialog()
{
    if (isCompiledReadOnly()) {
        decompileToSourceDialog();
        return;
    }
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Compile / Auto-Pack Material (PBRM v7)"));
    dialog.resize(760, 520);
    auto* outer = new QVBoxLayout(&dialog);

    const bool isSourceFile = m_document.fileName().endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
    TexturePacker::SourceCompileTarget target;
    if (isSourceFile)
        TexturePacker::loadSourceFile(m_document.fileName(), nullptr, &target);

    const QFileInfo docFi(m_document.fileName());
    const QString materialBaseName = docFi.completeBaseName().isEmpty()
        ? (target.baseName.isEmpty() ? QStringLiteral("Material") : target.baseName)
        : docFi.completeBaseName();
    target.baseName = materialBaseName;

    // Infer mod/Data folder from saved target paths if not explicitly stored.
    if (target.modFolder.isEmpty() && !target.outputPbrmPath.isEmpty()) {
        const QString norm = QDir::fromNativeSeparators(target.outputPbrmPath);
        const int mIdx = norm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
        if (mIdx > 0)
            target.modFolder = QDir::toNativeSeparators(norm.left(mIdx));
    }
    if (target.modFolder.isEmpty() && !target.outputTextureDir.isEmpty()) {
        const QString norm = QDir::fromNativeSeparators(target.outputTextureDir);
        const int tIdx = norm.indexOf(QStringLiteral("/Textures/"), 0, Qt::CaseInsensitive);
        if (tIdx > 0)
            target.modFolder = QDir::toNativeSeparators(norm.left(tIdx));
    }

    // Mirror relative subdirectory directly from the source .pbrmsrc under /Materials/ first.
    QString initialSubdir;
    bool sourceInMaterials = false;
    if (!m_document.fileName().isEmpty()) {
        const QString norm = QDir::fromNativeSeparators(m_document.fileName());
        const int mIdx = norm.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
        if (mIdx >= 0) {
            sourceInMaterials = true;
            const QString after = norm.mid(mIdx + 11);
            const QString dirPart = QFileInfo(after).path();
            if (dirPart != QLatin1String("."))
                initialSubdir = dirPart;
        }
    }
    if (initialSubdir.isEmpty()) {
        initialSubdir = QDir::fromNativeSeparators(target.relativeTexturePrefix).trimmed();
        while (initialSubdir.startsWith(QLatin1Char('/'))) initialSubdir.remove(0, 1);
        while (initialSubdir.endsWith(QLatin1Char('/'))) initialSubdir.chop(1);
    }

    qint64 beforeBytes = 0;
    const QVector<TexturePacker::PackInput> inputs = TexturePacker::extractInputsFromDocument(m_document, m_textureRoot, &beforeBytes);
    const bool opaque = m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");

    // Validate that the source project mirrors Fallout 4's Data/ layout (Materials/ and Textures/).
    QStringList layoutWarnings;
    if (m_document.fileName().isEmpty()) {
        layoutWarnings.append(tr("Save the material inside a Materials/ folder first so its relative path can be mirrored."));
    } else if (!sourceInMaterials) {
        layoutWarnings.append(tr("Source material \"%1\" is not inside a Materials/ folder.").arg(docFi.fileName()));
    }
    QStringList badTextures;
    for (const auto& inp : inputs) {
        const QString normTex = QDir::fromNativeSeparators(inp.sourcePath);
        if (!normTex.isEmpty() && !normTex.contains(QStringLiteral("/Textures/"), Qt::CaseInsensitive)) {
            const QString fname = QFileInfo(normTex).fileName();
            if (!badTextures.contains(fname))
                badTextures.append(fname);
        }
    }
    if (!badTextures.isEmpty()) {
        layoutWarnings.append(tr("%1 source texture(s) are not inside a Textures/ folder (e.g. %2).")
            .arg(badTextures.size()).arg(badTextures.first()));
    }
    if (!layoutWarnings.isEmpty()) {
        auto* warnBanner = new QLabel(
            tr("Source folder layout warning: Your source folder should mirror a Fallout 4 Data/ structure (Materials/ and Textures/).\n%1")
                .arg(layoutWarnings.join(QStringLiteral("\n"))),
            &dialog);
        warnBanner->setWordWrap(true);
        warnBanner->setStyleSheet(QStringLiteral(
            "QLabel { background: #3b2f17; color: #f5d08a; border: 1px solid #8a6420; border-radius: 4px; padding: 6px 8px; }"));
        outer->addWidget(warnBanner);
    }

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(6);
    form->setVerticalSpacing(6);

    // Saved Mod / Data folders list (persisted in QSettings).
    QSettings settings;
    QStringList savedModFolders = settings.value(QStringLiteral("Compile/modFolders")).toStringList();
    if (!target.modFolder.isEmpty() && !savedModFolders.contains(target.modFolder, Qt::CaseInsensitive)) {
        savedModFolders.prepend(target.modFolder);
        settings.setValue(QStringLiteral("Compile/modFolders"), savedModFolders);
    }
    if (target.modFolder.isEmpty() && !savedModFolders.isEmpty())
        target.modFolder = savedModFolders.first();

    auto* modRow = new QHBoxLayout();
    modRow->setSpacing(6);
    auto* modCombo = new QComboBox(&dialog);
    modCombo->setEditable(false);
    auto populateModCombo = [&](const QString& selectPath) {
        const QSignalBlocker b(modCombo);
        modCombo->clear();
        for (const QString& f : savedModFolders)
            modCombo->addItem(QDir::toNativeSeparators(f), f);
        int idx = 0;
        if (!selectPath.isEmpty()) {
            for (int i = 0; i < modCombo->count(); ++i) {
                if (modCombo->itemData(i).toString().compare(selectPath, Qt::CaseInsensitive) == 0) {
                    idx = i;
                    break;
                }
            }
        }
        if (modCombo->count() > 0)
            modCombo->setCurrentIndex(idx);
    };
    populateModCombo(target.modFolder);

    auto* addModBtn = new QPushButton(tr("Add…"), &dialog);
    addModBtn->setToolTip(tr("Select a Mod / Fallout 4 Data folder (outputs go to Materials/ and Textures/ inside it)."));
    auto* removeModBtn = new QPushButton(tr("−"), &dialog);
    removeModBtn->setObjectName(QStringLiteral("SquareIconButton"));
    removeModBtn->setFixedSize(26, 26);
    removeModBtn->setToolTip(tr("Remove the selected mod folder from the saved list."));
    modRow->addWidget(modCombo, 1);
    modRow->addWidget(addModBtn);
    modRow->addWidget(removeModBtn);
    form->addRow(tr("Mod / Data folder"), modRow);

    auto* resolvedPathsLabel = new QLabel(&dialog);
    resolvedPathsLabel->setObjectName(QStringLiteral("Muted"));
    resolvedPathsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("Resolved output"), resolvedPathsLabel);
    auto* overrideMatCheck = new QCheckBox(tr("Override material folder"), &dialog);
    auto* overrideMatRow = new QHBoxLayout();
    overrideMatRow->setSpacing(6);
    auto* overrideMatEdit = new QLineEdit(&dialog);
    overrideMatEdit->setPlaceholderText(tr("Uses mirrored Mod / Data folder when unchecked"));
    auto* overrideMatBrowse = new QPushButton(tr("Browse…"), &dialog);
    overrideMatRow->addWidget(overrideMatEdit, 1);
    overrideMatRow->addWidget(overrideMatBrowse);
    form->addRow(overrideMatCheck, overrideMatRow);

    auto* overrideTexCheck = new QCheckBox(tr("Override textures folder"), &dialog);
    auto* overrideTexRow = new QHBoxLayout();
    overrideTexRow->setSpacing(6);
    auto* overrideTexEdit = new QLineEdit(&dialog);
    overrideTexEdit->setPlaceholderText(tr("Uses mirrored Mod / Data folder when unchecked"));
    auto* overrideTexBrowse = new QPushButton(tr("Browse…"), &dialog);
    overrideTexRow->addWidget(overrideTexEdit, 1);
    overrideTexRow->addWidget(overrideTexBrowse);
    form->addRow(overrideTexCheck, overrideTexRow);
    outer->addLayout(form);

    const QString mirroredSubdir = initialSubdir;
    auto currentModRoot = [&]() -> QString {
        return modCombo->currentIndex() >= 0 ? modCombo->currentData().toString().trimmed() : QString();
    };
    {
        const QString root0 = currentModRoot();
        const QString defaultMatDir = root0.isEmpty() ? QString()
            : QDir::cleanPath(root0 + QStringLiteral("/Materials") + (mirroredSubdir.isEmpty() ? QString() : (QStringLiteral("/") + mirroredSubdir)));
        const QString defaultTexDir = root0.isEmpty() ? QString()
            : QDir::cleanPath(root0 + QStringLiteral("/Textures") + (mirroredSubdir.isEmpty() ? QString() : (QStringLiteral("/") + mirroredSubdir)));
        const QString savedMatDir = target.outputPbrmPath.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(target.outputPbrmPath).absolutePath());
        const QString savedTexDir = target.outputTextureDir.isEmpty() ? QString() : QDir::cleanPath(target.outputTextureDir);
        const bool matOverridden = !savedMatDir.isEmpty() && savedMatDir.compare(defaultMatDir, Qt::CaseInsensitive) != 0;
        const bool texOverridden = !savedTexDir.isEmpty() && savedTexDir.compare(defaultTexDir, Qt::CaseInsensitive) != 0;
        overrideMatCheck->setChecked(matOverridden);
        if (matOverridden) overrideMatEdit->setText(QDir::toNativeSeparators(savedMatDir));
        overrideMatEdit->setEnabled(matOverridden);
        overrideMatBrowse->setEnabled(matOverridden);
        overrideTexCheck->setChecked(texOverridden);
        if (texOverridden) overrideTexEdit->setText(QDir::toNativeSeparators(savedTexDir));
        overrideTexEdit->setEnabled(texOverridden);
        overrideTexBrowse->setEnabled(texOverridden);
    }
    auto mirroredPbrmPath = [&]() -> QString {
        const QString modRoot = currentModRoot();
        if (modRoot.isEmpty()) return QString();
        const QDir modDir(modRoot);
        return QDir::cleanPath(mirroredSubdir.isEmpty()
            ? modDir.filePath(QStringLiteral("Materials/") + materialBaseName + QStringLiteral(".pbrm"))
            : modDir.filePath(QStringLiteral("Materials/") + mirroredSubdir + QLatin1Char('/') + materialBaseName + QStringLiteral(".pbrm")));
    };
    auto mirroredTexDir = [&]() -> QString {
        const QString modRoot = currentModRoot();
        if (modRoot.isEmpty()) return QString();
        const QDir modDir(modRoot);
        return QDir::cleanPath(mirroredSubdir.isEmpty()
            ? modDir.filePath(QStringLiteral("Textures"))
            : modDir.filePath(QStringLiteral("Textures/") + mirroredSubdir));
    };
    auto resolvedPbrmPath = [&]() -> QString {
        if (overrideMatCheck->isChecked() && !overrideMatEdit->text().trimmed().isEmpty())
            return QDir::cleanPath(QDir(overrideMatEdit->text().trimmed()).filePath(materialBaseName + QStringLiteral(".pbrm")));
        return mirroredPbrmPath();
    };
    auto resolvedTexDir = [&]() -> QString {
        if (overrideTexCheck->isChecked() && !overrideTexEdit->text().trimmed().isEmpty())
            return QDir::cleanPath(overrideTexEdit->text().trimmed());
        return mirroredTexDir();
    };
    auto resolvedRelPrefix = [&]() -> QString {
        if (overrideTexCheck->isChecked() && !overrideTexEdit->text().trimmed().isEmpty()) {
            const QString norm = QDir::fromNativeSeparators(QDir::cleanPath(overrideTexEdit->text().trimmed()));
            const int tIdx = norm.indexOf(QStringLiteral("/Textures/"), 0, Qt::CaseInsensitive);
            if (tIdx >= 0) {
                QString sub = norm.mid(tIdx + 10);
                while (sub.startsWith(QLatin1Char('/'))) sub.remove(0, 1);
                while (sub.endsWith(QLatin1Char('/'))) sub.chop(1);
                return sub.isEmpty() ? QString() : (sub + QLatin1Char('/'));
            }
        }
        return mirroredSubdir.isEmpty() ? QString() : (mirroredSubdir + QLatin1Char('/'));
    };

    connect(overrideMatBrowse, &QPushButton::clicked, &dialog, [&]() {
        const QString start = !overrideMatEdit->text().trimmed().isEmpty()
            ? overrideMatEdit->text().trimmed()
            : QFileInfo(mirroredPbrmPath()).absolutePath();
        const QString d = QFileDialog::getExistingDirectory(&dialog, tr("Select Material output folder"), start);
        if (!d.isEmpty()) overrideMatEdit->setText(QDir::toNativeSeparators(d));
    });
    connect(overrideTexBrowse, &QPushButton::clicked, &dialog, [&]() {
        const QString start = !overrideTexEdit->text().trimmed().isEmpty()
            ? overrideTexEdit->text().trimmed()
            : mirroredTexDir();
        const QString d = QFileDialog::getExistingDirectory(&dialog, tr("Select Textures output folder"), start);
        if (!d.isEmpty()) overrideTexEdit->setText(QDir::toNativeSeparators(d));
    });

    auto* optRow = new QHBoxLayout();
    auto* optBcAlpha = new QCheckBox(tr("Pack lone channel into Opaque BaseColor.A"), &dialog);
    optBcAlpha->setChecked(target.packIntoOpaqueBaseColorAlpha);
    auto* optCross = new QCheckBox(tr("Cross-slot bin-packing"), &dialog);
    optCross->setChecked(target.allowCrossSlotPacking);
    auto* optFold = new QCheckBox(tr("Auto-fold uniform channels"), &dialog);
    optFold->setChecked(target.foldConstantChannels);
    auto* optToksvig = new QCheckBox(tr("Toksvig roughness mips"), &dialog);
    optToksvig->setChecked(target.toksvigRoughnessMips);
    optRow->addWidget(optBcAlpha);
    optRow->addWidget(optCross);
    optRow->addWidget(optFold);
    optRow->addWidget(optToksvig);
    outer->addLayout(optRow);

    auto* grayRow = new QHBoxLayout();
    auto* grayLabel = new QLabel(tr("Grayscale Base Color tolerance:"), &dialog);
    auto* graySlider = new QSlider(Qt::Horizontal, &dialog);
    graySlider->setRange(0, 12);
    graySlider->setValue(std::clamp(target.grayscaleChromaThreshold, 0, 12));
    graySlider->setToolTip(tr("Auto-pack monochrome Base Color as 1 channel (BC4/BC5). 0 = Off, 1 = Strict lossless, 4–6 = Ignores BC1/BC7/JPG compression noise."));
    auto* grayValLabel = new QLabel(&dialog);
    grayValLabel->setMinimumWidth(90);
    auto updateGrayLabel = [grayValLabel](int v) {
        grayValLabel->setText(v == 0 ? QObject::tr("Off") : QObject::tr("%1 / 255").arg(v));
    };
    updateGrayLabel(graySlider->value());
    grayRow->addWidget(grayLabel);
    grayRow->addWidget(graySlider, 1);
    grayRow->addWidget(grayValLabel);
    outer->addLayout(grayRow);

    auto* normPackRow = new QHBoxLayout();
    auto* normPackLabel = new QLabel(tr("Packing profile:"), &dialog);
    auto* normPackCombo = new QComboBox(&dialog);
    normPackCombo->addItem(tr("Quality — Pure BC5 + Bleed Guards (Recommended)"), int(TexturePacker::NormalPackMode::PureBc5));
    normPackCombo->addItem(tr("Auto — Balanced (BC5 for fine detail, BC7 for smooth)"), int(TexturePacker::NormalPackMode::SmartAuto));
    normPackCombo->addItem(tr("Compact — Smallest Size (Always BC7)"), int(TexturePacker::NormalPackMode::AlwaysPack));
    const int normIdx = normPackCombo->findData(int(target.normalPackMode));
    normPackCombo->setCurrentIndex(normIdx >= 0 ? normIdx : 0);
    normPackCombo->setToolTip(tr("Quality keeps normals in pure BC5 and isolates height, emission mask, thin-film, and metalness from shared BC7 RGB channels. Auto keeps the same bleed guards and packs smooth, non-glossy normals into BC7 when it cuts a texture. Compact packs everything into the fewest possible BC7 textures."));
    normPackRow->addWidget(normPackLabel);
    normPackRow->addWidget(normPackCombo, 1);
    outer->addLayout(normPackRow);

    auto* tree = new QTreeWidget(&dialog);
    tree->setHeaderLabels({tr("Output DDS"), tr("Format"), tr("Size"), tr("Packed Channels"), tr("Est. VRAM"), tr("Status")});
    tree->setRootIsDecorated(false);
    tree->setAlternatingRowColors(true);
    outer->addWidget(tree, 1);

    auto* summaryLabel = new QLabel(&dialog);
    summaryLabel->setObjectName(QStringLiteral("Muted"));
    outer->addWidget(summaryLabel);

    TexturePacker::PackPlan currentPlan;
    TexturePacker::PackOptions currentOptions;

    auto* buttons = new QDialogButtonBox(&dialog);
    auto* compileActionBtn = buttons->addButton(tr("Compile && Deploy"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Cancel);

    auto rebuildPlan = [&]() {
        const QString outPbrm = resolvedPbrmPath();
        const QString outTex = resolvedTexDir();
        const QString relPref = resolvedRelPrefix();
        const bool hasMod = !currentModRoot().isEmpty();
        const bool canCompile = !outPbrm.isEmpty() && !outTex.isEmpty();
        compileActionBtn->setEnabled(canCompile);
        removeModBtn->setEnabled(hasMod);
        if (canCompile) {
            resolvedPathsLabel->setText(QStringLiteral("Material: %1\nTextures: %2")
                .arg(QDir::toNativeSeparators(outPbrm), QDir::toNativeSeparators(outTex)));
        } else {
            resolvedPathsLabel->setText(tr("Click \"Add…\" to select a Mod / Data folder."));
        }

        currentOptions = TexturePacker::PackOptions{};
        currentOptions.baseName = materialBaseName;
        currentOptions.outputTextureDir = outTex;
        currentOptions.relativeTexturePrefix = relPref;
        currentOptions.opaqueBaseColor = opaque;
        currentOptions.packIntoOpaqueBaseColorAlpha = optBcAlpha->isChecked();
        currentOptions.normalPackMode = static_cast<TexturePacker::NormalPackMode>(normPackCombo->currentData().toInt());
        currentOptions.packIntoNormalBA = (currentOptions.normalPackMode != TexturePacker::NormalPackMode::PureBc5);
        currentOptions.allowCrossSlotPacking = optCross->isChecked();
        currentOptions.foldConstantChannels = optFold->isChecked();
        currentOptions.toksvigRoughnessMips = optToksvig->isChecked();
        currentOptions.grayscaleChromaThreshold = graySlider->value();
        currentOptions.previousOutputHashes = target.lastOutputHashes;

        currentPlan = TexturePacker::planPack(inputs, currentOptions);
        TexturePacker::deduplicateAgainstModFolder(currentPlan, resolvedPbrmPath(), currentOptions.outputTextureDir);
        currentPlan.beforeBytes = beforeBytes;

        tree->clear();
        for (const auto& out : currentPlan.outputs) {
            QStringList chDesc;
            for (const auto& a : out.assignments)
                chDesc.append(QStringLiteral("%1=%2").arg(a.dstSwizzle.toUpper(), a.paramName));
            const QString vramStr = out.linked
                ? tr("Shared (0 new)")
                : QStringLiteral("%1 MiB").arg(double(out.estimatedBytes) / (1024.0 * 1024.0), 0, 'f', 2);
            const QString sizeStr = (out.width > 0 && out.height > 0)
                ? QStringLiteral("%1×%2").arg(out.width).arg(out.height)
                : tr("External");
            auto* item = new QTreeWidgetItem(tree, {
                out.linked ? out.relativePath : out.fileName,
                out.linked ? tr("Linked DDS") : TexturePacker::formatLabel(out.format),
                sizeStr,
                chDesc.join(QStringLiteral(", ")),
                vramStr,
                out.linked ? tr("Linked (pass-through)") : (out.upToDate ? tr("Up to date (skip)") : tr("Encode"))
            });
            Q_UNUSED(item);
        }
        for (int c = 0; c < 6; ++c)
            tree->resizeColumnToContents(c);

        const double beforeMib = double(beforeBytes) / (1024.0 * 1024.0);
        const double afterMib = double(currentPlan.afterBytes) / (1024.0 * 1024.0);
        const double pct = beforeBytes > 0 ? (100.0 * double(beforeBytes - currentPlan.afterBytes) / double(beforeBytes)) : 0.0;
        summaryLabel->setText(tr("Active inputs: %1 - Outputs: %2 DDS - Folded constant channels: %3 - Before: %4 MiB → After: %5 MiB (%6% saved)")
            .arg(inputs.size()).arg(currentPlan.outputs.size()).arg(currentPlan.foldedConstants.size())
            .arg(beforeMib, 0, 'f', 2).arg(afterMib, 0, 'f', 2).arg(pct, 0, 'f', 1));
    };

    connect(modCombo, &QComboBox::currentIndexChanged, &dialog, rebuildPlan);
    connect(overrideMatCheck, &QCheckBox::toggled, &dialog, [overrideMatEdit, overrideMatBrowse, &rebuildPlan](bool on) {
        overrideMatEdit->setEnabled(on);
        overrideMatBrowse->setEnabled(on);
        rebuildPlan();
    });
    connect(overrideTexCheck, &QCheckBox::toggled, &dialog, [overrideTexEdit, overrideTexBrowse, &rebuildPlan](bool on) {
        overrideTexEdit->setEnabled(on);
        overrideTexBrowse->setEnabled(on);
        rebuildPlan();
    });
    connect(overrideMatEdit, &QLineEdit::textChanged, &dialog, rebuildPlan);
    connect(overrideTexEdit, &QLineEdit::textChanged, &dialog, rebuildPlan);
    connect(optBcAlpha, &QCheckBox::toggled, &dialog, rebuildPlan);
    connect(optCross, &QCheckBox::toggled, &dialog, rebuildPlan);
    connect(optFold, &QCheckBox::toggled, &dialog, rebuildPlan);
    connect(optToksvig, &QCheckBox::toggled, &dialog, rebuildPlan);
    connect(graySlider, &QSlider::valueChanged, &dialog, [&](int v) {
        updateGrayLabel(v);
        rebuildPlan();
    });
    connect(normPackCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) {
        rebuildPlan();
    });

    connect(addModBtn, &QPushButton::clicked, &dialog, [&]() {
        const QString dir = QFileDialog::getExistingDirectory(&dialog, tr("Select Mod / Fallout 4 Data folder"),
            !currentModRoot().isEmpty() ? currentModRoot() : m_recentDirectory);
        if (dir.isEmpty()) return;
        const QString native = QDir::toNativeSeparators(dir);
        if (!savedModFolders.contains(native, Qt::CaseInsensitive)) {
            savedModFolders.append(native);
            QSettings().setValue(QStringLiteral("Compile/modFolders"), savedModFolders);
        }
        populateModCombo(native);
        rebuildPlan();
    });
    connect(removeModBtn, &QPushButton::clicked, &dialog, [&]() {
        const int idx = modCombo->currentIndex();
        if (idx < 0) return;
        const QString doomed = modCombo->itemData(idx).toString();
        savedModFolders.removeAll(doomed);
        QSettings().setValue(QStringLiteral("Compile/modFolders"), savedModFolders);
        populateModCombo(savedModFolders.isEmpty() ? QString() : savedModFolders.first());
        rebuildPlan();
    });

    rebuildPlan();

    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(compileActionBtn, &QPushButton::clicked, &dialog, [&]() {
        const QString outPbrmPath = resolvedPbrmPath();
        if (outPbrmPath.isEmpty()) return;
        QSet<QString> protectedStale;
        if (!confirmCompileSafetyWarnings(&dialog, outPbrmPath, m_document.fileName(), inputs, currentPlan, m_browserRoot, &protectedStale))
            return;
        QStringList removablePrev;
        for (const QString& prev : target.lastCompiledFiles) {
            if (!protectedStale.contains(prev.toLower()))
                removablePrev.append(prev);
        }
        QApplication::setOverrideCursor(Qt::WaitCursor);
        QString err;
        QStringList removedStale;
        int skipped = 0;
        const bool okPack = TexturePacker::executePack(currentPlan, inputs, currentOptions,
            removablePrev, &removedStale, &skipped, &err);
        bool okSave = okPack && TexturePacker::saveCompiledV7(outPbrmPath, m_document, currentPlan, &err);
        if (okSave) {
            const QString hsSetting = m_document.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString().trimmed();
            if (!hsSetting.isEmpty()) {
                QString srcHs = hsSetting;
                if (!QFileInfo(srcHs).isAbsolute() && !m_document.fileName().isEmpty())
                    srcHs = QFileInfo(m_document.fileName()).absoluteDir().filePath(hsSetting);
                if (QFileInfo::exists(srcHs)) {
                    const QFileInfo outPbrm(outPbrmPath);
                    const QString dstHs = outPbrm.absoluteDir().filePath(outPbrm.completeBaseName() + QStringLiteral(".hotspot"));
                    if (QFileInfo(srcHs).canonicalFilePath() != QFileInfo(dstHs).canonicalFilePath()) {
                        QFile::remove(dstHs);
                        QFile::copy(srcHs, dstHs);
                    }
                }
            }
        }
        QApplication::restoreOverrideCursor();
        if (!okSave) {
            QMessageBox::critical(&dialog, tr("Compile failed"), err);
            return;
        }
        if (isSourceFile) {
            target.modFolder = currentModRoot();
            target.baseName = currentOptions.baseName;
            target.outputPbrmPath = outPbrmPath;
            target.outputTextureDir = currentOptions.outputTextureDir;
            target.relativeTexturePrefix = currentOptions.relativeTexturePrefix;
            target.packIntoOpaqueBaseColorAlpha = currentOptions.packIntoOpaqueBaseColorAlpha;
            target.normalPackMode = currentOptions.normalPackMode;
            target.packIntoNormalBA = currentOptions.packIntoNormalBA;
            target.allowCrossSlotPacking = currentOptions.allowCrossSlotPacking;
            target.foldConstantChannels = currentOptions.foldConstantChannels;
            target.toksvigRoughnessMips = currentOptions.toksvigRoughnessMips;
            target.grayscaleChromaThreshold = currentOptions.grayscaleChromaThreshold;
            target.lastCompiledFiles.clear();
            target.lastOutputHashes.clear();
            for (const auto& out : currentPlan.outputs) {
                if (out.linked) continue;
                target.lastCompiledFiles.append(out.fileName);
                target.lastOutputHashes.insert(out.fileName, out.contentHash);
            }
            TexturePacker::saveSourceFile(m_document.fileName(), m_document, target);
        }
        statusBar()->showMessage(tr("Compiled %1 DDS (%2 skipped, %3 stale removed) → %4")
            .arg(currentPlan.outputs.size()).arg(skipped).arg(removedStale.size())
            .arg(QFileInfo(outPbrmPath).fileName()), 7000);
        dialog.accept();
    });
    outer->addWidget(buttons);
    dialog.exec();
}

void MainWindow::quickRecompile()
{
    if (isCompiledReadOnly()) {
        decompileToSourceDialog();
        return;
    }
    const bool isSourceFile = m_document.fileName().endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
    TexturePacker::SourceCompileTarget target;
    if (!isSourceFile || !TexturePacker::loadSourceFile(m_document.fileName(), nullptr, &target)
        || target.outputPbrmPath.isEmpty() || target.outputTextureDir.isEmpty()) {
        showCompileDialog();
        return;
    }

    const QVector<TexturePacker::PackInput> inputs = TexturePacker::extractInputsFromDocument(m_document, m_textureRoot);
    TexturePacker::PackOptions opts;
    opts.baseName = target.baseName.isEmpty() ? QFileInfo(m_document.fileName()).completeBaseName() : target.baseName;
    opts.outputTextureDir = target.outputTextureDir;
    opts.relativeTexturePrefix = target.relativeTexturePrefix;
    opts.opaqueBaseColor = m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
    opts.packIntoOpaqueBaseColorAlpha = target.packIntoOpaqueBaseColorAlpha;
    opts.packIntoNormalBA = target.packIntoNormalBA;
    opts.normalPackMode = target.normalPackMode;
    opts.allowCrossSlotPacking = target.allowCrossSlotPacking;
    opts.foldConstantChannels = target.foldConstantChannels;
    opts.toksvigRoughnessMips = target.toksvigRoughnessMips;
    opts.grayscaleChromaThreshold = target.grayscaleChromaThreshold;
    opts.previousOutputHashes = target.lastOutputHashes;

    TexturePacker::PackPlan plan = TexturePacker::planPack(inputs, opts);
    TexturePacker::deduplicateAgainstModFolder(plan, target.outputPbrmPath, opts.outputTextureDir);
    QSet<QString> protectedStale;
    if (!confirmCompileSafetyWarnings(this, target.outputPbrmPath, m_document.fileName(), inputs, plan, m_browserRoot, &protectedStale))
        return;
    QStringList removablePrev;
    for (const QString& prev : target.lastCompiledFiles) {
        if (!protectedStale.contains(prev.toLower()))
            removablePrev.append(prev);
    }
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString err;
    QStringList removedStale;
    int skipped = 0;
    const bool okPack = TexturePacker::executePack(plan, inputs, opts, removablePrev, &removedStale, &skipped, &err);
    const bool okSave = okPack && TexturePacker::saveCompiledV7(target.outputPbrmPath, m_document, plan, &err);
    if (okSave) {
        const QString hsSetting = m_document.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString().trimmed();
        if (!hsSetting.isEmpty()) {
            QString srcHs = hsSetting;
            if (!QFileInfo(srcHs).isAbsolute() && !m_document.fileName().isEmpty())
                srcHs = QFileInfo(m_document.fileName()).absoluteDir().filePath(hsSetting);
            if (QFileInfo::exists(srcHs)) {
                const QFileInfo outPbrm(target.outputPbrmPath);
                const QString dstHs = outPbrm.absoluteDir().filePath(outPbrm.completeBaseName() + QStringLiteral(".hotspot"));
                if (QFileInfo(srcHs).canonicalFilePath() != QFileInfo(dstHs).canonicalFilePath()) {
                    QFile::remove(dstHs);
                    QFile::copy(srcHs, dstHs);
                }
            }
        }
    }
    QApplication::restoreOverrideCursor();
    if (!okSave) {
        QMessageBox::critical(this, tr("Quick Recompile failed"), err);
        return;
    }
    target.lastCompiledFiles.clear();
    target.lastOutputHashes.clear();
    for (const auto& out : plan.outputs) {
        if (out.linked) continue;
        target.lastCompiledFiles.append(out.fileName);
        target.lastOutputHashes.insert(out.fileName, out.contentHash);
    }
    TexturePacker::saveSourceFile(m_document.fileName(), m_document, target);
    statusBar()->showMessage(tr("Quick Recompiled %1 DDS (%2 skipped, %3 stale removed) → %4")
        .arg(plan.outputs.size()).arg(skipped).arg(removedStale.size())
        .arg(QFileInfo(target.outputPbrmPath).fileName()), 7000);
}

void MainWindow::decompileToSourceDialog()
{
    const QString outDir = QFileDialog::getExistingDirectory(this,
        tr("Choose working folder for unpacked PNGs & .pbrmsrc"), m_recentDirectory);
    if (outDir.isEmpty())
        return;

    const QFileInfo fi(m_document.fileName());
    const QString baseName = fi.completeBaseName().isEmpty() ? QStringLiteral("Material") : fi.completeBaseName();

    QApplication::setOverrideCursor(Qt::WaitCursor);
    QString srcPath;
    int extracted = 0;
    QString err;
    const bool ok = TexturePacker::decompileToSource(m_document, m_textureRoot, outDir, baseName, &srcPath, &extracted, &err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        QMessageBox::critical(this, tr("Decompile failed"), err);
        return;
    }
    statusBar()->showMessage(tr("Decompiled %1 channel(s) to %2").arg(extracted).arg(QFileInfo(srcPath).fileName()), 6000);
    if (QMessageBox::question(this, tr("Decompile complete"),
            tr("Unpacked %1 lossless PNG map(s) and created:\n%2\n\nOpen this .pbrmsrc in a new tab now?").arg(extracted).arg(srcPath),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
        openFile(srcPath);
    }
}
