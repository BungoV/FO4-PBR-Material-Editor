#include "mainwindow.h"

#include "bgsmreader.h"
#include "colorpicker.h"
#include "colorrampwidget.h"
#include "disclosureicon.h"
#include "dragnumericedit.h"
#include "mainwindow_detail.h"
#include "materialpreviewwidget.h"
#include "normaltoao.h"
#include "openpbrinputcard.h"
#include "previewenvironmentsettings.h"
#include "texturearchive.h"
#include "texturebrowserdialog.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "wheelfocusguard.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QClipboard>
#include <QDateTime>
#include <QDirIterator>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QPlainTextEdit>
#include <QProcess>
#include <QProgressBar>
#include <QUrl>
#include <QWindow>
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
#include <QPointer>
#include <QThreadPool>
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
#include <QWidgetAction>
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

class ConnectedButtonMenu final : public QMenu {
public:
    explicit ConnectedButtonMenu(QWidget* anchor) : QMenu(anchor), m_anchor(anchor) {
        setProperty("barMenu", true);
    }
protected:
    void showEvent(QShowEvent* e) override {
        QMenu::showEvent(e);
        m_joinLeft = -1;
        m_joinRight = -1;
        if (!m_anchor) return;
        const QRect btnGlobal(m_anchor->mapToGlobal(QPoint(0, 0)), m_anchor->size());
        if (pos().y() >= btnGlobal.bottom() - 2) {
            move(btnGlobal.left(), btnGlobal.bottom());
            m_joinLeft = 1;
            m_joinRight = qMin(width() - 2, btnGlobal.width() - 2);
        }
        update();
    }
    void paintEvent(QPaintEvent* e) override {
        QMenu::paintEvent(e);
        if (m_joinLeft >= 0 && m_joinRight >= m_joinLeft) {
            QPainter p(this);
            p.fillRect(QRect(m_joinLeft, 0, m_joinRight - m_joinLeft + 1, 2), QColor(0x26, 0x28, 0x2d));
        }
    }
private:
    QWidget* m_anchor = nullptr;
    int m_joinLeft = -1;
    int m_joinRight = -1;
};

void paintFormatBadgeBox(QPainter& p) {
    const QRectF box(0.75, 0.75, 14.5, 14.5);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(0x9a, 0xb2, 0xd8, 175), 0.95));
    p.drawRoundedRect(box, 3.0, 3.0);
}

QIcon makeFormatMatIcon(const QColor& accent) {
    auto render = [&](bool withBox) {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (withBox) paintFormatBadgeBox(p);
        const QRectF circle(3.4, 3.4, 9.2, 9.2);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawPie(circle, 0 * 16, 90 * 16);
        p.drawPie(circle, 180 * 16, 90 * 16);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(accent, 1.15));
        p.drawEllipse(circle);
        return pm;
    };
    QIcon icon;
    icon.addPixmap(render(false), QIcon::Normal);
    icon.addPixmap(render(true), QIcon::Selected);
    return icon;
}

QIcon makeFormatMeshIcon() {
    auto render = [&](bool withBox) {
        QPixmap pm(32, 32);
        pm.setDevicePixelRatio(2.0);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (withBox) paintFormatBadgeBox(p);
        const QColor accent(0xe6, 0x91, 0x45);
        const QPointF top(8.0, 3.4);
        const QPointF ur(11.9, 5.7);
        const QPointF lr(11.9, 10.3);
        const QPointF bot(8.0, 12.6);
        const QPointF ll(4.1, 10.3);
        const QPointF ul(4.1, 5.7);
        const QPointF ctr(8.0, 8.0);
        // Subtle shaded top face for instant 3D cube legibility at 16px
        QPolygonF topFace;
        topFace << top << ur << ctr << ul;
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0xe6, 0x91, 0x45, 70));
        p.drawPolygon(topFace);
        // Outer hexagon + 3 inner isometric edges
        QPolygonF hex;
        hex << top << ur << lr << bot << ll << ul;
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(accent, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolygon(hex);
        p.setPen(QPen(accent, 1.15, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(ul, ctr);
        p.drawLine(ur, ctr);
        p.drawLine(ctr, bot);
        return pm;
    };
    QIcon icon;
    icon.addPixmap(render(false), QIcon::Normal);
    icon.addPixmap(render(true), QIcon::Selected);
    return icon;
}

class CheckableIconMenuRow final : public QWidget {
public:
    CheckableIconMenuRow(const QIcon& icon, const QString& text, bool checked,
                         std::function<void(bool)> onToggle, QWidget* parent = nullptr)
        : QWidget(parent), m_icon(icon), m_text(text), m_checked(checked), m_onToggle(std::move(onToggle))
    {
        setMouseTracking(true);
        setFixedHeight(26);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    void setChecked(bool checked) {
        if (m_checked == checked) return;
        m_checked = checked;
        update();
    }
    QSize sizeHint() const override {
        const QFontMetrics fm(font());
        return QSize(10 + 14 + 6 + 16 + 7 + fm.horizontalAdvance(m_text) + 18, 26);
    }
protected:
    void enterEvent(QEnterEvent*) override { m_hovered = true; update(); }
    void leaveEvent(QEvent*) override { m_hovered = false; update(); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos())) {
            m_checked = !m_checked;
            update();
            if (m_onToggle) m_onToggle(m_checked);
        }
        e->accept();
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (m_hovered) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0x3d, 0x6f, 0x9f));
            p.drawRoundedRect(rect(), 4.0, 4.0);
        }
        const int cy = height() / 2;
        if (m_checked) {
            p.setPen(QPen(QColor(0xf0, 0xf2, 0xf5), 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawLine(QPointF(10.5, cy + 0.2), QPointF(13.2, cy + 2.9));
            p.drawLine(QPointF(13.2, cy + 2.9), QPointF(18.5, cy - 2.8));
        }
        m_icon.paint(&p, QRect(27, cy - 8, 16, 16));
        p.setPen(m_hovered ? QColor(0xff, 0xff, 0xff) : QColor(0xe6, 0xe8, 0xeb));
        p.drawText(QRect(50, 0, width() - 56, height()), Qt::AlignVCenter | Qt::AlignLeft, m_text);
    }
private:
    QIcon m_icon;
    QString m_text;
    bool m_checked = true;
    bool m_hovered = false;
    std::function<void(bool)> m_onToggle;
};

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


namespace {
void buildPbrFromLegacyBgsm(const Bgsm::Material& mat,
                            const QString& srcPath,
                            bool isSavedSrc,
                            const QString& cleanOut,
                            const QString& texRoot,
                            Pbr::MaterialDocument* outDoc,
                            TexturePacker::SourceCompileTarget* outTarget);
} // namespace

MainWindow::MainWindow(QWidget* parent, bool deferInitialWorkspace)
    : QMainWindow(parent)
{
    {
        QPalette pal = palette();
        pal.setColor(QPalette::Window, QColor(0x1e, 0x20, 0x24));
        pal.setColor(QPalette::Base, QColor(0x28, 0x2a, 0x2e));
        setPalette(pal);
        setAutoFillBackground(true);
    }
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
        m_browserRoot = QDir::cleanPath(QDir::fromNativeSeparators(path));
        m_browserRoots = {m_browserRoot};
        QSettings settings;
        settings.setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        settings.setValue(QStringLiteral("Browser/workspaceFolders"), m_browserRoots);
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
    // Fallback OS window move/maximize handler in case WM_NCHITTEST is bypassed by a child widget
    class TitleBarDragFilter : public QObject {
    public:
        TitleBarDragFilter(QWidget* tb, QMenuBar* mb, QWidget* ctrl, QMainWindow* win)
            : QObject(tb), m_tb(tb), m_mb(mb), m_ctrl(ctrl), m_win(win) {}
    protected:
        bool eventFilter(QObject*, QEvent* ev) override {
            if (ev->type() == QEvent::MouseButtonPress) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (me->button() == Qt::LeftButton && !onInteractiveChild(me->position().toPoint())) {
                    if (QWindow* wh = m_win->windowHandle()) {
                        wh->startSystemMove();
                        return true;
                    }
                }
            } else if (ev->type() == QEvent::MouseButtonDblClick) {
                auto* me = static_cast<QMouseEvent*>(ev);
                if (me->button() == Qt::LeftButton && !onInteractiveChild(me->position().toPoint())) {
                    m_win->isMaximized() ? m_win->showNormal() : m_win->showMaximized();
                    return true;
                }
            }
            return false;
        }
    private:
        bool onInteractiveChild(const QPoint& p) const {
            if (m_ctrl && m_ctrl->geometry().contains(p)) return true;
            if (m_mb && m_mb->geometry().contains(p) && m_mb->actionAt(m_mb->mapFrom(m_tb, p)) != nullptr) return true;
            return false;
        }
        QWidget* m_tb; QMenuBar* m_mb; QWidget* m_ctrl; QMainWindow* m_win;
    };
    m_titleBar->installEventFilter(new TitleBarDragFilter(m_titleBar, m_menuBar, controls, this));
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
        if (msg->message == WM_ERASEBKGND) {
            static HBRUSH s_darkBrush = CreateSolidBrush(RGB(0x1e, 0x20, 0x24));
            RECT rc{};
            GetClientRect(msg->hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(msg->wParam), &rc, s_darkBrush);
            *result = 1;
            return true;
        }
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
    root->setContentsMargins(3, 0, 3, 0);
    root->setSpacing(3);

    auto* topRow = new QHBoxLayout();
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(3);

    auto* topBar = new QFrame(central);
    topBar->setObjectName(QStringLiteral("TopBar"));
    auto* top = new QHBoxLayout(topBar);
    top->setContentsMargins(6, 6, 6, 6);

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
        std::function<QString(int)> tabFilePathAt;
        std::function<int()> activeTabIndexFn;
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
                m_dragStartPos = e->position().toPoint();
                m_dragTabIndex = idx;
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
        void mouseMoveEvent(QMouseEvent* e) override {
            if ((e->buttons() & Qt::LeftButton) && m_dragTabIndex >= 0
                && std::abs(e->position().toPoint().y() - m_dragStartPos.y()) >= 18) {
                const int tabIdx = m_dragTabIndex;
                m_dragTabIndex = -1;
                auto* drag = new QDrag(this);
                auto* md = new QMimeData();
                md->setData(QStringLiteral("application/x-fo4-pbrm-tab-index"), QByteArray::number(tabIdx));
                const bool isActive = activeTabIndexFn ? (activeTabIndexFn() == tabIdx) : (tabIdx == currentIndex());
                if (isActive)
                    md->setData(QStringLiteral("application/x-fo4-pbrm-active-material"), QByteArrayLiteral("1"));
                const QString fp = tabFilePathAt ? tabFilePathAt(tabIdx) : QString();
                if (!fp.isEmpty() && QFileInfo::exists(fp))
                    md->setUrls({QUrl::fromLocalFile(fp)});
                drag->setMimeData(md);
                drag->exec(Qt::CopyAction);
                return;
            }
            QTabBar::mouseMoveEvent(e);
        }
        void mouseReleaseEvent(QMouseEvent* e) override {
            m_dragTabIndex = -1;
            QTabBar::mouseReleaseEvent(e);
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
        QPoint m_dragStartPos;
        int m_dragTabIndex = -1;
    };

    auto* multiTabBar = new MultiSelectTabBar(topBar);
    multiTabBar->tabFilePathAt = [this](int idx) -> QString {
        if (idx == m_activeTab) return m_document.fileName();
        if (idx >= 0 && idx < m_tabs.size()) return m_tabs[idx].document.fileName();
        return {};
    };
    multiTabBar->activeTabIndexFn = [this]() { return m_activeTab; };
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
    m_newTabButton->setToolTip(tr("Create a new material tab (.pbrmsrc / .bgsmsrc / .bgemsrc)"));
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
        if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm && m_activeLegacyMat) {
            const bool isSrc = m_activeLegacyPath.startsWith(QStringLiteral("untitled:"))
                || (!m_activeLegacyPath.startsWith(QStringLiteral("ba2://"))
                    && (m_activeLegacyPath.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                        || m_activeLegacyPath.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)));
            if (isSrc) compileLegacyMaterial(false);
            else decompileLegacyMaterial();
            return;
        }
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

    auto* filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(4);
    m_browserFilter = new QLineEdit(browserPanel);
    m_browserFilter->setPlaceholderText(tr("Filter workspace…"));
    m_browserFilter->setClearButtonEnabled(true);
    {
        QSettings st;
        m_filterPbrmSrc = st.value(QStringLiteral("Browser/filterPbrmSrc"), true).toBool();
        m_filterPbrm = st.value(QStringLiteral("Browser/filterPbrm"), true).toBool();
        m_filterBgsmSrc = st.value(QStringLiteral("Browser/filterBgsmSrc"), true).toBool();
        m_filterBgsm = st.value(QStringLiteral("Browser/filterBgsm"), true).toBool();
        m_filterNif = st.value(QStringLiteral("Browser/filterNif"), true).toBool();
    }
    m_browserTypeFilterBtn = new QToolButton(browserPanel);
    m_browserTypeFilterBtn->setObjectName(QStringLiteral("TypeFilterButton"));
    m_browserTypeFilterBtn->setFixedHeight(26);
    m_browserTypeFilterBtn->setToolTip(tr("Filter workspace file types (.pbrmsrc, .pbrm, .bgsmsrc/.bgemsrc, .bgsm/.bgem, .nif)"));
    auto updateTypeFilterBtnLabel = [this]() {
        if (!m_browserTypeFilterBtn) return;
        const int on = int(m_filterPbrmSrc) + int(m_filterPbrm) + int(m_filterBgsmSrc) + int(m_filterBgsm) + int(m_filterNif);
        m_browserTypeFilterBtn->setText(on == 5 ? tr("Filter") : tr("%1/5").arg(on));
        m_browserTypeFilterBtn->setProperty("filterActive", on < 5);
        m_browserTypeFilterBtn->style()->unpolish(m_browserTypeFilterBtn);
        m_browserTypeFilterBtn->style()->polish(m_browserTypeFilterBtn);
    };
    updateTypeFilterBtnLabel();
    auto* typeFilterMenu = new ConnectedButtonMenu(m_browserTypeFilterBtn);
    static const QIcon kTypeIconPbrmSrc = makeFormatMatIcon(QColor(0xd2, 0x65, 0x6f));
    static const QIcon kTypeIconPbrm    = makeFormatMatIcon(QColor(0xe2, 0xb4, 0x6a));
    static const QIcon kTypeIconBgsmSrc = makeFormatMatIcon(QColor(0x5b, 0xc0, 0xbe));
    static const QIcon kTypeIconBgsm    = makeFormatMatIcon(QColor(0x7d, 0x9e, 0xc4));
    static const QIcon kTypeIconNif     = makeFormatMeshIcon();
    auto addTypeToggle = [&](const QIcon& icon, const QString& label, bool* member, const char* key) {
        auto* wa = new QWidgetAction(typeFilterMenu);
        auto* row = new CheckableIconMenuRow(icon, label, *member, [this, member, key, updateTypeFilterBtnLabel](bool checked) {
            *member = checked;
            QSettings().setValue(QString::fromLatin1(key), checked);
            updateTypeFilterBtnLabel();
            rebuildMaterialBrowser();
        }, typeFilterMenu);
        wa->setDefaultWidget(row);
        typeFilterMenu->addAction(wa);
        return row;
    };
    CheckableIconMenuRow* rPbrmSrc = addTypeToggle(kTypeIconPbrmSrc, QStringLiteral(".pbrmsrc"), &m_filterPbrmSrc, "Browser/filterPbrmSrc");
    CheckableIconMenuRow* rPbrm    = addTypeToggle(kTypeIconPbrm,    QStringLiteral(".pbrm"), &m_filterPbrm, "Browser/filterPbrm");
    CheckableIconMenuRow* rBgsmSrc = addTypeToggle(kTypeIconBgsmSrc, QStringLiteral(".bgsmsrc / .bgemsrc"), &m_filterBgsmSrc, "Browser/filterBgsmSrc");
    CheckableIconMenuRow* rBgsm    = addTypeToggle(kTypeIconBgsm,    QStringLiteral(".bgsm / .bgem"), &m_filterBgsm, "Browser/filterBgsm");
    CheckableIconMenuRow* rNif     = addTypeToggle(kTypeIconNif,     QStringLiteral(".nif"), &m_filterNif, "Browser/filterNif");
    typeFilterMenu->addSeparator();
    auto applyPreset = [this, rPbrmSrc, rPbrm, rBgsmSrc, rBgsm, rNif, updateTypeFilterBtnLabel](bool pSrc, bool pBin, bool bSrc, bool bBin, bool nif) {
        m_filterPbrmSrc = pSrc; m_filterPbrm = pBin; m_filterBgsmSrc = bSrc; m_filterBgsm = bBin; m_filterNif = nif;
        rPbrmSrc->setChecked(pSrc); rPbrm->setChecked(pBin); rBgsmSrc->setChecked(bSrc); rBgsm->setChecked(bBin); rNif->setChecked(nif);
        QSettings st;
        st.setValue(QStringLiteral("Browser/filterPbrmSrc"), pSrc);
        st.setValue(QStringLiteral("Browser/filterPbrm"), pBin);
        st.setValue(QStringLiteral("Browser/filterBgsmSrc"), bSrc);
        st.setValue(QStringLiteral("Browser/filterBgsm"), bBin);
        st.setValue(QStringLiteral("Browser/filterNif"), nif);
        updateTypeFilterBtnLabel();
        rebuildMaterialBrowser();
    };
    connect(typeFilterMenu->addAction(tr("Show All")), &QAction::triggered, this, [=] { applyPreset(true, true, true, true, true); });
    connect(typeFilterMenu->addAction(tr("Only PBR (.pbrmsrc / .pbrm)")), &QAction::triggered, this, [=] { applyPreset(true, true, false, false, false); });
    connect(typeFilterMenu->addAction(tr("Only Legacy (.bgsm / .bgem / src)")), &QAction::triggered, this, [=] { applyPreset(false, false, true, true, false); });
    connect(typeFilterMenu->addAction(tr("Only Meshes (.nif)")), &QAction::triggered, this, [=] { applyPreset(false, false, false, false, true); });
    connect(m_browserTypeFilterBtn, &QToolButton::clicked, m_browserTypeFilterBtn, [this, typeFilterMenu] {
        m_browserTypeFilterBtn->setProperty("menuOpen", true);
        m_browserTypeFilterBtn->style()->unpolish(m_browserTypeFilterBtn);
        m_browserTypeFilterBtn->style()->polish(m_browserTypeFilterBtn);
        typeFilterMenu->exec(m_browserTypeFilterBtn->mapToGlobal(QPoint(0, m_browserTypeFilterBtn->height() - 1)));
        m_browserTypeFilterBtn->setProperty("menuOpen", false);
        m_browserTypeFilterBtn->style()->unpolish(m_browserTypeFilterBtn);
        m_browserTypeFilterBtn->style()->polish(m_browserTypeFilterBtn);
    });
    filterRow->addWidget(m_browserFilter, 1);
    filterRow->addWidget(m_browserTypeFilterBtn);
    browserLayout->addLayout(filterRow);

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
                int x = opt.rect.left() + 4;
                if (!opt.icon.isNull()) {
                    const QSize isz = opt.decorationSize.isValid() ? opt.decorationSize : QSize(16, 16);
                    const int iy = opt.rect.top() + (opt.rect.height() - isz.height()) / 2;
                    opt.icon.paint(painter, QRect(x, iy, isz.width(), isz.height()), Qt::AlignCenter, QIcon::Selected);
                    x += isz.width() + 5;
                }
                painter->setPen(isPrimary ? QColor(0xff, 0xaa, 0x40) : QColor(0xe0, 0x6c, 0x44));
                painter->setFont(opt.font);
                const QRect textRect(x, opt.rect.top(), std::max(0, opt.rect.right() - x - 4), opt.rect.height());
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

    auto addWorkspaceRoot = [this](const QString& rawDir) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(rawDir.trimmed()));
        if (clean.isEmpty() || !QDir(clean).exists()) return;
        bool exists = false;
        for (const QString& cur : m_browserRoots) {
            if (QDir::cleanPath(cur).compare(clean, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) m_browserRoots.append(clean);
        m_browserRoot = m_browserRoots.value(0);
        QSettings settings;
        settings.setValue(QStringLiteral("Browser/workspaceFolders"), m_browserRoots);
        settings.setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        rebuildMaterialBrowser();
    };

    auto* browserTree = new MaterialBrowserTree(browserPanel);
    browserTree->setAcceptDrops(true);
    browserTree->onFolderDropped = [addWorkspaceRoot](const QString& dir) {
        addWorkspaceRoot(dir);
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

    {
        QSettings settings;
        const QStringList savedList = settings.value(QStringLiteral("Browser/workspaceFolders")).toStringList();
        for (const QString& entry : savedList) {
            const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(entry.trimmed()));
            if (!clean.isEmpty() && QDir(clean).exists() && !m_browserRoots.contains(clean, Qt::CaseInsensitive))
                m_browserRoots.append(clean);
        }
        if (m_browserRoots.isEmpty()) {
            const QString savedBrowserRoot = settings.value(QStringLiteral("Browser/rootFolder")).toString();
            if (!savedBrowserRoot.isEmpty() && QDir(savedBrowserRoot).exists())
                m_browserRoots.append(QDir::cleanPath(QDir::fromNativeSeparators(savedBrowserRoot)));
            else if (!m_recentDirectory.isEmpty() && QDir(m_recentDirectory).exists())
                m_browserRoots.append(QDir::cleanPath(QDir::fromNativeSeparators(m_recentDirectory)));
        }
        m_browserRoot = m_browserRoots.value(0);
    }
    browserTree->hasRootSelected = [this] {
        for (const QString& r : m_browserRoots) {
            if (!r.isEmpty() && QDir(r).exists()) return true;
        }
        return false;
    };
    browserFolderBtn->setToolTip(tr("Add a workspace folder containing your source mod folders (.pbrmsrc + textures).\nManage or reorder multiple workspace folders in Settings → Sources…"));
    connect(browserFolderBtn, &QToolButton::clicked, this, [this, addWorkspaceRoot] {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Add Workspace Folder (Source Mod Folders)"), m_browserRoot);
        if (!dir.isEmpty()) addWorkspaceRoot(dir);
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
        QTimer::singleShot(120, this, &MainWindow::rebuildMaterialBrowser);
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
            if (!p.isEmpty() && !p.startsWith(QStringLiteral("ba2://")) && !p.startsWith(QStringLiteral("ba2-root://")))
                paths.append(p);
        }
        deleteBrowserItems(paths);
    });

    connect(m_browserFilter, &QLineEdit::textChanged, this, [this] { rebuildMaterialBrowser(); });
    connect(m_materialBrowser, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (!item) return;
        const QString role = item->data(0, Qt::UserRole).toString();
        if (!role.startsWith(QStringLiteral("ba2-root://"))) return;
        if (item->data(0, Qt::UserRole + 2).toBool()) return;
        item->setData(0, Qt::UserRole + 2, true);
        const QString archivePath = role.mid(11);
        const QString filter = m_browserFilter ? m_browserFilter->text().trimmed() : QString();
        const int gen = m_browserScanGen;
        QPointer<MainWindow> self(this);
        QThreadPool::globalInstance()->start([self, gen, item, archivePath, filter]() {
            QStringList entries;
            entries += TextureArchive::entryPaths(archivePath, QStringLiteral(".bgsm"));
            entries += TextureArchive::entryPaths(archivePath, QStringLiteral(".bgem"));
            entries += TextureArchive::entryPaths(archivePath, QStringLiteral(".pbrm"));
            entries.sort(Qt::CaseInsensitive);
            QStringList filtered;
            filtered.reserve(entries.size());
            for (const QString& e : entries) {
                if (!filter.isEmpty() && !e.contains(filter, Qt::CaseInsensitive)) continue;
                filtered.append(e);
            }
            QMetaObject::invokeMethod(self, [self, gen, item, archivePath, filtered = std::move(filtered)]() {
                if (!self || self->m_browserScanGen != gen || !self->m_materialBrowser) return;
                // Verify item is still alive in the tree
                bool alive = false;
                for (int i = 0; i < self->m_materialBrowser->topLevelItemCount(); ++i) {
                    if (self->m_materialBrowser->topLevelItem(i) == item) { alive = true; break; }
                }
                if (!alive) return;
                self->m_materialBrowser->setUpdatesEnabled(false);
                while (item->childCount() > 0) delete item->takeChild(0);
                if (filtered.isEmpty()) {
                    auto* empty = new QTreeWidgetItem(item, {tr("(No materials in archive)")});
                    empty->setFlags(empty->flags() & ~Qt::ItemIsSelectable);
                    empty->setForeground(0, QColor(0x88, 0x8e, 0x98));
                    self->m_materialBrowser->setUpdatesEnabled(true);
                    return;
                }
                static const QIcon kBa2BgsmIcon = makeFormatMatIcon(QColor(0x52, 0x94, 0xd8));
                static const QIcon kBa2PbrmIcon = makeFormatMatIcon(QColor(0x62, 0xba, 0x7a));
                QHash<QString, QTreeWidgetItem*> dirs;
                for (const QString& entry : filtered) {
                    const QString norm = QDir::fromNativeSeparators(entry);
                    const QStringList parts = norm.split(QLatin1Char('/'), Qt::SkipEmptyParts);
                    if (parts.isEmpty()) continue;
                    QTreeWidgetItem* parentNode = item;
                    QString acc;
                    for (int pi = 0; pi < parts.size() - 1; ++pi) {
                        acc = acc.isEmpty() ? parts[pi] : (acc + QLatin1Char('/') + parts[pi]);
                        auto itDir = dirs.constFind(acc.toLower());
                        if (itDir != dirs.cend()) {
                            parentNode = itDir.value();
                        } else {
                            auto* dn = new QTreeWidgetItem(parentNode, {parts[pi]});
                            dn->setData(0, Qt::UserRole, QStringLiteral("ba2-dir://") + archivePath + QLatin1Char('|') + acc);
                            dirs.insert(acc.toLower(), dn);
                            parentNode = dn;
                        }
                    }
                    const QString fileName = parts.last();
                    auto* fn = new QTreeWidgetItem(parentNode, {fileName});
                    fn->setData(0, Qt::UserRole, QStringLiteral("ba2://") + archivePath + QLatin1Char('|') + entry);
                    fn->setToolTip(0, QFileInfo(archivePath).fileName() + QStringLiteral(" -> ") + entry);
                    const bool isPbrm = fileName.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive);
                    fn->setIcon(0, isPbrm ? kBa2PbrmIcon : kBa2BgsmIcon);
                }
                self->m_materialBrowser->setUpdatesEnabled(true);
            }, Qt::QueuedConnection);
        });
    });
    auto openBrowserFile = [this](const QString& path) {
        if (path.isEmpty()) return;
        if (path.startsWith(QStringLiteral("ba2://"))) {
            if (path.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
                || path.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)) {
                openLegacyBgsmTab(path);
            }
            return;
        }
        if (!QFileInfo(path).isFile()) return;
        if (path.endsWith(QStringLiteral(".nif"), Qt::CaseInsensitive)) {
            if (m_preview) m_preview->importMeshFile(path, true);
        } else {
            openFile(path);
        }
    };
    connect(m_materialBrowser, &QTreeWidget::itemDoubleClicked, this, [openBrowserFile](QTreeWidgetItem* item, int) {
        if (!item) return;
        openBrowserFile(item->data(0, Qt::UserRole).toString());
    });
    connect(m_materialBrowser, &QTreeWidget::itemActivated, this, [openBrowserFile](QTreeWidgetItem* item, int) {
        if (!item) return;
        openBrowserFile(item->data(0, Qt::UserRole).toString());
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
            if (clicked->data(0, Qt::UserRole + 1).toBool()) {
                menu.addSeparator();
                menu.addAction(tr("Remove from Workspace"), this, [this, path] {
                    const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
                    for (int i = m_browserRoots.size() - 1; i >= 0; --i) {
                        if (QDir::cleanPath(m_browserRoots.at(i)).compare(clean, Qt::CaseInsensitive) == 0)
                            m_browserRoots.removeAt(i);
                    }
                    m_browserRoot = m_browserRoots.value(0);
                    QSettings settings;
                    settings.setValue(QStringLiteral("Browser/workspaceFolders"), m_browserRoots);
                    settings.setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
                    rebuildMaterialBrowser();
                });
            }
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
    QTimer::singleShot(120, this, &MainWindow::rebuildMaterialBrowser);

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

    m_navigation = new QListWidget(editorPane);
    m_navigation->hide();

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

    m_pbrSearchHost = new QWidget(pagesTabPane);
    auto* pbrSearchLay = new QHBoxLayout(m_pbrSearchHost);
    pbrSearchLay->setContentsMargins(5, 5, 5, 0);
    pbrSearchLay->setSpacing(0);
    m_search->setParent(m_pbrSearchHost);
    pbrSearchLay->addWidget(m_search, 1);
    pagesLayout->addWidget(m_pbrSearchHost, 0);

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
    m_pbrTabbedHost = new TabbedPaneHost(m_navBar, pagesTabPane, pagesPanel);
    pagesOuter->addWidget(m_pbrTabbedHost, 1);
    m_legacyBgsmView = new QWidget(pagesPanel);
    auto* legacyOuter = new QVBoxLayout(m_legacyBgsmView);
    legacyOuter->setContentsMargins(4, 4, 4, 4);
    legacyOuter->setSpacing(6);
    m_legacyBgsmView->hide();
    pagesOuter->addWidget(m_legacyBgsmView, 1);
    editorLayout->addWidget(pagesPanel, 1);

    m_preview = new MaterialPreviewWidget(m_splitter, false, m_textureRoot);
    connect(m_preview, &MaterialPreviewWidget::materialActivated, this, [this](const QString& path) {
        if (path.isEmpty()) return;
        const bool fromBa2 = path.startsWith(QStringLiteral("ba2://"));
        const QString dp = fromBa2 ? path.section(QLatin1Char('|'), 1) : path;
        if (dp.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
            || dp.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
            || dp.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
            || dp.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)) {
            openLegacyBgsmTab(path);
        } else if (QFileInfo::exists(path)) {
            openFile(path);
        }
    });
    connect(m_preview, &MaterialPreviewWidget::extractEmbeddedNifMaterialRequested, this,
        [this](const QString& nifPath, int submeshIndex, bool toPbr) {
            if (!m_preview) return;
            const PreviewMesh mesh = m_preview->activeMesh();
            if (submeshIndex < 0 || submeshIndex >= mesh.submeshes.size()) return;
            const PreviewSubmesh& sm = mesh.submeshes[submeshIndex];

            Bgsm::Material mat;
            mat.kind = sm.shaderIsEffect ? Bgsm::Kind::Bgem : Bgsm::Kind::Bgsm;
            mat.version = 2;
            mat.uOffset = sm.uOffset; mat.vOffset = sm.vOffset;
            mat.uScale = sm.uScale; mat.vScale = sm.vScale;
            mat.alpha = sm.alpha;
            mat.alphaTest = sm.alphaTest;
            mat.alphaTestRef = quint8(std::clamp(sm.alphaThreshold, 0, 255));
            mat.blendMode = sm.alphaBlend ? Bgsm::AlphaBlendMode::Standard : Bgsm::AlphaBlendMode::None;
            mat.zBufferWrite = sm.zBufferWrite;
            mat.zBufferTest = sm.zBufferTest;
            mat.twoSided = sm.twoSided;
            mat.specularEnabled = sm.specularEnabled;
            mat.specularColor = sm.specularColor;
            mat.specularMult = sm.specularMult;
            mat.smoothness = sm.smoothness;
            mat.environmentMapping = sm.environmentMapping;
            mat.environmentMappingMaskScale = sm.envMapScale;
            mat.emitEnabled = sm.emitEnabled;
            mat.emittanceColor = sm.emissiveColor;
            mat.emittanceMult = sm.emissiveMult;
            if (mat.kind == Bgsm::Kind::Bgsm) {
                mat.diffuseTexture = sm.diffuseTexture;
                mat.normalTexture = sm.normalTexture;
                mat.smoothSpecTexture = sm.smoothSpecTexture;
                mat.glowTexture = sm.glowTexture;
                mat.envmapTexture = sm.envmapTexture;
                mat.greyscaleTexture = sm.greyscaleTexture;
            } else {
                mat.baseTexture = sm.diffuseTexture;
                mat.normalTexture = sm.normalTexture;
                mat.envmapTexture = sm.envmapTexture;
                mat.envmapMaskTexture = sm.envmapMaskTexture;
                mat.greyscaleTexture = sm.greyscaleTexture;
                mat.baseColor = sm.emissiveColor;
                mat.baseColorScale = sm.emissiveMult;
            }

            QString stem = sm.name;
            for (QChar& c : stem) {
                if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-')) c = QLatin1Char('_');
            }
            if (stem.isEmpty()) stem = QStringLiteral("EmbeddedMaterial");
            const QString startDir = !m_browserRoot.isEmpty() ? m_browserRoot : QFileInfo(nifPath).absolutePath();
            const QString ext = toPbr ? QStringLiteral(".pbrmsrc")
                : (sm.shaderIsEffect ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc"));
            const QString filter = toPbr
                ? tr("PBR Material Source (*.pbrmsrc);;All Files (*.*)")
                : tr("Legacy Material Source (*.bgsmsrc *.bgemsrc);;All Files (*.*)");
            const QString outPath = QFileDialog::getSaveFileName(this,
                toPbr ? tr("Extract Embedded NIF Material to .pbrmsrc") : tr("Extract Embedded NIF Material to Legacy Source"),
                QDir(startDir).filePath(stem + ext), filter);
            if (outPath.isEmpty()) return;
            const QString cleanOut = QDir::cleanPath(QDir::fromNativeSeparators(outPath));

            QString err;
            if (toPbr) {
                Pbr::MaterialDocument doc;
                TexturePacker::SourceCompileTarget target;
                buildPbrFromLegacyBgsm(mat, nifPath, false, cleanOut, m_textureRoot, &doc, &target);
                if (!TexturePacker::saveSourceFile(cleanOut, doc, target, &err)) {
                    QMessageBox::critical(this, tr("Extract Failed"), err);
                    return;
                }
            } else {
                QFile f(cleanOut);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    QMessageBox::critical(this, tr("Extract Failed"), f.errorString());
                    return;
                }
                f.write(Bgsm::writeJson(mat));
            }

            if (sm.shaderBlockRef != 0xFFFFFFFFu && QFileInfo::exists(nifPath)) {
                const QString normOut = QDir::fromNativeSeparators(cleanOut);
                const int mIdx = normOut.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
                QString relMat = (mIdx >= 0) ? normOut.mid(mIdx + 1) : (QStringLiteral("Materials/") + QFileInfo(cleanOut).fileName());
                if (relMat.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive))
                    relMat = relMat.left(relMat.size() - 8) + QStringLiteral(".pbrm");
                else if (relMat.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive))
                    relMat = relMat.left(relMat.size() - 8) + QStringLiteral(".bgsm");
                else if (relMat.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive))
                    relMat = relMat.left(relMat.size() - 8) + QStringLiteral(".bgem");
                relMat = QDir::toNativeSeparators(relMat);

                if (QMessageBox::question(this, tr("Patch NIF Material Path?"),
                        tr("Extracted \"%1\".\n\nPatch \"%2\" (%3) so its shader points to:\n%4\n\n(You can choose to save a new copy or overwrite.)")
                            .arg(QFileInfo(cleanOut).fileName(), QFileInfo(nifPath).fileName(), sm.name, relMat),
                        QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
                    const QString outNif = QFileDialog::getSaveFileName(this, tr("Save Patched NIF"),
                        nifPath, tr("Fallout 4 NIF (*.nif);;All Files (*.*)"));
                    if (!outNif.isEmpty()) {
                        if (!PreviewMeshes::patchNifShaderMaterialPath(nifPath, sm.shaderBlockRef, sm.shaderIsEffect, relMat, outNif, &err))
                            QMessageBox::warning(this, tr("Patch NIF Failed"), err);
                        else
                            m_preview->importMeshFile(outNif, true);
                    }
                }
            }

            rebuildMaterialBrowser();
            if (toPbr) openFile(cleanOut);
            else openLegacyBgsmTab(cleanOut);
            statusBar()->showMessage(tr("Extracted embedded NIF material (%1) -> %2").arg(sm.name, QFileInfo(cleanOut).fileName()), 5000);
        });
    QWidget* inspectorPanel = m_preview->detachInspectorPanel();
    auto* defaultRightCol = new QSplitter(Qt::Vertical, m_splitter);
    defaultRightCol->setObjectName(QStringLiteral("PanelColumnSplitter"));
    defaultRightCol->setHandleWidth(3);
    defaultRightCol->addWidget(m_preview);
    if (inspectorPanel) defaultRightCol->addWidget(inspectorPanel);
    defaultRightCol->setCollapsible(0, true);
    if (inspectorPanel) defaultRightCol->setCollapsible(1, true);
    defaultRightCol->setSizes({420, 460});

    m_splitter->addWidget(browserPanel);
    m_splitter->addWidget(editorPane);
    m_splitter->addWidget(defaultRightCol);
    m_splitter->setCollapsible(0, true);
    m_splitter->setCollapsible(1, true);
    m_splitter->setCollapsible(2, true);
    m_splitter->setSizes({235, 770, 495});
    m_splitter->setStretchFactor(0, 0);
    m_splitter->setStretchFactor(1, 2);
    m_splitter->setStretchFactor(2, 1);

    // Zero-bar Blender/Substance-style panel drag-and-reorder directly from existing headers & empty tab strips
    class PanelReorderFilter : public QObject {
    public:
        PanelReorderFilter(QSplitter* splitter, MaterialPreviewWidget* preview,
                           QWidget* browser, QWidget* editor, QWidget* inspector, QObject* parent)
            : QObject(parent), m_splitter(splitter), m_preview(preview), m_browser(browser), m_editor(editor), m_inspector(inspector) {
            m_overlay = new QFrame(splitter->parentWidget());
            m_overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
            m_overlay->setStyleSheet(QStringLiteral(
                "QFrame { background: rgba(51, 77, 128, 72); border: 2px solid #5c92e6; border-radius: 5px; }"));
            m_overlay->hide();
            if (qApp) qApp->installEventFilter(this);
        }
        ~PanelReorderFilter() override {
            cancelDrag();
            if (qApp) qApp->removeEventFilter(this);
        }
        void registerHandle(QWidget* handle, QWidget* panel, bool isInspector = false, bool emptySpaceOnly = false) {
            if (!handle || !panel) return;
            m_handles.append({handle, panel, isInspector, emptySpaceOnly});
        }
    protected:
        void cancelDrag() {
            const bool wasDragging = m_dragging;
            m_pressing = false;
            m_dragging = false;
            m_dragHandleIdx = -1;
            if (m_overlay) m_overlay->hide();
            if (wasDragging) QApplication::restoreOverrideCursor();
        }
        bool eventFilter(QObject* obj, QEvent* ev) override {
            // Once a press began on a registered handle, track move/release/cancel globally via qApp
            // so child widgets, tooltips, or QLabel grab quirks can never drop the drag.
            if (m_pressing && m_dragHandleIdx >= 0 && m_dragHandleIdx < m_handles.size()) {
                if (ev->type() == QEvent::MouseMove) {
                    const auto& dh = m_handles[m_dragHandleIdx];
                    auto* me = static_cast<QMouseEvent*>(ev);
                    if (!(me->buttons() & Qt::LeftButton)) {
                        cancelDrag();
                        return false;
                    }
                    const QPoint gp = me->globalPosition().toPoint();
                    const QPoint delta = gp - m_pressGlobal;
                    const bool thresholdMet = m_fromTab
                        ? (std::abs(delta.y()) >= 18)
                        : (delta.manhattanLength() >= 10);
                    if (!m_dragging && thresholdMet) {
                        m_dragging = true;
                        QApplication::setOverrideCursor(Qt::ClosedHandCursor);
                    }
                    if (m_dragging) {
                        updateDropPreview(gp, dh.panel, dh.isInspector);
                        return true;
                    }
                    return false;
                }
                if (ev->type() == QEvent::MouseButtonRelease) {
                    const auto& dh = m_handles[m_dragHandleIdx];
                    const bool wasDragging = m_dragging;
                    m_pressing = false;
                    m_dragging = false;
                    m_dragHandleIdx = -1;
                    m_overlay->hide();
                    if (wasDragging) {
                        QApplication::restoreOverrideCursor();
                        commitDrop(static_cast<QMouseEvent*>(ev)->globalPosition().toPoint(), dh.panel, dh.isInspector);
                        return true;
                    }
                    return false;
                }
                if (ev->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(ev)->key() == Qt::Key_Escape) {
                    cancelDrag();
                    return true;
                }
                if (ev->type() == QEvent::ApplicationDeactivate) {
                    cancelDrag();
                    return false;
                }
            }

            if (ev->type() != QEvent::MouseButtonPress) return QObject::eventFilter(obj, ev);
            if (m_pressing) return false;
            int hIdx = -1;
            for (int i = 0; i < m_handles.size(); ++i)
                if (m_handles[i].handle == obj) { hIdx = i; break; }
            if (hIdx < 0) return QObject::eventFilter(obj, ev);
            const auto& h = m_handles[hIdx];

            auto* me = static_cast<QMouseEvent*>(ev);
            if (me->button() != Qt::LeftButton) return false;
            bool onTabOrBtn = false;
            if (h.emptySpaceOnly) {
                if (auto* tw = qobject_cast<QTabWidget*>(h.handle)) {
                    QTabBar* tb = tw->tabBar();
                    const QPoint pt = me->position().toPoint();
                    if (!tb || pt.y() > tb->height() + 6) return false;
                    onTabOrBtn = (tb->tabAt(tb->mapFrom(tw, pt)) >= 0);
                } else if (auto* tb = qobject_cast<QTabBar*>(h.handle)) {
                    onTabOrBtn = (tb->tabAt(me->position().toPoint()) >= 0);
                } else if (QWidget* ch = h.handle->childAt(me->position().toPoint())) {
                    onTabOrBtn = (qobject_cast<QAbstractButton*>(ch) != nullptr);
                }
            }
            m_pressing = true;
            m_dragging = false;
            m_fromTab = onTabOrBtn;
            m_dragHandleIdx = hIdx;
            m_pressGlobal = me->globalPosition().toPoint();
            if (!onTabOrBtn) {
                me->accept();
                return true;
            }
            return false;
        }
    private:
        struct HandleEntry { QWidget* handle; QWidget* panel; bool isInspector; bool emptySpaceOnly; };
        enum class DropZone { None, Left, Right, Above, Below };
        struct DropTarget {
            DropZone zone = DropZone::None;
            int colIdx = -1;
            QWidget* targetPanel = nullptr;
            QRect visualRect;
        };

        QWidget* panelKeyToWidget(const QString& key) const {
            if (key == QLatin1String("workspace")) return m_browser;
            if (key == QLatin1String("editor")) return m_editor;
            if (key == QLatin1String("preview")) return m_preview;
            if (key == QLatin1String("inspector")) return m_inspector;
            return nullptr;
        }
        QString widgetToPanelKey(QWidget* w) const {
            if (w == m_browser) return QStringLiteral("workspace");
            if (w == m_editor) return QStringLiteral("editor");
            if (w == m_preview) return QStringLiteral("preview");
            return QStringLiteral("inspector");
        }
        QSplitter* makeColumnSplitter() const {
            auto* vs = new QSplitter(Qt::Vertical, m_splitter);
            vs->setObjectName(QStringLiteral("PanelColumnSplitter"));
            vs->setHandleWidth(3);
            return vs;
        }
        void cleanupSingleChildSplitters() {
            if (!m_splitter) return;
            for (int i = 0; i < m_splitter->count(); ++i) {
                auto* vs = qobject_cast<QSplitter*>(m_splitter->widget(i));
                if (!vs || vs->objectName() != QLatin1String("PanelColumnSplitter")) continue;
                if (vs->count() == 1) {
                    QWidget* only = vs->widget(0);
                    const QList<int> sz = m_splitter->sizes();
                    m_splitter->insertWidget(i, only);
                    m_splitter->setCollapsible(i, true);
                    vs->setParent(nullptr);
                    vs->deleteLater();
                    if (sz.size() == m_splitter->count()) m_splitter->setSizes(sz);
                } else if (vs->count() == 0) {
                    vs->setParent(nullptr);
                    vs->deleteLater();
                    --i;
                }
            }
        }
        DropTarget computeTarget(const QPoint& globalPos, QWidget* draggedPanel, bool /*isInspector*/) const {
            DropTarget t;
            if (!m_splitter) return t;
            const QPoint sp = m_splitter->mapFromGlobal(globalPos);
            for (int c = 0; c < m_splitter->count(); ++c) {
                QWidget* colW = m_splitter->widget(c);
                if (!colW || !colW->isVisible() || colW->width() <= 0) continue;
                const QRect colR = colW->geometry();
                if (!colR.contains(sp)) continue;

                // Resolve the specific panel inside this column (either single panel or child of PanelColumnSplitter)
                QWidget* hitPanel = colW;
                QRect r = colR;
                if (auto* vs = qobject_cast<QSplitter*>(colW); vs && vs->objectName() == QLatin1String("PanelColumnSplitter")) {
                    const QPoint vsp = vs->mapFrom(m_splitter, sp);
                    for (int j = 0; j < vs->count(); ++j) {
                        QWidget* cw = vs->widget(j);
                        if (cw && cw->isVisible() && cw->height() > 0 && cw->geometry().contains(vsp)) {
                            hitPanel = cw;
                            const QPoint tl = cw->mapTo(m_splitter, QPoint(0, 0));
                            r = QRect(tl, cw->size());
                            break;
                        }
                    }
                }
                const int sideW = std::clamp(r.width() / 4, 28, 120);
                if (hitPanel == draggedPanel) {
                    // If this panel is stacked vertically with another panel, allow popping it out
                    // horizontally to the left or right edge of its own column.
                    auto* pSplit = qobject_cast<QSplitter*>(draggedPanel->parentWidget());
                    if (!pSplit || pSplit->objectName() != QLatin1String("PanelColumnSplitter") || pSplit->count() < 2)
                        return t;
                    t.colIdx = c;
                    t.targetPanel = colW;
                    if (sp.x() < colR.left() + sideW) {
                        t.zone = DropZone::Left;
                        t.visualRect = QRect(colR.left(), colR.top(), std::max(44, colR.width() / 3), colR.height());
                        return t;
                    }
                    if (sp.x() > colR.right() - sideW) {
                        t.zone = DropZone::Right;
                        const int w = std::max(44, colR.width() / 3);
                        t.visualRect = QRect(colR.right() - w, colR.top(), w, colR.height());
                        return t;
                    }
                    return DropTarget{};
                }

                t.colIdx = c;
                t.targetPanel = hitPanel;
                if (sp.x() < r.left() + sideW) {
                    const int curCol = m_splitter->indexOf(draggedPanel);
                    if (curCol >= 0 && (curCol == c - 1 || curCol == c)) return DropTarget{};
                    t.zone = DropZone::Left;
                    t.visualRect = QRect(colR.left(), colR.top(), std::max(44, colR.width() / 3), colR.height());
                } else if (sp.x() > r.right() - sideW) {
                    const int curCol = m_splitter->indexOf(draggedPanel);
                    if (curCol >= 0 && (curCol == c + 1 || curCol == c)) return DropTarget{};
                    t.zone = DropZone::Right;
                    const int w = std::max(44, colR.width() / 3);
                    t.visualRect = QRect(colR.right() - w, colR.top(), w, colR.height());
                } else if (sp.y() < r.center().y()) {
                    if (auto* pSplit = qobject_cast<QSplitter*>(hitPanel->parentWidget());
                        pSplit && pSplit == draggedPanel->parentWidget() && pSplit->orientation() == Qt::Vertical) {
                        if (pSplit->indexOf(draggedPanel) == pSplit->indexOf(hitPanel) - 1) return DropTarget{};
                    }
                    t.zone = DropZone::Above;
                    t.visualRect = QRect(r.left(), r.top(), r.width(), std::max(44, r.height() / 2));
                } else {
                    if (auto* pSplit = qobject_cast<QSplitter*>(hitPanel->parentWidget());
                        pSplit && pSplit == draggedPanel->parentWidget() && pSplit->orientation() == Qt::Vertical) {
                        if (pSplit->indexOf(draggedPanel) == pSplit->indexOf(hitPanel) + 1) return DropTarget{};
                    }
                    t.zone = DropZone::Below;
                    t.visualRect = QRect(r.left(), r.center().y(), r.width(), std::max(44, r.height() / 2));
                }
                return t;
            }
            return t;
        }
        void updateDropPreview(const QPoint& globalPos, QWidget* draggedPanel, bool isInspector) {
            const DropTarget t = computeTarget(globalPos, draggedPanel, isInspector);
            if (t.zone == DropZone::None || !t.visualRect.isValid() || !m_overlay->parentWidget()) { m_overlay->hide(); return; }
            const QPoint tl = m_splitter->mapTo(m_overlay->parentWidget(), t.visualRect.topLeft());
            m_overlay->setGeometry(QRect(tl, t.visualRect.size()));
            m_overlay->raise();
            m_overlay->show();
        }
        void commitDrop(const QPoint& globalPos, QWidget* draggedPanel, bool /*isInspector*/) {
            const DropTarget t = computeTarget(globalPos, draggedPanel, false);
            if (t.zone == DropZone::None || !t.targetPanel || !m_splitter) return;
            if (t.targetPanel == draggedPanel) return;

            QWidget* panel = draggedPanel;
            if (!panel) return;

            if (t.zone == DropZone::Left || t.zone == DropZone::Right) {
                int targetCol = (t.zone == DropZone::Left) ? t.colIdx : (t.colIdx + 1);
                const int curCol = m_splitter->indexOf(panel);
                if (curCol >= 0 && curCol < targetCol) --targetCol;
                targetCol = std::clamp(targetCol, 0, m_splitter->count());
                if (curCol == targetCol) return;
                QList<int> sizes = m_splitter->sizes();
                m_splitter->insertWidget(targetCol, panel);
                m_splitter->setCollapsible(targetCol, true);
                panel->show();
                cleanupSingleChildSplitters();
                if (curCol >= 0 && curCol < sizes.size() && sizes.size() == m_splitter->count()) {
                    const int movedW = sizes.takeAt(curCol);
                    sizes.insert(std::clamp(targetCol, 0, int(sizes.size())), movedW);
                    m_splitter->setSizes(sizes);
                } else if (curCol < 0 && m_splitter->count() > 0) {
                    const int total = std::max(400, m_splitter->width());
                    QList<int> newSizes;
                    for (int i = 0; i < m_splitter->count(); ++i) {
                        QWidget* w = m_splitter->widget(i);
                        newSizes << (w == m_browser ? 235 : (w == m_editor ? std::max(420, total / 3) : std::max(280, total / 4)));
                    }
                    m_splitter->setSizes(newSizes);
                }
            } else {
                // Vertical stack (Above / Below) onto ANY targetPanel
                const bool above = (t.zone == DropZone::Above);
                if (auto* existingVs = qobject_cast<QSplitter*>(t.targetPanel->parentWidget());
                    existingVs && existingVs->objectName() == QLatin1String("PanelColumnSplitter")) {
                    int idx = existingVs->indexOf(t.targetPanel);
                    if (!above) ++idx;
                    const int oldIdx = existingVs->indexOf(panel);
                    if (oldIdx >= 0 && oldIdx < idx) --idx;
                    existingVs->insertWidget(std::clamp(idx, 0, existingVs->count()), panel);
                    for (int i = 0; i < existingVs->count(); ++i) existingVs->setCollapsible(i, true);
                    panel->show();
                } else {
                    const int col = m_splitter->indexOf(t.targetPanel);
                    if (col < 0) return;
                    const QList<int> colSizes = m_splitter->sizes();
                    auto* vs = makeColumnSplitter();
                    m_splitter->insertWidget(col, vs);
                    m_splitter->setCollapsible(col, true);
                    if (above) {
                        vs->addWidget(panel);
                        vs->addWidget(t.targetPanel);
                    } else {
                        vs->addWidget(t.targetPanel);
                        vs->addWidget(panel);
                    }
                    vs->setCollapsible(0, true);
                    vs->setCollapsible(1, true);
                    vs->setSizes({420, 420});
                    panel->show();
                    t.targetPanel->show();
                    if (colSizes.size() == m_splitter->count()) m_splitter->setSizes(colSizes);
                }
                cleanupSingleChildSplitters();
            }
            saveOrder();
        }
        void saveOrder() const {
            if (!m_splitter) return;
            QStringList order;
            for (int i = 0; i < m_splitter->count(); ++i) {
                QWidget* w = m_splitter->widget(i);
                if (auto* vs = qobject_cast<QSplitter*>(w); vs && vs->objectName() == QLatin1String("PanelColumnSplitter")) {
                    QStringList stackKeys;
                    for (int j = 0; j < vs->count(); ++j)
                        if (QWidget* cw = vs->widget(j)) stackKeys << widgetToPanelKey(cw);
                    if (!stackKeys.isEmpty()) order << stackKeys.join(QLatin1Char('+'));
                } else if (w) {
                    order << widgetToPanelKey(w);
                }
            }
            QSettings().setValue(QStringLiteral("Interface/panelOrder"), order);
        }
    public:
        void restoreOrder() {
            const QStringList order = QSettings().value(QStringLiteral("Interface/panelOrder")).toStringList();
            if (order.isEmpty() || !m_splitter) return;
            // Only restore layouts that account for all 4 peer panels (ignore legacy 3-panel entries)
            QSet<QString> seen;
            for (const QString& entry : order)
                for (const QString& k : entry.split(QLatin1Char('+'), Qt::SkipEmptyParts))
                    seen.insert(k);
            if (!seen.contains(QStringLiteral("workspace")) || !seen.contains(QStringLiteral("editor"))
                || !seen.contains(QStringLiteral("preview")) || !seen.contains(QStringLiteral("inspector"))) {
                QSettings().remove(QStringLiteral("Interface/panelOrder"));
                return;
            }
            int pos = 0;
            for (const QString& entry : order) {
                const QStringList parts = entry.split(QLatin1Char('+'), Qt::SkipEmptyParts);
                if (parts.size() == 1) {
                    if (QWidget* w = panelKeyToWidget(parts[0])) {
                        m_splitter->insertWidget(pos, w);
                        m_splitter->setCollapsible(pos, true);
                        w->show();
                        ++pos;
                    }
                } else if (parts.size() >= 2) {
                    auto* vs = makeColumnSplitter();
                    for (const QString& k : parts) {
                        if (QWidget* w = panelKeyToWidget(k)) {
                            vs->addWidget(w);
                            vs->setCollapsible(vs->count() - 1, true);
                            w->show();
                        }
                    }
                    if (vs->count() > 0) {
                        QList<int> vsz(vs->count(), 420);
                        vs->setSizes(vsz);
                        m_splitter->insertWidget(pos, vs);
                        m_splitter->setCollapsible(pos, true);
                        ++pos;
                    } else {
                        vs->deleteLater();
                    }
                }
            }
            cleanupSingleChildSplitters();
            QList<int> colSizes;
            for (int i = 0; i < m_splitter->count(); ++i) {
                QWidget* w = m_splitter->widget(i);
                colSizes << (w == m_browser ? 235 : (w == m_editor ? 770 : 495));
            }
            if (!colSizes.isEmpty()) m_splitter->setSizes(colSizes);
        }
    private:
        QSplitter* m_splitter = nullptr;
        MaterialPreviewWidget* m_preview = nullptr;
        QWidget* m_browser = nullptr;
        QWidget* m_editor = nullptr;
        QWidget* m_inspector = nullptr;
        QFrame* m_overlay = nullptr;
        QVector<HandleEntry> m_handles;
        bool m_pressing = false;
        bool m_dragging = false;
        bool m_fromTab = false;
        int m_dragHandleIdx = -1;
        QPoint m_pressGlobal;
    };

    auto* reorderFilter = new PanelReorderFilter(m_splitter, m_preview, browserPanel, editorPane, inspectorPanel, this);
    browserTitle->setToolTip(tr("Drag to reorder Workspace left, middle, right, above, or below."));
    reorderFilter->registerHandle(browserTitle, browserPanel, false, false);
    reorderFilter->registerHandle(browserPanel, browserPanel, false, true);
    reorderFilter->registerHandle(m_navBar, editorPane, false, true);
    reorderFilter->registerHandle(pagesPanel, editorPane, false, true);
    if (QLabel* pTitle = m_preview->previewTitleLabel()) {
        pTitle->setToolTip(tr("Drag to reorder Material Preview left, middle, right, above, or below."));
        reorderFilter->registerHandle(pTitle, m_preview, false, false);
    }
    reorderFilter->registerHandle(m_preview, m_preview, false, true);
    if (m_preview->previewSplitter()) {
        reorderFilter->registerHandle(m_preview->previewSplitter(), m_preview, false, true);
        if (m_preview->previewSplitter()->count() >= 1)
            reorderFilter->registerHandle(m_preview->previewSplitter()->widget(0), m_preview, false, true);
    }
    if (inspectorPanel) {
        reorderFilter->registerHandle(inspectorPanel, inspectorPanel, true, true);
        if (QTabWidget* pTabs = m_preview->previewTabsWidget()) {
            reorderFilter->registerHandle(pTabs, inspectorPanel, true, true);
            if (QTabBar* tb = pTabs->tabBar())
                reorderFilter->registerHandle(tb, inspectorPanel, true, true);
        }
    }
    reorderFilter->restoreOrder();
    root->addWidget(m_splitter, 1);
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
    connect(m_newTabButton, &QToolButton::clicked, this, [this] {
        ConnectedButtonMenu menu(m_newTabButton);
        menu.addAction(tr("OpenPBR Material (.pbrmsrc)"), this, &MainWindow::newDocument);
        menu.addAction(tr("Legacy Material (.bgsmsrc)"), this, [this] {
            openLegacyBgsmTab(QStringLiteral("untitled:bgsm"));
        });
        menu.addAction(tr("Legacy Effect (.bgemsrc)"), this, [this] {
            openLegacyBgsmTab(QStringLiteral("untitled:bgem"));
        });
        if (m_templateMenu && !m_templateMenu->actions().isEmpty()) {
            menu.addSeparator();
            QMenu* tmplSub = menu.addMenu(tr("From Template"));
            for (QAction* a : m_templateMenu->actions()) tmplSub->addAction(a);
        }
        m_newTabButton->setProperty("menuOpen", true);
        m_newTabButton->style()->unpolish(m_newTabButton);
        m_newTabButton->style()->polish(m_newTabButton);
        menu.exec(m_newTabButton->mapToGlobal(QPoint(0, m_newTabButton->height() - 1)));
        m_newTabButton->setProperty("menuOpen", false);
        m_newTabButton->style()->unpolish(m_newTabButton);
        m_newTabButton->style()->polish(m_newTabButton);
    });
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

}

void MainWindow::ensureWorkspaceBuilt()
{
    if (m_pageByName.isEmpty()) rebuildWorkspace();
}


void MainWindow::buildMenus()
{
    class ConnectedBarMenu final : public QMenu {
    public:
        ConnectedBarMenu(const QString& title, QMenuBar* bar)
            : QMenu(title, bar), m_bar(bar)
        {
            setProperty("barMenu", true);
        }

    protected:
        void showEvent(QShowEvent* e) override
        {
            QMenu::showEvent(e);
            m_joinLeft = -1;
            m_joinRight = -1;
            if (!m_bar || !menuAction()) return;
            const QRect local = m_bar->actionGeometry(menuAction());
            if (!local.isValid()) return;
            const QRect barGlobal(m_bar->mapToGlobal(local.topLeft()), local.size());
            if (pos().y() >= barGlobal.bottom() - 2) {
                move(pos().x(), barGlobal.bottom());
                const int left = barGlobal.left() - pos().x() + 1;
                const int right = barGlobal.right() - pos().x() - 1;
                if (right >= left) {
                    m_joinLeft = qMax(1, left);
                    m_joinRight = qMin(width() - 2, right);
                }
            }
            update();
        }

        void paintEvent(QPaintEvent* e) override
        {
            QMenu::paintEvent(e);
            if (m_joinLeft >= 0 && m_joinRight >= m_joinLeft) {
                QPainter p(this);
                p.setPen(Qt::NoPen);
                p.fillRect(QRect(m_joinLeft, 0, m_joinRight - m_joinLeft + 1, 2), QColor(0x26, 0x28, 0x2d));
            }
        }

    private:
        QMenuBar* m_bar = nullptr;
        int m_joinLeft = -1;
        int m_joinRight = -1;
    };

    QMenuBar* mb = m_menuBar ? m_menuBar : menuBar();
    auto addBarMenu = [mb](const QString& title) -> QMenu* {
        auto* menu = new ConnectedBarMenu(title, mb);
        mb->addMenu(menu);
        return menu;
    };
    auto* file = addBarMenu(tr("&File"));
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

    auto* edit = addBarMenu(tr("&Edit"));
    edit->addAction(m_undoStack->createUndoAction(this, tr("&Undo")));
    edit->addAction(m_undoStack->createRedoAction(this, tr("&Redo")));
    edit->addSeparator();
    auto* openSettingsAct = edit->addAction(tr("Settings…"), this, [this] { showSettingsDialog(0); });
    openSettingsAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));

    auto* tools = addBarMenu(tr("&Tools"));
    tools->addAction(tr("Repair Texture Paths…"), this, &MainWindow::showPathRepairTool);
    tools->addAction(tr("Batch Operations…"), this, &MainWindow::showBatchOperations);

    auto* view = addBarMenu(tr("&View"));
    auto savedPaneWidths = std::make_shared<std::array<int, 3>>(std::array<int, 3>{235, 770, 495});
    auto setSplitterPaneVisible = [this, savedPaneWidths](int index, bool visible) {
        if (!m_splitter || index < 0 || index >= m_splitter->count()) return;
        QList<int> sizes = m_splitter->sizes();
        if (sizes.size() < 3) return;
        const int total = std::max(1, sizes[0] + sizes[1] + sizes[2]);
        if (!visible) {
            if (sizes[index] > 0) (*savedPaneWidths)[size_t(index)] = sizes[index];
            sizes[index] = 0;
            // Ensure at least one pane remains open
            if (sizes[0] == 0 && sizes[1] == 0 && sizes[2] == 0) {
                const int fallback = (index == 2) ? 1 : 2;
                sizes[fallback] = total;
            }
            m_splitter->setSizes(sizes);
        } else {
            QWidget* w = m_splitter->widget(index);
            if (w && !w->isVisible()) w->show();
            if (sizes[index] <= 0) {
                const int want = std::clamp((*savedPaneWidths)[size_t(index)], 180, std::max(220, total / 2));
                sizes[index] = want;
                // Steal space from the largest open sibling
                int donor = -1;
                for (int i = 0; i < 3; ++i) {
                    if (i != index && sizes[i] > 0 && (donor < 0 || sizes[i] > sizes[donor])) donor = i;
                }
                if (donor >= 0) sizes[donor] = std::max(120, sizes[donor] - want);
                m_splitter->setSizes(sizes);
            }
        }
    };

    auto findPanel = [this](const QString& objName) -> QWidget* {
        if (!m_splitter) return nullptr;
        return m_splitter->findChild<QWidget*>(objName);
    };
    auto setPanelVisible = [this](QWidget* panel, bool visible) {
        if (!panel) return;
        panel->setVisible(visible);
        if (visible) {
            if (auto* parentSplit = qobject_cast<QSplitter*>(panel->parentWidget())) {
                const int idx = parentSplit->indexOf(panel);
                QList<int> sz = parentSplit->sizes();
                if (idx >= 0 && idx < sz.size() && sz[idx] <= 0) {
                    sz[idx] = 320;
                    parentSplit->setSizes(sz);
                }
            }
        }
    };

    auto* workspaceAct = view->addAction(tr("Workspace"));
    workspaceAct->setCheckable(true);
    workspaceAct->setChecked(true);
    workspaceAct->setShortcut(QKeySequence(Qt::Key_F7));

    auto* editorAct = view->addAction(tr("Material Editor"));
    editorAct->setCheckable(true);
    editorAct->setChecked(true);
    editorAct->setShortcut(QKeySequence(Qt::Key_F8));

    m_previewAction = view->addAction(tr("Material Preview"));
    m_previewAction->setCheckable(true);
    m_previewAction->setChecked(QSettings().value(QStringLiteral("Interface/showPreview"), true).toBool());
    m_previewAction->setShortcut(QKeySequence(Qt::Key_F9));
    m_preview->setVisible(m_previewAction->isChecked());

    auto* inspectorAct = view->addAction(tr("Preview Inspector"));
    inspectorAct->setCheckable(true);
    inspectorAct->setChecked(true);
    inspectorAct->setShortcut(QKeySequence(Qt::Key_F10));

    auto syncViewChecks = [this, findPanel, workspaceAct, editorAct, inspectorAct]() {
        auto isShown = [](QWidget* w) {
            if (!w || !w->isVisible()) return false;
            if (auto* ps = qobject_cast<QSplitter*>(w->parentWidget())) {
                const int i = ps->indexOf(w);
                const QList<int> sz = ps->sizes();
                if (i >= 0 && i < sz.size() && sz[i] <= 0) return false;
            }
            return true;
        };
        QSignalBlocker b0(workspaceAct), b1(editorAct), b2(m_previewAction), b3(inspectorAct);
        workspaceAct->setChecked(isShown(findPanel(QStringLiteral("SidePanel"))));
        editorAct->setChecked(isShown(findPanel(QStringLiteral("EditorPane"))));
        m_previewAction->setChecked(isShown(m_preview));
        inspectorAct->setChecked(isShown(findPanel(QStringLiteral("PreviewSettingsPanel"))));
    };

    connect(workspaceAct, &QAction::toggled, this, [findPanel, setPanelVisible, syncViewChecks](bool visible) {
        setPanelVisible(findPanel(QStringLiteral("SidePanel")), visible);
        syncViewChecks();
    });
    connect(editorAct, &QAction::toggled, this, [findPanel, setPanelVisible, syncViewChecks](bool visible) {
        setPanelVisible(findPanel(QStringLiteral("EditorPane")), visible);
        syncViewChecks();
    });
    connect(m_previewAction, &QAction::toggled, this, [this, setPanelVisible, syncViewChecks](bool visible) {
        setPanelVisible(m_preview, visible);
        QSettings().setValue(QStringLiteral("Interface/showPreview"), visible);
        syncViewChecks();
    });
    connect(inspectorAct, &QAction::toggled, this, [findPanel, setPanelVisible, syncViewChecks](bool visible) {
        setPanelVisible(findPanel(QStringLiteral("PreviewSettingsPanel")), visible);
        syncViewChecks();
    });
    connect(m_splitter, &QSplitter::splitterMoved, this, [syncViewChecks](int, int) { syncViewChecks(); });
    if (m_preview) {
        connect(m_preview, &MaterialPreviewWidget::inspectorVisibilityChanged, this, [inspectorAct](bool vis) {
            QSignalBlocker b(inspectorAct);
            inspectorAct->setChecked(vis);
        });
    }

    view->addSeparator();
    view->addAction(tr("Reset Panel Layout"), this, [this, savedPaneWidths, syncViewChecks] {
        *savedPaneWidths = {235, 770, 495};
        if (m_splitter) {
            QWidget* browserPanel = m_splitter->findChild<QWidget*>(QStringLiteral("SidePanel"));
            QWidget* editorPane = m_splitter->findChild<QWidget*>(QStringLiteral("EditorPane"));
            QWidget* inspPanel = m_splitter->findChild<QWidget*>(QStringLiteral("PreviewSettingsPanel"));
            QList<QSplitter*> colSplitters = m_splitter->findChildren<QSplitter*>(QStringLiteral("PanelColumnSplitter"));
            for (QSplitter* vs : colSplitters) {
                while (vs->count() > 0) vs->widget(0)->setParent(m_splitter);
                vs->setParent(nullptr);
                vs->deleteLater();
            }
            if (m_preview) m_preview->show();
            if (inspPanel) inspPanel->show();
            auto* rightCol = new QSplitter(Qt::Vertical, m_splitter);
            rightCol->setObjectName(QStringLiteral("PanelColumnSplitter"));
            rightCol->setHandleWidth(3);
            if (m_preview) rightCol->addWidget(m_preview);
            if (inspPanel) rightCol->addWidget(inspPanel);
            for (int i = 0; i < rightCol->count(); ++i) rightCol->setCollapsible(i, true);
            if (rightCol->count() == 2) rightCol->setSizes({420, 460});
            if (browserPanel) m_splitter->insertWidget(0, browserPanel);
            if (editorPane) m_splitter->insertWidget(1, editorPane);
            m_splitter->insertWidget(2, rightCol);
            for (int i = 0; i < m_splitter->count(); ++i) {
                if (QWidget* w = m_splitter->widget(i)) w->show();
                m_splitter->setCollapsible(i, true);
            }
            m_splitter->setSizes({235, 770, 495});
        }
        QSettings().remove(QStringLiteral("Interface/panelOrder"));
        QSettings().setValue(QStringLiteral("Interface/showPreview"), true);
        syncViewChecks();
    });
    view->addSeparator();
    view->addAction(tr("Expand Texture Cards"), this, [this] { setCurrentTextureCardsExpanded(true); });
    view->addAction(tr("Collapse Texture Cards"), this, [this] { setCurrentTextureCardsExpanded(false); });

    auto* help = addBarMenu(tr("&Help"));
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
    version->setAlignment(Qt::AlignVCenter | Qt::AlignRight);
    version->setToolTip(tr("Independent C++20/Qt 6 PBRM v7 editor. The build stamp identifies the running binary."));
    statusBar()->setFixedHeight(24);
    statusBar()->setContentsMargins(0, 0, 0, 0);
    statusBar()->addPermanentWidget(version);
}

void MainWindow::showTextureSourceSettings()
{
    showSettingsDialog(1);
}

void MainWindow::showEditorSettings()
{
    showSettingsDialog(2);
}

bool MainWindow::showSettingsDialog(int initialPage, const QString& ensureUpscaleParam,
                                    const QString& ensureUpscaleFormat,
                                    const QVector<QPair<QString, QString>>& extraUpscaleInputs)
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Settings"));
    dialog.resize(980, 660);

    auto* root = new QVBoxLayout(&dialog);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(10);

    auto* bodyRow = new QHBoxLayout();
    bodyRow->setSpacing(10);

    auto* nav = new QListWidget(&dialog);
    nav->setFixedWidth(185);
    nav->setSpacing(2);
    nav->setFocusPolicy(Qt::NoFocus);
    nav->addItem(tr("General"));
    nav->addItem(tr("Sources && Paths").replace(QStringLiteral("&&"), QStringLiteral("&")));
    nav->addItem(tr("Preview Environments"));
    nav->addItem(tr("AI Upscaler"));
    bodyRow->addWidget(nav);

    auto* stack = new QStackedWidget(&dialog);
    bodyRow->addWidget(stack, 1);
    root->addLayout(bodyRow, 1);

    QSettings appSettings;
    QSettings envSettings(PreviewEnvironmentSettings::filePath(), QSettings::IniFormat);
    PreviewEnvironmentSettings::migrateLegacy(envSettings);
    PreviewEnvironmentSettings::seedBundledEnvironments(envSettings);

    // ── Page 0: General & Interface ──────────────────────────────────────────
    auto* genPage = new QWidget(stack);
    auto* genLay = new QVBoxLayout(genPage);
    genLay->setContentsMargins(6, 2, 6, 2);
    genLay->setSpacing(12);

    auto* genTitle = new QLabel(tr("General & Interface"), genPage);
    genTitle->setObjectName(QStringLiteral("SectionTitle"));
    genLay->addWidget(genTitle);

    auto* genForm = new QFormLayout();
    genForm->setHorizontalSpacing(12);
    genForm->setVerticalSpacing(8);

    auto* ifaceCombo = new QComboBox(genPage);
    ifaceCombo->addItem(tr("Basic (common material-authoring controls)"), false);
    ifaceCombo->addItem(tr("Advanced (all controls and expert pages)"), true);
    ifaceCombo->setCurrentIndex(m_advancedInterface ? 1 : 0);
    genForm->addRow(tr("Interface mode"), ifaceCombo);

    auto* autosaveRow = new QWidget(genPage);
    auto* autosaveLay = new QHBoxLayout(autosaveRow);
    autosaveLay->setContentsMargins(0, 0, 0, 0);
    autosaveLay->setSpacing(6);
    auto* autosaveEnabled = new QCheckBox(tr("Write a recovery snapshot every"), autosaveRow);
    autosaveEnabled->setChecked(appSettings.value(QStringLiteral("Interface/autosaveEnabled"), false).toBool());
    autosaveEnabled->setToolTip(tr("Periodically snapshots a modified material to a .pbrm.autosave sidecar. The real file is only written when you save."));
    auto* autosaveMinutes = new QSpinBox(autosaveRow);
    autosaveMinutes->setRange(1, 60);
    autosaveMinutes->setSuffix(tr(" min"));
    autosaveMinutes->setValue(qBound(1, appSettings.value(QStringLiteral("Interface/autosaveMinutes"), 3).toInt(), 60));
    autosaveMinutes->setEnabled(autosaveEnabled->isChecked());
    connect(autosaveEnabled, &QCheckBox::toggled, autosaveMinutes, &QWidget::setEnabled);
    autosaveLay->addWidget(autosaveEnabled);
    autosaveLay->addWidget(autosaveMinutes);
    autosaveLay->addStretch();
    genForm->addRow(tr("Autosave"), autosaveRow);

    auto* jsonSidecar = new QCheckBox(tr("Write a .pbrm.json sidecar on save"), genPage);
    jsonSidecar->setChecked(appSettings.value(QStringLiteral("Interface/jsonSidecar"), false).toBool());
    jsonSidecar->setToolTip(tr("Writes a readable JSON mirror next to the material so version-control diffs are reviewable. The .pbrm stays authoritative; the sidecar is never read back."));
    genForm->addRow(tr("Version control"), jsonSidecar);
    genLay->addLayout(genForm);

    auto* ssTitle = new QLabel(tr("Surface State Definitions"), genPage);
    ssTitle->setObjectName(QStringLiteral("SectionTitle"));
    genLay->addWidget(ssTitle);
    auto* ssDesc = new QLabel(tr("Runtime-owned surface state definitions (wetness, frost, grime, etc.). Load a custom JSON file to preview modded state definitions, or export the built-in starter definitions."), genPage);
    ssDesc->setObjectName(QStringLiteral("Muted"));
    ssDesc->setWordWrap(true);
    genLay->addWidget(ssDesc);

    const QString initialStateDefPath = appSettings.value(QStringLiteral("surfaceStates/definitionsPath")).toString();
    auto* ssRow = new QHBoxLayout();
    ssRow->setSpacing(6);
    auto* ssPathEdit = new QLineEdit(QDir::toNativeSeparators(initialStateDefPath), genPage);
    ssPathEdit->setPlaceholderText(tr("Using built-in default surface state definitions"));
    auto* ssBrowse = new QPushButton(tr("Load…"), genPage);
    auto* ssReset = new QPushButton(tr("Use Built-in"), genPage);
    auto* ssExport = new QPushButton(tr("Export Starter…"), genPage);
    ssRow->addWidget(ssPathEdit, 1);
    ssRow->addWidget(ssBrowse);
    ssRow->addWidget(ssReset);
    ssRow->addWidget(ssExport);
    genLay->addLayout(ssRow);
    genLay->addStretch(1);

    connect(ssBrowse, &QPushButton::clicked, &dialog, [&] {
        const QString fileName = QFileDialog::getOpenFileName(&dialog, tr("Load Surface State Definitions"),
            ssPathEdit->text().trimmed(), tr("Surface State Definitions (*.json)"));
        if (fileName.isEmpty()) return;
        QVector<Pbr::SurfaceStateSpec> states;
        QString error;
        if (!Pbr::loadSurfaceStateDefinitions(fileName, &states, &error)) {
            QMessageBox::warning(&dialog, tr("Load failed"), error);
            return;
        }
        ssPathEdit->setText(QDir::toNativeSeparators(fileName));
    });
    connect(ssReset, &QPushButton::clicked, &dialog, [ssPathEdit] { ssPathEdit->clear(); });
    connect(ssExport, &QPushButton::clicked, &dialog, [&] {
        const QString fileName = QFileDialog::getSaveFileName(&dialog, tr("Export Surface State Definitions"),
            QStringLiteral("SurfaceStates.json"), tr("Surface State Definitions (*.json)"));
        if (fileName.isEmpty()) return;
        QString error;
        if (!Pbr::saveSurfaceStateDefinitions(fileName, Pbr::surfaceStatePresets(), &error))
            QMessageBox::warning(&dialog, tr("Export failed"), error);
        else
            QMessageBox::information(&dialog, tr("Exported"), tr("Exported built-in state definitions to:\n%1").arg(QDir::toNativeSeparators(fileName)));
    });
    stack->addWidget(genPage);

    // ── Page 1: Sources & Paths ──────────────────────────────────────────────
    auto* srcPage = new QWidget(stack);
    auto* srcLay = new QVBoxLayout(srcPage);
    srcLay->setContentsMargins(6, 2, 6, 2);
    srcLay->setSpacing(6);

    auto* srcIntro = new QLabel(tr("Material and texture paths are resolved and saved relative to these sources. Workspace folders appear in the left Workspace pane. Loose mod folders have priority in list order, followed by the Fallout 4 Data directory; loose files override matching BA2 entries."), srcPage);
    srcIntro->setWordWrap(true);
    srcLay->addWidget(srcIntro);

    const QString initialGamePath = appSettings.value(QStringLiteral("TextureSources/fallout4Textures")).toString();
    auto* gameRow = new QWidget(srcPage);
    auto* gameRowLayout = new QHBoxLayout(gameRow);
    gameRowLayout->setContentsMargins(0, 0, 0, 0);
    gameRowLayout->setSpacing(6);
    auto* gamePath = new QLineEdit(initialGamePath, gameRow);
    gamePath->setPlaceholderText(tr("Fallout 4 Data directory (Materials & Textures)"));
    auto* autoDetectGame = new QPushButton(tr("Auto-Detect"), gameRow);
    autoDetectGame->setToolTip(tr("Locate Fallout 4 Data folder and vanilla texture/material BA2 archives from the Windows registry."));
    auto* browseGame = new QPushButton(tr("Browse…"), gameRow);
    gameRowLayout->addWidget(gamePath, 1);
    gameRowLayout->addWidget(autoDetectGame);
    gameRowLayout->addWidget(browseGame);
    auto* srcForm = new QFormLayout();
    srcForm->setHorizontalSpacing(6);
    srcForm->addRow(tr("Fallout 4 Data folder"), gameRow);
    srcLay->addLayout(srcForm);

    enum class SourceListKind { Workspace, ModFolders, Archives };
    const auto addPathList = [&](const QString& title, const QStringList& initial, SourceListKind kind) {
        auto* heading = new QLabel(title, srcPage);
        heading->setObjectName(QStringLiteral("SectionTitle"));
        srcLay->addWidget(heading);
        auto* list = new QListWidget(srcPage);
        for (const QString& path : initial) list->addItem(QDir::toNativeSeparators(path));
        srcLay->addWidget(list, 1);
        auto* controls = new QHBoxLayout();
        const QString addLabel = (kind == SourceListKind::Archives) ? tr("Add BA2…")
            : (kind == SourceListKind::Workspace ? tr("Add Workspace Folder…") : tr("Add Mod Folder…"));
        auto* add = new QPushButton(addLabel, srcPage);
        auto* remove = new QPushButton(tr("Remove"), srcPage);
        auto* up = new QPushButton(tr("Move Up"), srcPage);
        auto* down = new QPushButton(tr("Move Down"), srcPage);
        controls->addWidget(add); controls->addWidget(remove); controls->addWidget(up); controls->addWidget(down); controls->addStretch();
        srcLay->addLayout(controls);
        connect(add, &QPushButton::clicked, &dialog, [&, list, kind] {
            if (kind == SourceListKind::Archives) {
                const QStringList paths = QFileDialog::getOpenFileNames(&dialog, tr("Add Fallout 4 BA2 archives"),
                    gamePath->text(), tr("Fallout 4 BA2 archives (*.ba2)"));
                for (const QString& path : paths) {
                    const QString native = QDir::toNativeSeparators(path);
                    if (list->findItems(native, Qt::MatchFixedString).isEmpty()) list->addItem(native);
                }
            } else if (kind == SourceListKind::Workspace) {
                const QString path = QFileDialog::getExistingDirectory(&dialog, tr("Add workspace folder (source materials & projects)"), m_browserRoot);
                if (!path.isEmpty()) {
                    const QString native = QDir::toNativeSeparators(path);
                    if (list->findItems(native, Qt::MatchFixedString).isEmpty()) list->addItem(native);
                }
            } else {
                const QString path = QFileDialog::getExistingDirectory(&dialog, tr("Add mod folder (Textures / Materials)"), m_textureRoot);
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

    QStringList initialWorkspaces = m_browserRoots;
    if (initialWorkspaces.isEmpty()) {
        initialWorkspaces = appSettings.value(QStringLiteral("Browser/workspaceFolders")).toStringList();
        const QString singleWs = appSettings.value(QStringLiteral("Browser/rootFolder")).toString();
        if (initialWorkspaces.isEmpty() && !singleWs.isEmpty()) initialWorkspaces.append(singleWs);
    }
    QStringList initialMods = appSettings.value(QStringLiteral("TextureSources/modFolders")).toStringList();
    const QString legacyRoot = appSettings.value(QStringLiteral("textureRoot")).toString();
    if (initialMods.isEmpty() && !legacyRoot.isEmpty()) initialMods.append(legacyRoot);
    const QStringList initialArchives = appSettings.value(QStringLiteral("TextureSources/archives")).toStringList();

    auto* workspaceList = addPathList(tr("Workspace folders (source materials & projects)"), initialWorkspaces, SourceListKind::Workspace);
    auto* modList = addPathList(tr("Loose mod folders (textures & materials) - highest priority first"), initialMods, SourceListKind::ModFolders);
    auto* archiveList = addPathList(tr("Fallout 4 BA2 archives (textures & materials) - highest priority first"), initialArchives, SourceListKind::Archives);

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
            const QStringList ba2s = dataDir.entryList(
                {QStringLiteral("*Textures*.ba2"), QStringLiteral("*Materials*.ba2")},
                QDir::Files, QDir::Name);
            for (const QString& f : ba2s) {
                const QString native = QDir::toNativeSeparators(dataDir.filePath(f));
                if (archiveList->findItems(native, Qt::MatchFixedString).isEmpty()) {
                    archiveList->addItem(native);
                    ++addedBa2;
                }
            }
        }
        QMessageBox::information(&dialog, tr("Auto-Detect Fallout 4"),
            tr("Detected Fallout 4 Data folder:\n%1\n\nAdded %2 texture/material BA2 archive(s).")
                .arg(QDir::toNativeSeparators(resolvedData)).arg(addedBa2));
    });
    connect(browseGame, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getExistingDirectory(&dialog, tr("Select Fallout 4 Data directory"), gamePath->text());
        if (!path.isEmpty()) gamePath->setText(QDir::toNativeSeparators(path));
    });
    stack->addWidget(srcPage);

    // ── Page 2: Preview Environments (EXR / HDRI / Cubemaps) ────────────────
    auto* envPage = new QWidget(stack);
    auto* envLay = new QVBoxLayout(envPage);
    envLay->setContentsMargins(6, 2, 6, 2);
    envLay->setSpacing(8);

    auto* envIntro = new QLabel(tr("Preview environments (.exr, .hdr HDRIs and .dds cubemaps) are editor preferences only. They are never serialized into a material."), envPage);
    envIntro->setWordWrap(true);
    envLay->addWidget(envIntro);

    auto* envForm = new QFormLayout();
    auto* defaultRow = new QWidget(envPage);
    auto* defaultLayout = new QHBoxLayout(defaultRow);
    defaultLayout->setContentsMargins(0, 0, 0, 0);
    defaultLayout->setSpacing(6);
    const QString initialDefCube = envSettings.value(QStringLiteral("PreviewCubemaps/defaultPath"),
        PreviewEnvironmentSettings::defaultEnvironmentPath()).toString();
    auto* defaultPath = new QLineEdit(QDir::toNativeSeparators(initialDefCube), defaultRow);
    defaultPath->setPlaceholderText(tr("Path to default .exr, .hdr, or .dds environment…"));
    auto* browseDefault = new QPushButton(tr("Browse…"), defaultRow);
    defaultLayout->addWidget(defaultPath, 1);
    defaultLayout->addWidget(browseDefault);
    envForm->addRow(tr("Default environment"), defaultRow);
    envLay->addLayout(envForm);

    auto* envFoldersLabel = new QLabel(tr("Environment folders (auto-scans .exr, .hdr, .dds)"), envPage);
    envFoldersLabel->setObjectName(QStringLiteral("SectionTitle"));
    envLay->addWidget(envFoldersLabel);
    auto* envFoldersList = new QListWidget(envPage);
    const QStringList initialEnvFolders = envSettings.value(QStringLiteral("PreviewCubemaps/folders")).toStringList();
    for (const QString& f : initialEnvFolders)
        envFoldersList->addItem(QDir::toNativeSeparators(f));
    envLay->addWidget(envFoldersList, 1);
    auto* envFolderButtons = new QHBoxLayout();
    auto* addEnvFolder = new QPushButton(tr("Add Folder…"), envPage);
    auto* removeEnvFolder = new QPushButton(tr("Remove"), envPage);
    envFolderButtons->addWidget(addEnvFolder);
    envFolderButtons->addWidget(removeEnvFolder);
    envFolderButtons->addStretch();
    envLay->addLayout(envFolderButtons);

    auto* customLabel = new QLabel(tr("Environments (.exr / .hdr / .dds)"), envPage);
    customLabel->setObjectName(QStringLiteral("SectionTitle"));
    envLay->addWidget(customLabel);
    auto* customList = new QListWidget(envPage);
    const QStringList initialCubeNames = envSettings.value(QStringLiteral("PreviewCubemaps/names")).toStringList();
    const QStringList initialCubePaths = envSettings.value(QStringLiteral("PreviewCubemaps/paths")).toStringList();
    for (int i = 0; i < qMin(initialCubeNames.size(), initialCubePaths.size()); ++i) {
        auto* item = new QListWidgetItem(QStringLiteral("%1 - %2").arg(initialCubeNames[i], initialCubePaths[i]), customList);
        item->setData(Qt::UserRole, initialCubeNames[i]);
        item->setData(Qt::UserRole + 1, initialCubePaths[i]);
    }
    envLay->addWidget(customList, 1);
    auto* customButtons = new QHBoxLayout();
    auto* addCube = new QPushButton(tr("Add File…"), envPage);
    auto* removeCube = new QPushButton(tr("Remove"), envPage);
    auto* restoreBundled = new QPushButton(tr("Restore Bundled"), envPage);
    restoreBundled->setToolTip(tr("Re-add any shipped environments from the bundled environments folder."));
    customButtons->addWidget(addCube);
    customButtons->addWidget(removeCube);
    customButtons->addWidget(restoreBundled);
    customButtons->addStretch();
    envLay->addLayout(customButtons);

    connect(browseDefault, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Select default preview environment"), defaultPath->text(),
            tr("Preview environments (*.exr *.hdr *.dds);;OpenEXR (*.exr);;Radiance HDR (*.hdr);;DDS cubemap (*.dds);;All files (*.*)"));
        if (!path.isEmpty()) defaultPath->setText(QDir::toNativeSeparators(path));
    });
    connect(addEnvFolder, &QPushButton::clicked, &dialog, [&] {
        const QString dir = QFileDialog::getExistingDirectory(&dialog, tr("Select folder containing .exr / .hdr / .dds environments"), m_recentDirectory);
        if (dir.isEmpty()) return;
        const QString native = QDir::toNativeSeparators(dir);
        if (envFoldersList->findItems(native, Qt::MatchFixedString).isEmpty())
            envFoldersList->addItem(native);
    });
    connect(removeEnvFolder, &QPushButton::clicked, &dialog, [envFoldersList] { delete envFoldersList->takeItem(envFoldersList->currentRow()); });
    connect(addCube, &QPushButton::clicked, &dialog, [&] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("Add preview environment"), {},
            tr("Preview environments (*.exr *.hdr *.dds);;OpenEXR (*.exr);;Radiance HDR (*.hdr);;DDS cubemap (*.dds);;All files (*.*)"));
        if (path.isEmpty()) return;
        bool ok = false;
        const QString suggested = QFileInfo(path).completeBaseName();
        const QString name = QInputDialog::getText(&dialog, tr("Environment name"), tr("Name"), QLineEdit::Normal, suggested, &ok).trimmed();
        if (!ok || name.isEmpty()) return;
        auto* item = new QListWidgetItem(QStringLiteral("%1 - %2").arg(name, QDir::toNativeSeparators(path)), customList);
        item->setData(Qt::UserRole, name);
        item->setData(Qt::UserRole + 1, QDir::toNativeSeparators(path));
    });
    connect(removeCube, &QPushButton::clicked, &dialog, [customList] { delete customList->takeItem(customList->currentRow()); });
    connect(restoreBundled, &QPushButton::clicked, &dialog, [customList] {
        const QString bundledDefault = PreviewEnvironmentSettings::defaultEnvironmentPath();
        if (!QFile::exists(bundledDefault)) return;
        QSet<QString> seen;
        for (int i = 0; i < customList->count(); ++i)
            seen.insert(QDir::cleanPath(QDir::fromNativeSeparators(customList->item(i)->data(Qt::UserRole + 1).toString())).toLower());
        const QDir envDir(QFileInfo(bundledDefault).absolutePath());
        const QStringList bundled = envDir.entryList({QStringLiteral("*.exr"), QStringLiteral("*.hdr"), QStringLiteral("*.dds")}, QDir::Files, QDir::Name);
        for (const QString& f : bundled) {
            const QString full = QDir::cleanPath(envDir.filePath(f));
            if (seen.contains(full.toLower())) continue;
            seen.insert(full.toLower());
            const QString name = PreviewEnvironmentSettings::cleanEnvironmentLabel(full);
            const QString native = QDir::toNativeSeparators(full);
            auto* item = new QListWidgetItem(QStringLiteral("%1 - %2").arg(name, native), customList);
            item->setData(Qt::UserRole, name);
            item->setData(Qt::UserRole + 1, native);
        }
    });
    stack->addWidget(envPage);

    // ── Page 3: AI Upscaler ──────────────────────────────────────────────────
    auto* aiPage = new QWidget(stack);
    auto* aiLay = new QVBoxLayout(aiPage);
    aiLay->setContentsMargins(6, 2, 6, 2);
    aiLay->setSpacing(6);
    auto* aiWidget = new NormalToAo::AiUpscalerWidget(extraUpscaleInputs, ensureUpscaleParam, ensureUpscaleFormat, aiPage);
    aiLay->addWidget(aiWidget, 1);
    stack->addWidget(aiPage);

    connect(nav, &QListWidget::currentRowChanged, stack, &QStackedWidget::setCurrentIndex);
    nav->setCurrentRow(qBound(0, initialPage, stack->count() - 1));

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    root->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) return false;

    // ── Save Page 0: General & Interface ─────────────────────────────────────
    const bool newAdv = ifaceCombo->currentData().toBool();
    if (newAdv != m_advancedInterface)
        setAdvancedInterface(newAdv);
    appSettings.setValue(QStringLiteral("Interface/autosaveEnabled"), autosaveEnabled->isChecked());
    appSettings.setValue(QStringLiteral("Interface/autosaveMinutes"), autosaveMinutes->value());
    appSettings.setValue(QStringLiteral("Interface/jsonSidecar"), jsonSidecar->isChecked());
    applyAutosaveSettings();

    const QString newStateDefPath = ssPathEdit->text().trimmed();
    if (newStateDefPath != QDir::toNativeSeparators(initialStateDefPath)) {
        if (newStateDefPath.isEmpty())
            appSettings.remove(QStringLiteral("surfaceStates/definitionsPath"));
        else
            appSettings.setValue(QStringLiteral("surfaceStates/definitionsPath"), QDir::fromNativeSeparators(newStateDefPath));
        m_preview->setMaterial(m_document);
    }

    // ── Save Page 1: Sources & Paths ─────────────────────────────────────────
    const auto listValues = [](QListWidget* list) {
        QStringList result;
        for (int i = 0; i < list->count(); ++i) result.append(list->item(i)->text());
        return result;
    };
    QStringList wsPaths;
    for (const QString& p : listValues(workspaceList)) {
        const QString clean = QDir::cleanPath(QDir::fromNativeSeparators(p.trimmed()));
        if (!clean.isEmpty() && !wsPaths.contains(clean, Qt::CaseInsensitive))
            wsPaths.append(clean);
    }
    const QStringList modPaths = listValues(modList);
    const QStringList archivePaths = listValues(archiveList);
    const QString newGamePath = gamePath->text().trimmed();
    const bool sourcesChanged = (wsPaths != initialWorkspaces) || (modPaths != initialMods)
        || (archivePaths != initialArchives) || (newGamePath != initialGamePath);
    if (sourcesChanged) {
        m_browserRoots = wsPaths;
        m_browserRoot = m_browserRoots.value(0);
        appSettings.setValue(QStringLiteral("Browser/workspaceFolders"), m_browserRoots);
        appSettings.setValue(QStringLiteral("Browser/rootFolder"), m_browserRoot);
        appSettings.setValue(QStringLiteral("TextureSources/fallout4Textures"), newGamePath);
        appSettings.setValue(QStringLiteral("TextureSources/modFolders"), modPaths);
        appSettings.setValue(QStringLiteral("TextureSources/archives"), archivePaths);
        appSettings.remove(QStringLiteral("textureRoot"));
        TextureArchive::clearCache();
        m_textureRoot = modPaths.value(0, newGamePath);
        m_preview->setTextureRoot(m_textureRoot);
        m_preview->reloadSubmeshMaterials();
        rebuildMaterialBrowser();
        rebuildWorkspace(m_currentPage);
    }

    // ── Save Page 2: Preview Environments ────────────────────────────────────
    const QStringList savedEnvFolders = listValues(envFoldersList);
    QStringList savedCubeNames, savedCubePaths;
    for (int i = 0; i < customList->count(); ++i) {
        savedCubeNames.append(customList->item(i)->data(Qt::UserRole).toString());
        savedCubePaths.append(customList->item(i)->data(Qt::UserRole + 1).toString());
    }
    const QString newDefCube = defaultPath->text().trimmed();
    const bool envChanged = (newDefCube != QDir::toNativeSeparators(initialDefCube))
        || (savedEnvFolders != initialEnvFolders)
        || (savedCubeNames != initialCubeNames)
        || (savedCubePaths != initialCubePaths);
    envSettings.setValue(QStringLiteral("PreviewCubemaps/defaultPath"), newDefCube);
    envSettings.setValue(QStringLiteral("PreviewCubemaps/folders"), savedEnvFolders);
    envSettings.setValue(QStringLiteral("PreviewCubemaps/names"), savedCubeNames);
    envSettings.setValue(QStringLiteral("PreviewCubemaps/paths"), savedCubePaths);
    if (envChanged)
        m_preview->reloadPreviewCubemaps();

    // ── Save Page 3: AI Upscaler ─────────────────────────────────────────────
    aiWidget->saveToSettings();

    statusBar()->showMessage(tr("Settings saved"), 2500);
    return true;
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

namespace {

void buildPbrFromLegacyBgsm(const Bgsm::Material& mat,
                            const QString& srcPath,
                            bool isSavedSrc,
                            const QString& cleanOut,
                            const QString& texRoot,
                            Pbr::MaterialDocument* outDoc,
                            TexturePacker::SourceCompileTarget* outTarget)
{
    const QString srcDir = isSavedSrc ? QFileInfo(srcPath).absolutePath() : QString();
    auto resolveTex = [&](const QString& raw) -> QString {
        const QString t = QDir::fromNativeSeparators(raw.trimmed());
        if (t.isEmpty()) return {};
        if (QFileInfo(t).isAbsolute() && QFileInfo::exists(t)) return QDir::cleanPath(t);
        if (!srcDir.isEmpty()) {
            const QString beside = QDir(srcDir).filePath(t);
            if (QFileInfo::exists(beside)) return QDir::cleanPath(beside);
        }
        const QString viaRoot = TextureImage::resolvePath(t, texRoot);
        if (!viaRoot.isEmpty() && QFileInfo::exists(viaRoot)) return QDir::cleanPath(viaRoot);
        return t;
    };
    auto vecToHex = [](const QVector3D& c) -> QString {
        const int r = std::clamp(int(std::lround(c.x() * 255.0f)), 0, 255);
        const int g = std::clamp(int(std::lround(c.y() * 255.0f)), 0, 255);
        const int b = std::clamp(int(std::lround(c.z() * 255.0f)), 0, 255);
        return QColor(r, g, b).name().toUpper();
    };
    auto srgbToLinear = [](double c) -> double {
        c = std::clamp(c, 0.0, 1.0);
        return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
    };
    auto linearToSrgb = [](double c) -> double {
        c = std::clamp(c, 0.0, 1.0);
        return (c <= 0.0031308) ? (c * 12.92) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
    };
    auto linearVecToHex = [&](double lr, double lg, double lb) -> QString {
        const int r = std::clamp(int(std::lround(linearToSrgb(lr) * 255.0)), 0, 255);
        const int g = std::clamp(int(std::lround(linearToSrgb(lg) * 255.0)), 0, 255);
        const int b = std::clamp(int(std::lround(linearToSrgb(lb) * 255.0)), 0, 255);
        return QColor(r, g, b).name().toUpper();
    };
    auto makeLink = [&](const QString& absPath, const QString& swz, bool srgb) -> QJsonObject {
        QJsonObject obj;
        obj.insert(QStringLiteral("path"), absPath);
        obj.insert(QStringLiteral("swizzle"), swz);
        obj.insert(QStringLiteral("srgb"), srgb);
        if (isSavedSrc) obj.insert(QStringLiteral("sourceBgsmSrc"), srcPath);
        return obj;
    };

    Pbr::MaterialDocument& doc = *outDoc;
    doc.reset();
    doc.setShaderMode(Pbr::ShaderMode::StandardSurface);
    if (isSavedSrc)
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("file"), srcPath);

    // 1. Base Color & Geometry Opacity
    const QString diffPath = resolveTex(mat.kind == Bgsm::Kind::Bgsm ? mat.diffuseTexture : mat.baseTexture);
    const QString opPath = resolveTex(mat.opacitySource);
    {
        Pbr::TextureSlotState bc;
        bc.enabled = true;
        bc.expanded = true;
        if (!diffPath.isEmpty()) {
            bc.path = diffPath;
            bc.values.insert(QStringLiteral("base_color_enabled"), true);
            bc.values.insert(QStringLiteral("base_color_override"), false);
            bc.values.insert(QStringLiteral("link_base_color"), makeLink(diffPath, QStringLiteral("rgb"), true));
        } else {
            bc.values.insert(QStringLiteral("base_color_enabled"), true);
            bc.values.insert(QStringLiteral("base_color_override"), true);
        }
        if (mat.kind == Bgsm::Kind::Bgem)
            bc.values.insert(QStringLiteral("base_color"), vecToHex(mat.baseColor));
        const bool isAlphaBlend = (mat.blendMode != Bgsm::AlphaBlendMode::None && mat.blendMode != Bgsm::AlphaBlendMode::Unknown);
        if (!opPath.isEmpty()) {
            bc.values.insert(QStringLiteral("geometry_opacity_enabled"), true);
            bc.values.insert(QStringLiteral("geometry_opacity_override"), false);
            bc.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), opPath}, {QStringLiteral("channel"), QStringLiteral("R")}});
            bc.values.insert(QStringLiteral("link_geometry_opacity"), makeLink(opPath, QStringLiteral("r"), false));
        } else if ((mat.alphaTest || isAlphaBlend) && !diffPath.isEmpty()) {
            bc.values.insert(QStringLiteral("geometry_opacity_enabled"), true);
            bc.values.insert(QStringLiteral("geometry_opacity_override"), false);
            bc.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), diffPath}, {QStringLiteral("channel"), QStringLiteral("A")}});
            bc.values.insert(QStringLiteral("link_geometry_opacity"), makeLink(diffPath, QStringLiteral("a"), false));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"), bc);
    }

    // 2. Geometry Normal
    const QString nrmPath = resolveTex(mat.normalTexture);
    if (!nrmPath.isEmpty()) {
        Pbr::TextureSlotState nrm;
        nrm.enabled = true;
        nrm.expanded = true;
        nrm.path = nrmPath;
        nrm.values.insert(QStringLiteral("geometry_normal_enabled"), true);
        nrm.values.insert(QStringLiteral("geometry_normal_override"), false);
        nrm.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("None"));
        nrm.values.insert(QStringLiteral("link_geometry_normal"), makeLink(nrmPath, QStringLiteral("rg"), false));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), nrm);
    }

    // Cubemap analysis (GARDEN CubemapBake + Fo4OpenPbrMath::SplitSpecular)
    bool hasCubeTint = false;
    double cubeLinR = 1.0, cubeLinG = 1.0, cubeLinB = 1.0, cubeLuma = 1.0;
    const QString envMapPath = resolveTex(mat.envmapTexture);
    if (mat.environmentMapping && !envMapPath.isEmpty()) {
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("envmap"), envMapPath);
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("envmapScale"), double(mat.environmentMappingMaskScale));
        const QVector<QImage> faces = TextureImage::loadCubemapFaces(envMapPath, texRoot);
        if (!faces.isEmpty()) {
            double sumR = 0.0, sumG = 0.0, sumB = 0.0;
            qint64 count = 0;
            for (const QImage& rawFace : faces) {
                if (rawFace.isNull()) continue;
                const QImage face = rawFace.convertToFormat(QImage::Format_RGBA8888);
                const int stepY = std::max(1, face.height() / 32);
                const int stepX = std::max(1, face.width() / 32);
                for (int y = 0; y < face.height(); y += stepY) {
                    const uchar* row = face.constScanLine(y);
                    for (int x = 0; x < face.width(); x += stepX) {
                        sumR += srgbToLinear(row[x * 4 + 0] / 255.0);
                        sumG += srgbToLinear(row[x * 4 + 1] / 255.0);
                        sumB += srgbToLinear(row[x * 4 + 2] / 255.0);
                        ++count;
                    }
                }
            }
            if (count > 0) {
                const double avgR = sumR / double(count), avgG = sumG / double(count), avgB = sumB / double(count);
                const double peak = std::max({avgR, avgG, avgB});
                cubeLuma = 0.2126 * avgR + 0.7152 * avgG + 0.0722 * avgB;
                if (peak > 1e-4) {
                    cubeLinR = avgR / peak; cubeLinG = avgG / peak; cubeLinB = avgB / peak;
                    const double chroma = std::max({std::abs(cubeLinR - cubeLinG), std::abs(cubeLinG - cubeLinB), std::abs(cubeLinR - cubeLinB)});
                    hasCubeTint = (chroma > 0.04);
                }
            }
        }
    }

    // 3. RMAOS
    const QString glossPath = resolveTex(mat.smoothnessSource);
    const QString specMaskPath = resolveTex(mat.specularMaskSource);
    const QString envMaskPath = resolveTex(mat.envmapMaskTexture);
    const QString smoothSpecPath = resolveTex(mat.kind == Bgsm::Kind::Bgsm ? mat.smoothSpecTexture : QString());
    const double smoothness = std::clamp(double(mat.smoothness), 0.0, 1.0);
    const double envGain = mat.environmentMapping ? std::clamp(double(mat.environmentMappingMaskScale), 0.0, 2.0) : 1.0;
    const double specWeightScale = mat.specularEnabled
        ? std::clamp(double(mat.specularMult) * (mat.environmentMapping ? std::clamp(envGain * std::max(cubeLuma * 2.0, 0.5), 0.5, 2.0) : 1.0), 0.0, 1.0)
        : 0.0;
    {
        Pbr::TextureSlotState rmaos;
        rmaos.enabled = true;
        rmaos.expanded = true;
        rmaos.values.insert(QStringLiteral("base_metalness_enabled"), true);
        rmaos.values.insert(QStringLiteral("base_metalness_override"), true);
        rmaos.values.insert(QStringLiteral("base_metalness"), 0.0);
        rmaos.values.insert(QStringLiteral("ambient_occlusion_enabled"), true);
        rmaos.values.insert(QStringLiteral("ambient_occlusion_override"), true);
        rmaos.values.insert(QStringLiteral("ambient_occlusion"), 1.0);

        const QString roughSrc = !glossPath.isEmpty() ? glossPath : smoothSpecPath;
        if (!roughSrc.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_roughness_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness_override"), false);
            rmaos.values.insert(QStringLiteral("swapR"), QJsonObject{{QStringLiteral("path"), roughSrc}, {QStringLiteral("channel"), QStringLiteral("R")}});
            QJsonObject roughTs{{QStringLiteral("invert"), true}};
            if (std::abs(smoothness - 1.0) > 1e-4) {
                roughTs.insert(QStringLiteral("brightnessScale"), smoothness);
                roughTs.insert(QStringLiteral("brightnessOffset"), 1.0 - smoothness);
            }
            rmaos.values.insert(QStringLiteral("texSettings_specular_roughness"), roughTs);
            rmaos.values.insert(QStringLiteral("link_specular_roughness"), makeLink(roughSrc, QStringLiteral("r"), false));
        } else {
            rmaos.values.insert(QStringLiteral("specular_roughness_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness_override"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness"), std::clamp(1.0 - smoothness, 0.0, 1.0));
        }

        const QString effSpecMask = !specMaskPath.isEmpty() ? specMaskPath : envMaskPath;
        if (mat.specularEnabled && !effSpecMask.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), false);
            rmaos.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), effSpecMask}, {QStringLiteral("channel"), QStringLiteral("R")}});
            if (std::abs(specWeightScale - 1.0) > 1e-4)
                rmaos.values.insert(QStringLiteral("texSettings_specular_weight"), QJsonObject{{QStringLiteral("brightnessScale"), specWeightScale}});
            rmaos.values.insert(QStringLiteral("link_specular_weight"), makeLink(effSpecMask, QStringLiteral("r"), false));
        } else if (mat.specularEnabled && !smoothSpecPath.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), false);
            rmaos.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), smoothSpecPath}, {QStringLiteral("channel"), QStringLiteral("G")}});
            if (std::abs(specWeightScale - 1.0) > 1e-4)
                rmaos.values.insert(QStringLiteral("texSettings_specular_weight"), QJsonObject{{QStringLiteral("brightnessScale"), specWeightScale}});
            rmaos.values.insert(QStringLiteral("link_specular_weight"), makeLink(smoothSpecPath, QStringLiteral("g"), false));
        } else {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), true);
            rmaos.values.insert(QStringLiteral("specular_weight"), specWeightScale);
        }
        if (mat.customPorosity) {
            rmaos.values.insert(QStringLiteral("porosity_enabled"), true);
            rmaos.values.insert(QStringLiteral("porosity_override"), true);
            rmaos.values.insert(QStringLiteral("porosity"), std::clamp(double(mat.porosityValue), 0.0, 1.0));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), rmaos);
    }

    // 4. Specular Color & IOR
    {
        const double scR = srgbToLinear(mat.specularColor.x()) * (hasCubeTint ? cubeLinR : 1.0);
        const double scG = srgbToLinear(mat.specularColor.y()) * (hasCubeTint ? cubeLinG : 1.0);
        const double scB = srgbToLinear(mat.specularColor.z()) * (hasCubeTint ? cubeLinB : 1.0);
        const double scPeak = std::max({scR, scG, scB, 1e-6});
        const double nR = scR / scPeak, nG = scG / scPeak, nB = scB / scPeak;
        const bool nonWhiteSpec = (std::abs(nR - 1.0) > 0.02 || std::abs(nG - 1.0) > 0.02 || std::abs(nB - 1.0) > 0.02);
        if (mat.specularEnabled && nonWhiteSpec) {
            Pbr::TextureSlotState sc;
            sc.enabled = true;
            sc.values.insert(QStringLiteral("specular_color_enabled"), true);
            sc.values.insert(QStringLiteral("specular_color_override"), true);
            sc.values.insert(QStringLiteral("specular_color"), linearVecToHex(nR, nG, nB));
            sc.values.insert(QStringLiteral("specular_ior_enabled"), true);
            sc.values.insert(QStringLiteral("specular_ior_override"), true);
            sc.values.insert(QStringLiteral("specular_ior"), 1.5);
            doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor"), sc);
        }
    }

    // 4b. Glass / Transmission
    if (mat.environmentMappingWindow || mat.glassEnabled || mat.refraction) {
        Pbr::TextureSlotState tx;
        tx.enabled = true;
        tx.expanded = true;
        const double txWeight = (mat.alpha < 0.99f) ? std::clamp(1.0 - double(mat.alpha), 0.1, 1.0) : 0.85;
        tx.values.insert(QStringLiteral("transmission_weight_enabled"), true);
        tx.values.insert(QStringLiteral("transmission_weight_override"), true);
        tx.values.insert(QStringLiteral("transmission_weight"), txWeight);
        tx.values.insert(QStringLiteral("transmission_color_enabled"), true);
        tx.values.insert(QStringLiteral("transmission_color_override"), true);
        tx.values.insert(QStringLiteral("transmission_color"), QStringLiteral("#FFFFFF"));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryTransmission"), tx);
        if (mat.environmentMappingWindow) doc.setThinWalled(true);
    }

    // 5. Emission
    const QString glowPath = resolveTex(mat.glowTexture);
    if ((mat.emitEnabled && !mat.externalEmittance) || !glowPath.isEmpty()) {
        const double er = srgbToLinear(mat.emittanceColor.x());
        const double eg = srgbToLinear(mat.emittanceColor.y());
        const double eb = srgbToLinear(mat.emittanceColor.z());
        const double ePeak = std::max({er, eg, eb});
        const double normR = (ePeak > 1e-6) ? (er / ePeak) : 1.0;
        const double normG = (ePeak > 1e-6) ? (eg / ePeak) : 1.0;
        const double normB = (ePeak > 1e-6) ? (eb / ePeak) : 1.0;

        Pbr::TextureSlotState em;
        em.enabled = true;
        em.expanded = true;
        em.values.insert(QStringLiteral("emission_color_enabled"), true);
        if (!glowPath.isEmpty()) {
            em.path = glowPath;
            em.values.insert(QStringLiteral("emission_color_override"), false);
            em.values.insert(QStringLiteral("link_emission_color"), makeLink(glowPath, QStringLiteral("rgb"), true));
        } else {
            em.values.insert(QStringLiteral("emission_color_override"), true);
            em.values.insert(QStringLiteral("emission_color"), linearVecToHex(normR, normG, normB));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissive"), em);

        Pbr::TextureSlotState ep;
        ep.enabled = true;
        ep.values.insert(QStringLiteral("emission_luminance_enabled"), true);
        ep.values.insert(QStringLiteral("emission_luminance_override"), true);
        ep.values.insert(QStringLiteral("emission_luminance"), std::max(0.0, double(mat.emittanceMult) * ((ePeak > 1e-6) ? ePeak : 1.0) * 100.0));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissiveParams"), ep);
    }

    // 6. Subsurface
    if (mat.subsurfaceLighting || mat.backLighting || mat.rimLighting || mat.translucency) {
        Pbr::TextureSlotState sss;
        sss.enabled = true;
        sss.expanded = true;
        const bool isWhite = (mat.translucencySubsurfaceColor - QVector3D(1.0f, 1.0f, 1.0f)).lengthSquared() < 1e-4f;
        sss.values.insert(QStringLiteral("subsurface_color_enabled"), true);
        sss.values.insert(QStringLiteral("subsurface_color_override"), true);
        sss.values.insert(QStringLiteral("subsurface_color"), vecToHex(mat.translucencySubsurfaceColor));
        sss.values.insert(QStringLiteral("subsurface_use_base_color"), isWhite);
        sss.values.insert(QStringLiteral("subsurface_weight_enabled"), true);
        sss.values.insert(QStringLiteral("subsurface_weight_override"), true);
        const double sssWeight = mat.backLighting
            ? std::clamp(double(mat.backLightPower), 0.0, 1.0)
            : std::clamp(double(mat.subsurfaceLightingRolloff), 0.0, 1.0);
        sss.values.insert(QStringLiteral("subsurface_weight"), sssWeight > 0.01 ? sssWeight : 0.3);
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), sss);
        if (mat.backLighting || mat.twoSided || (mat.translucency && !mat.translucencyThickObject))
            doc.setThinWalled(true);
    }

    // 7. Transparency, Depth, Core Shading, Decal, UV0 Transform
    const QString blendMode = mat.alphaTest ? QStringLiteral("Alpha Test")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Standard ? QStringLiteral("Alpha Blend")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Additive ? QStringLiteral("Additive")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Multiplicative ? QStringLiteral("Multiply") : QStringLiteral("Opaque"))));
    doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), blendMode);
    if (mat.alphaTest) doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), double(mat.alphaTestRef) / 255.0);
    if (mat.alpha < 0.999f) doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("alpha"), double(mat.alpha));
    doc.setSetting(QStringLiteral("Transparency/Depth"), QStringLiteral("depthWrite"), mat.zBufferWrite);
    doc.setSetting(QStringLiteral("Transparency/Depth"), QStringLiteral("depthTest"), mat.zBufferTest);
    if (mat.twoSided || mat.environmentMappingWindow) doc.setSetting(QStringLiteral("Shading/Core"), QStringLiteral("twoSided"), true);
    if (mat.modelSpaceNormals) doc.setSetting(QStringLiteral("Shading/Core"), QStringLiteral("normalSpace"), QStringLiteral("Model"));
    if (mat.decal) doc.setSetting(QStringLiteral("Decal"), QStringLiteral("enabled"), true);

    if (std::abs(mat.uScale - 1.0f) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("scaleU"), double(mat.uScale));
    if (std::abs(mat.vScale - 1.0f) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("scaleV"), double(mat.vScale));
    if (std::abs(mat.uOffset) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("offsetU"), double(mat.uOffset));
    if (std::abs(mat.vOffset) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("offsetV"), double(mat.vOffset));
    if (!mat.tileU) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("addressU"), QStringLiteral("Clamp"));
    if (!mat.tileV) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("addressV"), QStringLiteral("Clamp"));

    if (outTarget) {
        outTarget->baseName = QFileInfo(cleanOut).completeBaseName();
        outTarget->outputPbrmPath = QFileInfo(cleanOut).absolutePath() + QLatin1Char('/') + outTarget->baseName + QStringLiteral(".pbrm");
        const int matIdx = cleanOut.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
        if (matIdx > 0) {
            outTarget->modFolder = cleanOut.left(matIdx);
            const QString relDir = QFileInfo(cleanOut.mid(matIdx + 11)).path();
            const QString cleanRel = (relDir == QLatin1String(".")) ? QString() : relDir;
            outTarget->outputTextureDir = cleanRel.isEmpty()
                ? QDir(outTarget->modFolder).filePath(QStringLiteral("Textures"))
                : QDir(outTarget->modFolder).filePath(QStringLiteral("Textures/") + cleanRel);
            outTarget->relativeTexturePrefix = QDir::toNativeSeparators(cleanRel);
        } else {
            outTarget->modFolder = QFileInfo(cleanOut).absolutePath();
            outTarget->outputTextureDir = outTarget->modFolder;
        }
    }
}

Bgsm::Material bgsmFromPreviewSubmesh(const PreviewSubmesh& sm)
{
    Bgsm::Material mat;
    mat.kind = sm.shaderIsEffect ? Bgsm::Kind::Bgem : Bgsm::Kind::Bgsm;
    mat.version = 2;
    mat.uOffset = sm.uOffset; mat.vOffset = sm.vOffset;
    mat.uScale = sm.uScale; mat.vScale = sm.vScale;
    mat.alpha = sm.alpha;
    mat.alphaTest = sm.alphaTest;
    mat.alphaTestRef = quint8(std::clamp(sm.alphaThreshold, 0, 255));
    mat.blendMode = sm.alphaBlend ? Bgsm::AlphaBlendMode::Standard : Bgsm::AlphaBlendMode::None;
    mat.zBufferWrite = sm.zBufferWrite;
    mat.zBufferTest = sm.zBufferTest;
    mat.twoSided = sm.twoSided;
    mat.specularEnabled = sm.specularEnabled;
    mat.specularColor = sm.specularColor;
    mat.specularMult = sm.specularMult;
    mat.smoothness = sm.smoothness;
    mat.environmentMapping = sm.environmentMapping;
    mat.environmentMappingMaskScale = sm.envMapScale;
    mat.emitEnabled = sm.emitEnabled;
    mat.emittanceColor = sm.emissiveColor;
    mat.emittanceMult = sm.emissiveMult;
    mat.castShadows = true;
    mat.receiveShadows = true;
    if (mat.kind == Bgsm::Kind::Bgsm) {
        mat.diffuseTexture = sm.diffuseTexture;
        mat.normalTexture = sm.normalTexture;
        mat.smoothSpecTexture = sm.smoothSpecTexture;
        mat.glowTexture = sm.glowTexture;
        mat.glowmap = !sm.glowTexture.isEmpty();
        mat.envmapTexture = sm.envmapTexture;
        mat.greyscaleTexture = sm.greyscaleTexture;
    } else {
        mat.baseTexture = sm.diffuseTexture;
        mat.normalTexture = sm.normalTexture;
        mat.envmapTexture = sm.envmapTexture;
        mat.envmapMaskTexture = sm.envmapMaskTexture;
        mat.greyscaleTexture = sm.greyscaleTexture;
        mat.baseColor = sm.emissiveColor;
        mat.baseColorScale = sm.emissiveMult;
    }
    return mat;
}

} // namespace

void MainWindow::showBatchOperations()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Batch Operations"));
    dialog.resize(860, 580);
    auto* outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(10, 10, 10, 10);
    outer->setSpacing(8);

    auto* intro = new QLabel(
        tr("Runs one operation across every matching material under a folder. "
           "Dry Run previews changes without writing to disk; Apply writes atomically. Autosave sidecars are never touched."),
        &dialog);
    intro->setWordWrap(true);
    outer->addWidget(intro);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);

    const QString defaultFolder = !m_document.fileName().isEmpty()
        ? QFileInfo(m_document.fileName()).absolutePath()
        : (!m_browserRoot.isEmpty() ? m_browserRoot : m_recentDirectory);

    auto* folderRow = new QWidget(&dialog);
    auto* folderLayout = new QHBoxLayout(folderRow);
    folderLayout->setContentsMargins(0, 0, 0, 0);
    folderLayout->setSpacing(6);
    auto* folderEdit = new QLineEdit(QDir::toNativeSeparators(defaultFolder), folderRow);
    auto* folderBrowse = new QPushButton(tr("Browse…"), folderRow);
    folderLayout->addWidget(folderEdit, 1);
    folderLayout->addWidget(folderBrowse);
    form->addRow(tr("Folder"), folderRow);

    auto* operation = new QComboBox(&dialog);
    operation->addItem(tr("Batch Compile (.pbrmsrc -> .pbrm)"));
    operation->addItem(tr("Repair broken texture paths (by filename)"));
    operation->addItem(tr("Rewrite texture path prefix"));
    operation->addItem(tr("Set a setting key"));
    operation->addItem(tr("Re-save (normalize fields)"));
    operation->addItem(tr("Batch Convert Legacy (.bgsmsrc / .bgemsrc -> .pbrmsrc)"));
    operation->addItem(tr("Batch Decompile (.bgsm / .bgem -> .bgsmsrc / .bgemsrc)"));
    operation->addItem(tr("Patch NIF Embedded Materials (.nif -> .bgsm / .bgem)"));
    form->addRow(tr("Operation"), operation);

    auto* targetCombo = new QComboBox(&dialog);
    targetCombo->addItem(tr("Source Materials (*.pbrmsrc)"), QStringLiteral("pbrmsrc"));
    targetCombo->addItem(tr("Compiled Materials (*.pbrm)"), QStringLiteral("pbrm"));
    targetCombo->addItem(tr("All Materials (*.pbrmsrc, *.pbrm)"), QStringLiteral("both"));
    auto* targetLabel = new QLabel(tr("Target files"), &dialog);
    form->addRow(targetLabel, targetCombo);

    // Contextual row: Fallback Mod Output Folder (for Batch Compile)
    auto* modOutRow = new QWidget(&dialog);
    auto* modOutLay = new QHBoxLayout(modOutRow);
    modOutLay->setContentsMargins(0, 0, 0, 0);
    modOutLay->setSpacing(6);
    const QStringList savedModFolders = QSettings().value(QStringLiteral("Compile/modFolders")).toStringList();
    auto* modOutEdit = new QLineEdit(savedModFolders.value(0), modOutRow);
    modOutEdit->setPlaceholderText(tr("Optional fallback mod Data folder (used if a .pbrmsrc has no saved compile target)"));
    auto* modOutBrowse = new QPushButton(tr("Browse…"), modOutRow);
    modOutLay->addWidget(modOutEdit, 1);
    modOutLay->addWidget(modOutBrowse);
    auto* modOutLabel = new QLabel(tr("Output mod folder"), &dialog);
    form->addRow(modOutLabel, modOutRow);

    // Contextual rows: Prefix Rewrite
    auto* oldPrefixEdit = new QLineEdit(&dialog);
    oldPrefixEdit->setPlaceholderText(tr("e.g. OldMod/Textures/ or E:/OldPath/"));
    auto* oldPrefixLabel = new QLabel(tr("Old prefix"), &dialog);
    form->addRow(oldPrefixLabel, oldPrefixEdit);

    auto* newPrefixEdit = new QLineEdit(&dialog);
    newPrefixEdit->setPlaceholderText(tr("e.g. NewMod/Textures/ or E:/NewPath/"));
    auto* newPrefixLabel = new QLabel(tr("New prefix"), &dialog);
    form->addRow(newPrefixLabel, newPrefixEdit);

    // Contextual rows: Set a setting key
    auto* sectionEdit = new QLineEdit(&dialog);
    sectionEdit->setPlaceholderText(tr("e.g. Shading/Core"));
    auto* sectionLabel = new QLabel(tr("Section"), &dialog);
    form->addRow(sectionLabel, sectionEdit);

    auto* keyEdit = new QLineEdit(&dialog);
    keyEdit->setPlaceholderText(tr("e.g. specularAa"));
    auto* keyLabel = new QLabel(tr("Key"), &dialog);
    form->addRow(keyLabel, keyEdit);

    auto* valueEdit = new QLineEdit(&dialog);
    valueEdit->setPlaceholderText(tr("true, false, a number, or text"));
    auto* valueLabel = new QLabel(tr("Value"), &dialog);
    form->addRow(valueLabel, valueEdit);

    outer->addLayout(form);

    auto* report = new QPlainTextEdit(&dialog);
    report->setReadOnly(true);
    report->setPlaceholderText(tr("Dry Run or Apply output will appear here…"));
    QFont monoFont = report->font();
    monoFont.setFamily(QStringLiteral("Consolas"));
    report->setFont(monoFont);
    outer->addWidget(report, 1);

    auto* progress = new QProgressBar(&dialog);
    progress->setVisible(false);
    outer->addWidget(progress);

    auto* buttons = new QDialogButtonBox(&dialog);
    auto* dryRunButton = buttons->addButton(tr("Dry Run"), QDialogButtonBox::ActionRole);
    auto* applyButton = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
    buttons->addButton(QDialogButtonBox::Close);
    outer->addWidget(buttons);

    const auto setRowVisible = [](QLabel* lbl, QWidget* field, bool vis) {
        lbl->setVisible(vis);
        field->setVisible(vis);
    };
    const auto updateFieldState = [&] {
        const int op = operation->currentIndex();
        setRowVisible(targetLabel, targetCombo, op >= 1 && op <= 4);
        setRowVisible(modOutLabel, modOutRow, op == 0 || op == 7);
        modOutEdit->setPlaceholderText(op == 7
            ? tr("Optional output Data folder (writes patched Meshes/ + Materials/ here; leave blank to patch in-place with .bak backup)")
            : tr("Optional fallback mod Data folder (used if a .pbrmsrc has no saved compile target)"));
        setRowVisible(oldPrefixLabel, oldPrefixEdit, op == 2);
        setRowVisible(newPrefixLabel, newPrefixEdit, op == 2);
        setRowVisible(sectionLabel, sectionEdit, op == 3);
        setRowVisible(keyLabel, keyEdit, op == 3);
        setRowVisible(valueLabel, valueEdit, op == 3);
    };
    updateFieldState();
    connect(operation, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [updateFieldState](int) { updateFieldState(); });
    connect(folderBrowse, &QPushButton::clicked, &dialog, [&dialog, folderEdit] {
        const QString folder = QFileDialog::getExistingDirectory(&dialog, tr("Choose material folder"), folderEdit->text());
        if (!folder.isEmpty()) folderEdit->setText(QDir::toNativeSeparators(folder));
    });
    connect(modOutBrowse, &QPushButton::clicked, &dialog, [&dialog, modOutEdit] {
        const QString folder = QFileDialog::getExistingDirectory(&dialog, tr("Choose fallback mod Data folder"), modOutEdit->text());
        if (!folder.isEmpty()) modOutEdit->setText(QDir::toNativeSeparators(folder));
    });

    const auto runBatch = [&, this](bool apply) {
        report->clear();
        const int op = operation->currentIndex();
        const QString rootDir = folderEdit->text().trimmed();
        if (rootDir.isEmpty() || !QDir(rootDir).exists()) {
            report->appendPlainText(tr("Folder does not exist: %1").arg(rootDir));
            return;
        }

        QStringList filters;
        if (op == 0) {
            filters << QStringLiteral("*.pbrmsrc");
        } else if (op == 5) {
            filters << QStringLiteral("*.bgsmsrc") << QStringLiteral("*.bgemsrc");
        } else if (op == 6) {
            filters << QStringLiteral("*.bgsm") << QStringLiteral("*.bgem");
        } else if (op == 7) {
            filters << QStringLiteral("*.nif");
        } else {
            const QString mode = targetCombo->currentData().toString();
            if (mode == QLatin1String("pbrmsrc") || mode == QLatin1String("both")) filters << QStringLiteral("*.pbrmsrc");
            if (mode == QLatin1String("pbrm") || mode == QLatin1String("both")) filters << QStringLiteral("*.pbrm");
        }

        QStringList files;
        QDirIterator it(rootDir, filters, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) files.append(it.next());
        files.sort(Qt::CaseInsensitive);
        if (files.isEmpty()) {
            report->appendPlainText(tr("No matching files (%1) found under %2.").arg(filters.join(QStringLiteral(", ")), rootDir));
            return;
        }

        QVector<TextureImage::Resource> resources;
        if (op == 1) resources = TextureImage::enumerate(m_textureRoot);

        const QString oldPref = QDir::fromNativeSeparators(oldPrefixEdit->text().trimmed());
        const QString newPref = QDir::fromNativeSeparators(newPrefixEdit->text().trimmed());
        if (op == 2 && oldPref.isEmpty()) {
            report->appendPlainText(tr("Old prefix is required for prefix rewrite."));
            return;
        }

        QJsonValue settingValue;
        if (op == 3) {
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

        progress->setRange(0, files.size());
        progress->setValue(0);
        progress->setVisible(true);
        dryRunButton->setEnabled(false);
        applyButton->setEnabled(false);
        QApplication::setOverrideCursor(Qt::WaitCursor);

        int changed = 0, skippedCount = 0, failed = 0;
        const QString fallbackMod = QDir::cleanPath(QDir::fromNativeSeparators(modOutEdit->text().trimmed()));

        for (int fiIdx = 0; fiIdx < files.size(); ++fiIdx) {
            const QString& file = files[fiIdx];
            progress->setValue(fiIdx);
            QApplication::processEvents();

            if (op == 5) {
                // Batch Convert Legacy (.bgsmsrc / .bgemsrc -> .pbrmsrc using GARDEN OpenPBR math)
                const QFileInfo fi(file);
                const QString outPbrmSrc = QDir::cleanPath(fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".pbrmsrc")));
                if (!apply) {
                    report->appendPlainText(tr("[WOULD CONVERT] %1 -> %2").arg(fi.fileName(), QFileInfo(outPbrmSrc).fileName()));
                    ++changed;
                    continue;
                }
                Bgsm::Material mat;
                QString err;
                if (!Bgsm::readFile(file, &mat, &err)) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(fi.fileName(), err));
                    ++failed;
                    continue;
                }
                Pbr::MaterialDocument doc;
                TexturePacker::SourceCompileTarget target;
                buildPbrFromLegacyBgsm(mat, QDir::cleanPath(QDir::fromNativeSeparators(file)), true, outPbrmSrc, m_textureRoot, &doc, &target);
                if (!TexturePacker::saveSourceFile(outPbrmSrc, doc, target, &err)) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(fi.fileName(), err));
                    ++failed;
                    continue;
                }
                // Two-way link: record linked .pbrmsrc path back into the .bgsmsrc / .bgemsrc JSON
                if (mat.linkedPbrSourcePath != outPbrmSrc) {
                    mat.linkedPbrSourcePath = outPbrmSrc;
                    QFile lf(file);
                    if (lf.open(QIODevice::WriteOnly | QIODevice::Truncate))
                        lf.write(Bgsm::writeJson(mat));
                }
                report->appendPlainText(tr("[CONVERTED] %1 -> %2").arg(fi.fileName(), QFileInfo(outPbrmSrc).fileName()));
                ++changed;
                continue;
            }

            if (op == 6) {
                // Batch Decompile (.bgsm / .bgem -> .bgsmsrc / .bgemsrc + lossless PNGs)
                const QFileInfo fi(file);
                const QString ext = file.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive) ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc");
                const QString outSrc = QDir::cleanPath(fi.absoluteDir().filePath(fi.completeBaseName() + ext));
                if (!apply) {
                    report->appendPlainText(tr("[WOULD DECOMPILE] %1 -> %2").arg(fi.fileName(), QFileInfo(outSrc).fileName()));
                    ++changed;
                    continue;
                }
                Bgsm::Material mat;
                QString err;
                if (!Bgsm::readFile(file, &mat, &err)) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(fi.fileName(), err));
                    ++failed;
                    continue;
                }
                int extracted = 0;
                if (!Bgsm::decompileFromBinary(mat, file, outSrc, m_textureRoot, &extracted, &err)) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(fi.fileName(), err));
                    ++failed;
                    continue;
                }
                report->appendPlainText(tr("[DECOMPILED] %1 -> %2 (%3 texture(s))").arg(fi.fileName(), QFileInfo(outSrc).fileName()).arg(extracted));
                ++changed;
                continue;
            }

            if (op == 7) {
                // Batch Patch NIF Embedded Materials (.nif -> real binary .bgsm/.bgem + patched .nif)
                QString err;
                const QVector<PreviewSubmesh> embedded = PreviewMeshes::scanNifEmbeddedMaterials(file, &err);
                if (!err.isEmpty()) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(QDir(rootDir).relativeFilePath(file), err));
                    ++failed;
                    continue;
                }
                if (embedded.isEmpty()) {
                    ++skippedCount;
                    continue;
                }

                const QString normFile = QDir::cleanPath(QDir::fromNativeSeparators(file));
                const QFileInfo fi(normFile);
                const QString nifStem = fi.completeBaseName();

                // Determine relative path under Meshes/ (or relative to rootDir)
                QString relUnderMeshes;
                QString dataRoot;
                const int meshesIdx = normFile.indexOf(QStringLiteral("/meshes/"), 0, Qt::CaseInsensitive);
                if (meshesIdx >= 0) {
                    dataRoot = normFile.left(meshesIdx);
                    relUnderMeshes = normFile.mid(meshesIdx + 8); // after "/meshes/"
                } else {
                    dataRoot = QDir::cleanPath(QDir::fromNativeSeparators(rootDir));
                    relUnderMeshes = QDir(dataRoot).relativeFilePath(normFile);
                }
                const QString relDirPart = QFileInfo(relUnderMeshes).path();
                const QString matSubdir = (relDirPart == QLatin1String(".") || relDirPart.isEmpty()) ? QString() : relDirPart;

                const QString targetDataRoot = !fallbackMod.isEmpty() ? fallbackMod : dataRoot;
                const QString outNifPath = !fallbackMod.isEmpty()
                    ? QDir::cleanPath(QDir(targetDataRoot).filePath(QStringLiteral("Meshes/") + relUnderMeshes))
                    : normFile;

                auto sanitizeName = [](QString s) {
                    for (QChar& c : s) {
                        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-')) c = QLatin1Char('_');
                    }
                    while (s.contains(QStringLiteral("__"))) s.replace(QStringLiteral("__"), QStringLiteral("_"));
                    return s.trimmed();
                };

                // Deduplicate identical BGSM/BGEM binary payloads within the same NIF
                QHash<QByteArray, QString> payloadToRelMat;
                QVector<QPair<QString, QByteArray>> filesToWrite;
                QVector<PreviewMeshes::NifShaderPatch> patches;
                QStringList shapeLines;

                for (int si = 0; si < embedded.size(); ++si) {
                    const PreviewSubmesh& sm = embedded[si];
                    const Bgsm::Material mat = bgsmFromPreviewSubmesh(sm);
                    const QByteArray binBytes = Bgsm::writeBinary(mat);
                    const QString ext = sm.shaderIsEffect ? QStringLiteral(".bgem") : QStringLiteral(".bgsm");

                    QString relMatGamePath;
                    const auto dupIt = payloadToRelMat.constFind(binBytes);
                    if (dupIt != payloadToRelMat.constEnd()) {
                        relMatGamePath = dupIt.value();
                    } else {
                        QString matBase = nifStem;
                        if (embedded.size() > 1) {
                            QString sh = sanitizeName(sm.name);
                            if (sh.isEmpty()) sh = QStringLiteral("shader_%1").arg(si);
                            if (sh.compare(nifStem, Qt::CaseInsensitive) != 0)
                                matBase += QLatin1Char('_') + sh;
                        }
                        // Avoid filename collisions within this NIF
                        QString candidateRel = matSubdir.isEmpty()
                            ? (QStringLiteral("Materials/") + matBase + ext)
                            : (QStringLiteral("Materials/") + matSubdir + QLatin1Char('/') + matBase + ext);
                        int suffix = 2;
                        while (std::any_of(filesToWrite.cbegin(), filesToWrite.cend(), [&](const auto& kv) {
                            return kv.first.compare(candidateRel, Qt::CaseInsensitive) == 0;
                        })) {
                            const QString numbered = QStringLiteral("%1_%2").arg(matBase).arg(suffix++);
                            candidateRel = matSubdir.isEmpty()
                                ? (QStringLiteral("Materials/") + numbered + ext)
                                : (QStringLiteral("Materials/") + matSubdir + QLatin1Char('/') + numbered + ext);
                        }
                        relMatGamePath = QDir::toNativeSeparators(candidateRel);
                        payloadToRelMat.insert(binBytes, relMatGamePath);
                        filesToWrite.push_back({candidateRel, binBytes});
                    }

                    patches.push_back({sm.shaderBlockRef, sm.shaderIsEffect, relMatGamePath});
                    shapeLines << tr("    %1 -> %2").arg(sm.name, relMatGamePath);
                }

                if (!apply) {
                    report->appendPlainText(tr("[WOULD PATCH] %1 (%2 shader(s), %3 material file(s))")
                        .arg(QDir(rootDir).relativeFilePath(file)).arg(patches.size()).arg(filesToWrite.size()));
                    for (const QString& ln : shapeLines) report->appendPlainText(ln);
                    ++changed;
                    continue;
                }

                // Write binary .bgsm / .bgem files
                bool writeOk = true;
                for (const auto& kv : filesToWrite) {
                    const QString absMat = QDir::cleanPath(QDir(targetDataRoot).filePath(kv.first));
                    QDir().mkpath(QFileInfo(absMat).absolutePath());
                    QFile mf(absMat);
                    if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate) || mf.write(kv.second) != kv.second.size()) {
                        err = tr("Failed writing %1: %2").arg(absMat, mf.errorString());
                        writeOk = false;
                        break;
                    }
                }
                if (!writeOk) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(QDir(rootDir).relativeFilePath(file), err));
                    ++failed;
                    continue;
                }

                // If patching in-place, create a one-time .bak backup if not already present
                if (fallbackMod.isEmpty()) {
                    const QString bakPath = normFile + QStringLiteral(".bak");
                    if (!QFileInfo::exists(bakPath)) QFile::copy(normFile, bakPath);
                }

                if (!PreviewMeshes::patchNifShaderMaterialPaths(normFile, patches, outNifPath, &err)) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(QDir(rootDir).relativeFilePath(file), err));
                    ++failed;
                    continue;
                }
                report->appendPlainText(tr("[PATCHED] %1 (%2 shader(s), %3 material file(s))")
                    .arg(QDir(rootDir).relativeFilePath(file)).arg(patches.size()).arg(filesToWrite.size()));
                ++changed;
                continue;
            }

            const bool isSrc = file.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
            Pbr::MaterialDocument document;
            TexturePacker::SourceCompileTarget srcTarget;
            QString error;
            const bool loaded = isSrc
                ? TexturePacker::loadSourceFile(file, &document, &srcTarget, &error)
                : document.load(file, &error);
            if (!loaded) {
                report->appendPlainText(tr("[FAIL] %1: load failed: %2").arg(QDir::toNativeSeparators(file), error));
                ++failed;
                continue;
            }

            if (op == 0) {
                // Batch Compile (.pbrmsrc -> .pbrm)
                QString outPbrm = srcTarget.outputPbrmPath;
                QString outTexDir = srcTarget.outputTextureDir;
                QString relPref = srcTarget.relativeTexturePrefix;
                const QString baseName = srcTarget.baseName.isEmpty() ? QFileInfo(file).completeBaseName() : srcTarget.baseName;

                if (outPbrm.isEmpty() || outTexDir.isEmpty()) {
                    const QString modRoot = !srcTarget.modFolder.isEmpty() ? srcTarget.modFolder : fallbackMod;
                    if (modRoot.isEmpty()) {
                        report->appendPlainText(tr("[SKIP] %1: no saved compile target and no fallback Output mod folder set.").arg(QDir::toNativeSeparators(file)));
                        ++skippedCount;
                        continue;
                    }
                    QString subdir;
                    const QString normFile = QDir::fromNativeSeparators(file);
                    const int mIdx = normFile.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
                    if (mIdx >= 0) {
                        const QString after = normFile.mid(mIdx + 11);
                        const QString dirPart = QFileInfo(after).path();
                        if (dirPart != QLatin1String(".")) subdir = dirPart;
                    }
                    const QDir modDir(modRoot);
                    const QString matRel = subdir.isEmpty() ? QStringLiteral("Materials") : (QStringLiteral("Materials/") + subdir);
                    const QString texRel = subdir.isEmpty() ? QStringLiteral("Textures") : (QStringLiteral("Textures/") + subdir);
                    outPbrm = QDir::cleanPath(modDir.filePath(matRel + QLatin1Char('/') + baseName + QStringLiteral(".pbrm")));
                    outTexDir = QDir::cleanPath(modDir.filePath(texRel));
                    relPref = subdir;
                }

                if (!apply) {
                    report->appendPlainText(tr("[WOULD COMPILE] %1 -> %2").arg(QFileInfo(file).fileName(), QDir::toNativeSeparators(outPbrm)));
                    ++changed;
                    continue;
                }

                const QVector<TexturePacker::PackInput> inputs = TexturePacker::extractInputsFromDocument(document, m_textureRoot);
                TexturePacker::PackOptions opts;
                opts.baseName = baseName;
                opts.outputTextureDir = outTexDir;
                opts.relativeTexturePrefix = relPref;
                opts.opaqueBaseColor = document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
                opts.packIntoOpaqueBaseColorAlpha = srcTarget.packIntoOpaqueBaseColorAlpha;
                opts.packIntoNormalBA = srcTarget.packIntoNormalBA;
                opts.normalPackMode = srcTarget.normalPackMode;
                opts.allowCrossSlotPacking = srcTarget.allowCrossSlotPacking;
                opts.foldConstantChannels = srcTarget.foldConstantChannels;
                opts.toksvigRoughnessMips = srcTarget.toksvigRoughnessMips;
                opts.grayscaleChromaThreshold = srcTarget.grayscaleChromaThreshold;
                opts.previousOutputHashes = srcTarget.lastOutputHashes;

                TexturePacker::PackPlan plan = TexturePacker::planPack(inputs, opts);
                TexturePacker::deduplicateAgainstModFolder(plan, outPbrm, outTexDir);
                QStringList removedStale;
                int packSkipped = 0;
                const bool okPack = TexturePacker::executePack(plan, inputs, opts, srcTarget.lastCompiledFiles, &removedStale, &packSkipped, &error);
                const bool okSave = okPack && TexturePacker::saveCompiledV7(outPbrm, document, plan, &error);
                if (!okSave) {
                    report->appendPlainText(tr("[FAIL] %1: %2").arg(QFileInfo(file).fileName(), error));
                    ++failed;
                    continue;
                }
                srcTarget.baseName = baseName;
                srcTarget.outputPbrmPath = outPbrm;
                srcTarget.outputTextureDir = outTexDir;
                srcTarget.relativeTexturePrefix = relPref;
                srcTarget.lastCompiledFiles.clear();
                srcTarget.lastOutputHashes.clear();
                for (const auto& out : plan.outputs) {
                    if (out.linked) continue;
                    srcTarget.lastCompiledFiles.append(out.fileName);
                    if (!out.contentHash.isEmpty()) srcTarget.lastOutputHashes.insert(out.fileName, out.contentHash);
                }
                TexturePacker::saveSourceFile(file, document, srcTarget);
                report->appendPlainText(tr("[COMPILED] %1 -> %2 (%3 output(s), %4 cached)")
                    .arg(QFileInfo(file).fileName(), QDir::toNativeSeparators(outPbrm)).arg(plan.outputs.size()).arg(packSkipped));
                ++changed;
                continue;
            }

            const QJsonObject before = document.toJson();
            QStringList notes;
            if (op == 1 || op == 2) {
                auto rewritePath = [&](const QString& curPath, const QString& label) -> QString {
                    if (curPath.trimmed().isEmpty()) return curPath;
                    if (op == 1) {
                        if (!TextureImage::resolvePath(curPath, m_textureRoot).isEmpty()) return curPath;
                        const QString fileName = QFileInfo(curPath).fileName();
                        for (const TextureImage::Resource& resource : resources) {
                            if (QFileInfo(resource.path).fileName().compare(fileName, Qt::CaseInsensitive) != 0) continue;
                            notes << tr("%1: %2 -> %3").arg(label, curPath, resource.path);
                            return resource.path;
                        }
                        return curPath;
                    }
                    const QString norm = QDir::fromNativeSeparators(curPath);
                    if (norm.startsWith(oldPref, Qt::CaseInsensitive)) {
                        const QString updated = newPref + norm.mid(oldPref.size());
                        if (updated != curPath) {
                            notes << tr("%1: %2 -> %3").arg(label, curPath, updated);
                            return updated;
                        }
                    }
                    return curPath;
                };

                for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
                    const QJsonObject set = document.textureSet(setName);
                    for (auto slotIt = set.constBegin(); slotIt != set.constEnd(); ++slotIt) {
                        auto state = Pbr::TextureSlotState::fromJson(slotIt.value().toObject());
                        bool slotChanged = false;
                        const QString nextMain = rewritePath(state.path, setName + QLatin1Char('/') + slotIt.key());
                        if (nextMain != state.path) { state.path = nextMain; slotChanged = true; }
                        for (const QString& swKey : {QStringLiteral("swapR"), QStringLiteral("swapG"), QStringLiteral("swapB"), QStringLiteral("swapA")}) {
                            if (!state.values.contains(swKey) || !state.values.value(swKey).isObject()) continue;
                            QJsonObject swObj = state.values.value(swKey).toObject();
                            const QString swPath = swObj.value(QStringLiteral("path")).toString();
                            const QString nextSw = rewritePath(swPath, setName + QLatin1Char('/') + slotIt.key() + QLatin1Char('.') + swKey);
                            if (nextSw != swPath) {
                                swObj.insert(QStringLiteral("path"), nextSw);
                                state.values.insert(swKey, swObj);
                                slotChanged = true;
                            }
                        }
                        if (slotChanged) document.setTextureSlot(setName, slotIt.key(), state);
                    }
                }
            } else if (op == 3) {
                document.setSetting(sectionEdit->text().trimmed(), keyEdit->text().trimmed(), settingValue);
            }

            const bool wouldChange = document.toJson() != before;
            if (!wouldChange && op != 4) continue;
            ++changed;
            if (apply) {
                const bool saved = isSrc
                    ? TexturePacker::saveSourceFile(file, document, srcTarget, &error)
                    : document.save(file, &error);
                if (!saved) {
                    report->appendPlainText(tr("[FAIL] %1: save failed: %2").arg(QDir::toNativeSeparators(file), error));
                    ++failed; --changed;
                    continue;
                }
            }
            report->appendPlainText((apply ? tr("[UPDATED] %1") : tr("[WOULD UPDATE] %1")).arg(QDir::toNativeSeparators(file))
                + (notes.isEmpty() ? QString() : QStringLiteral("\n  ") + notes.join(QStringLiteral("\n  "))));
        }

        progress->setValue(files.size());
        QApplication::restoreOverrideCursor();
        dryRunButton->setEnabled(true);
        applyButton->setEnabled(true);

        report->appendPlainText(tr("--- %1 file(s) scanned, %2 %3, %4 skipped, %5 failed ---")
            .arg(files.size()).arg(changed).arg(apply ? tr("processed") : tr("would process")).arg(skippedCount).arg(failed));
        if (apply && !m_document.fileName().isEmpty() && files.contains(QDir::fromNativeSeparators(m_document.fileName())))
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
    QWidget* page = (m_legacyBgsmView && m_legacyBgsmView->isVisible()) ? m_legacyBgsmView : m_pages->currentWidget();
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

    m_pages->setUpdatesEnabled(false);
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
    const bool hasFoliageAnim = m_document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryFoliageAnim")).enabled;
    if (all || hasFoliageAnim) registerPage(QStringLiteral("Vegetation"), [this] { return createVegetationPage(); });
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

    const QString profPath = qEnvironmentVariable("PBRM_STARTUP_PROFILE");
    QElapsedTimer rwTimer;
    if (!profPath.isEmpty()) rwTimer.start();
    auto logRw = [&](const char* step) {
        if (profPath.isEmpty()) return;
        QFile f(profPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(QStringLiteral("  rebuildWorkspace.%1 = +%2 ms\n").arg(QLatin1String(step)).arg(rwTimer.elapsed()).toUtf8());
    };
    rebuildNavigation();
    logRw("rebuildNavigation");
    const QString fallback = landscape ? QStringLiteral("Landscape") : QStringLiteral("Overview");
    showPage(m_pageFactories.contains(preferredPage) ? preferredPage : fallback);
    logRw("showPage");
    for (auto it = tabIndices.cbegin(); it != tabIndices.cend(); ++it) {
        if (auto* tabs = qobject_cast<QTabWidget*>(m_pageByName.value(it.key(), nullptr))) {
            if (tabs->count() > 0)
                tabs->setCurrentIndex(std::clamp(it.value(), 0, tabs->count() - 1));
        }
    }
    filterCurrentPage(m_search->text());
    logRw("filterCurrentPage");
    m_pages->setUpdatesEnabled(true);
    m_preview->setMaterial(m_document);
    logRw("previewSetMaterial");
    QTimer::singleShot(200, this, &MainWindow::updateTextureWatcher);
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

    QStringList dirs;
    constexpr int kMaxWatchedDirs = 512;
    for (const QString& root : m_browserRoots) {
        if (root.isEmpty() || !QDir(root).exists() || dirs.size() >= kMaxWatchedDirs) continue;
        dirs.append(QDir::cleanPath(root));
        QDirIterator it(root, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
                        QDirIterator::Subdirectories);
        while (it.hasNext() && dirs.size() < kMaxWatchedDirs)
            dirs.append(QDir::cleanPath(it.next()));
    }
    if (!dirs.isEmpty()) m_browserWatcher->addPaths(dirs);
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

    QStringList validRoots;
    for (const QString& r : m_browserRoots) {
        if (!r.isEmpty() && QDir(r).exists() && !validRoots.contains(r, Qt::CaseInsensitive))
            validRoots.append(r);
    }
    if (validRoots.isEmpty()) {
        m_materialBrowser->clear();
        if (m_browserRootLabel) {
            m_browserRootLabel->setText(tr("No workspace folder selected"));
            m_browserRootLabel->setToolTip(QString());
        }
        updateBrowserWatcher();
        return;
    }
    m_browserRoot = validRoots.first();
    if (m_browserRootLabel) {
        if (validRoots.size() == 1) {
            const QString native = QDir::toNativeSeparators(validRoots.first());
            m_browserRootLabel->setText(native);
            m_browserRootLabel->setToolTip(native);
        } else {
            QStringList nativeList;
            for (const QString& r : validRoots) nativeList.append(QDir::toNativeSeparators(r));
            m_browserRootLabel->setText(tr("%1 workspace folders").arg(validRoots.size()));
            m_browserRootLabel->setToolTip(nativeList.join(QLatin1Char('\n')));
        }
    }
    const QString filter = m_browserFilter ? m_browserFilter->text().trimmed() : QString();
    QStringList nameFilters;
    if (m_filterPbrmSrc) nameFilters << QStringLiteral("*.pbrmsrc");
    if (m_filterPbrm) nameFilters << QStringLiteral("*.pbrm");
    if (m_filterBgsmSrc) nameFilters << QStringLiteral("*.bgsmsrc") << QStringLiteral("*.bgemsrc");
    if (m_filterBgsm) nameFilters << QStringLiteral("*.bgsm") << QStringLiteral("*.bgem");
    if (m_filterNif) nameFilters << QStringLiteral("*.nif");

    // Walk workspace folders off the GUI thread so startup and refreshes never stall the UI.
    const int gen = ++m_browserScanGen;
    QPointer<MainWindow> self(this);
    QThreadPool::globalInstance()->start([self, gen, validRoots, nameFilters, filter,
                                          expandedPaths, selectedPaths, currentPath, scrollVal, hadItems]() {
        QVector<QPair<QString, QStringList>> perRootFiles;
        perRootFiles.reserve(validRoots.size());
        QStringList watchDirs;
        constexpr int kMaxWatchedDirs = 200;
        for (const QString& rootPath : validRoots) {
            const QDir rootDir(rootPath);
            QStringList files;
            if (!nameFilters.isEmpty()) {
                QDirIterator it(rootPath, nameFilters, QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
                while (it.hasNext()) {
                    const QString f = it.next();
                    if (!filter.isEmpty() && !QFileInfo(f).fileName().contains(filter, Qt::CaseInsensitive)
                        && !rootDir.relativeFilePath(f).contains(filter, Qt::CaseInsensitive))
                        continue;
                    files.append(f);
                }
                files.sort(Qt::CaseInsensitive);
            }
            perRootFiles.append({rootPath, std::move(files)});
            if (watchDirs.size() < kMaxWatchedDirs) {
                watchDirs.append(QDir::cleanPath(rootPath));
                QDirIterator dit(rootPath, QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable,
                                 QDirIterator::Subdirectories);
                while (dit.hasNext() && watchDirs.size() < kMaxWatchedDirs)
                    watchDirs.append(QDir::cleanPath(dit.next()));
            }
        }
        QMetaObject::invokeMethod(self, [self, gen, validRoots, filter, perRootFiles = std::move(perRootFiles),
                                         watchDirs = std::move(watchDirs),
                                         expandedPaths, selectedPaths, currentPath, scrollVal, hadItems]() {
            if (!self || self->m_browserScanGen != gen || !self->m_materialBrowser) return;
            self->m_materialBrowser->setUpdatesEnabled(false);
            self->m_materialBrowser->clear();
            const bool multiRoot = validRoots.size() > 1;
            QHash<QString, QTreeWidgetItem*> folderNodes;
            QTreeWidgetItem* restoredCurrent = nullptr;

            static const QIcon kBrowserIconPbrmSrc = makeFormatMatIcon(QColor(0xd2, 0x65, 0x6f));
            static const QIcon kBrowserIconPbrm    = makeFormatMatIcon(QColor(0xe2, 0xb4, 0x6a));
            static const QIcon kBrowserIconBgsmSrc = makeFormatMatIcon(QColor(0x5b, 0xc0, 0xbe));
            static const QIcon kBrowserIconBgsm    = makeFormatMatIcon(QColor(0x7d, 0x9e, 0xc4));
            static const QIcon kBrowserIconNif     = makeFormatMeshIcon();

            for (const auto& [rootPath, files] : perRootFiles) {
                const QDir rootDir(rootPath);
                QTreeWidgetItem* wsNode = nullptr;
                if (multiRoot) {
                    wsNode = new QTreeWidgetItem(self->m_materialBrowser);
                    const QString wsLabel = QFileInfo(rootPath).fileName().isEmpty()
                        ? QDir::toNativeSeparators(rootPath) : QFileInfo(rootPath).fileName();
                    wsNode->setText(0, wsLabel);
                    wsNode->setToolTip(0, QDir::toNativeSeparators(rootPath));
                    wsNode->setData(0, Qt::UserRole, rootPath);
                    wsNode->setData(0, Qt::UserRole + 1, true);
                    wsNode->setForeground(0, QColor(0xd8, 0xde, 0xe8));
                    QFont wf = wsNode->font(0);
                    wf.setBold(true);
                    wsNode->setFont(0, wf);
                    folderNodes.insert(rootPath, wsNode);
                }

                auto ensureFolderNode = [&](const QString& relDir) -> QTreeWidgetItem* {
                    if (relDir.isEmpty() || relDir == QLatin1String(".")) return wsNode;
                    const QString fullKey = rootPath + QLatin1Char('/') + relDir;
                    if (auto* existing = folderNodes.value(fullKey, nullptr)) return existing;
                    const QStringList parts = relDir.split(QLatin1Char('/'), Qt::SkipEmptyParts);
                    QString accum;
                    QTreeWidgetItem* parent = wsNode;
                    for (const QString& part : parts) {
                        accum = accum.isEmpty() ? part : (accum + QLatin1Char('/') + part);
                        const QString nodeKey = rootPath + QLatin1Char('/') + accum;
                        if (auto* found = folderNodes.value(nodeKey, nullptr)) {
                            parent = found;
                            continue;
                        }
                        auto* node = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(self->m_materialBrowser);
                        node->setText(0, part);
                        node->setData(0, Qt::UserRole, rootDir.filePath(accum));
                        node->setForeground(0, QColor(0xa6, 0xae, 0xbc));
                        folderNodes.insert(nodeKey, node);
                        parent = node;
                    }
                    return parent;
                };

                for (const QString& full : files) {
                    const QString rel = QDir::fromNativeSeparators(rootDir.relativeFilePath(full));
                    const QString relDir = QFileInfo(rel).path();
                    QTreeWidgetItem* parent = ensureFolderNode(relDir);
                    auto* leaf = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(self->m_materialBrowser);
                    const QString name = QFileInfo(full).fileName();
                    leaf->setText(0, name);
                    leaf->setToolTip(0, QDir::toNativeSeparators(full));
                    leaf->setData(0, Qt::UserRole, full);
                    QColor col(0xe6, 0xe9, 0xef);
                    QIcon icon = kBrowserIconPbrmSrc;
                    if (name.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive)) {
                        col = QColor(0xe2, 0xb4, 0x6a);
                        icon = kBrowserIconPbrm;
                    } else if (name.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive) || name.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)) {
                        col = QColor(0x6e, 0xc8, 0xc4);
                        icon = kBrowserIconBgsmSrc;
                    } else if (name.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive) || name.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)) {
                        col = QColor(0x8e, 0xb2, 0xdb);
                        icon = kBrowserIconBgsm;
                    } else if (name.endsWith(QStringLiteral(".nif"), Qt::CaseInsensitive)) {
                        col = QColor(0xe6, 0x91, 0x45);
                        icon = kBrowserIconNif;
                    }
                    leaf->setIcon(0, icon);
                    leaf->setForeground(0, col);
                    if (selectedPaths.contains(full)) leaf->setSelected(true);
                    if (full == currentPath) restoredCurrent = leaf;
                }
            }

            if (!filter.isEmpty()) {
                self->m_materialBrowser->expandAll();
            } else if (hadItems) {
                for (auto itNode = folderNodes.cbegin(); itNode != folderNodes.cend(); ++itNode) {
                    const QString p = itNode.value()->data(0, Qt::UserRole).toString();
                    if (expandedPaths.contains(p)) itNode.value()->setExpanded(true);
                    if (selectedPaths.contains(p)) itNode.value()->setSelected(true);
                    if (p == currentPath) restoredCurrent = itNode.value();
                }
            } else if (self->m_materialBrowser->topLevelItemCount() <= 8) {
                for (int i = 0; i < self->m_materialBrowser->topLevelItemCount(); ++i)
                    self->m_materialBrowser->topLevelItem(i)->setExpanded(true);
            }

            if (restoredCurrent)
                self->m_materialBrowser->setCurrentItem(restoredCurrent, 0, QItemSelectionModel::NoUpdate);

            // Append configured BA2 archives lazily at the bottom of the Workspace tree (0 ms startup cost).
            const QStringList ba2Archives = QSettings().value(QStringLiteral("TextureSources/archives")).toStringList();
            for (const QString& rawBa2 : ba2Archives) {
                const QString cleanBa2 = QDir::cleanPath(QDir::fromNativeSeparators(rawBa2.trimmed()));
                if (cleanBa2.isEmpty() || !QFileInfo::exists(cleanBa2)) continue;
                auto* ba2Node = new QTreeWidgetItem(self->m_materialBrowser, {QFileInfo(cleanBa2).fileName()});
                ba2Node->setData(0, Qt::UserRole, QStringLiteral("ba2-root://") + cleanBa2);
                ba2Node->setData(0, Qt::UserRole + 2, false);
                ba2Node->setToolTip(0, tr("BA2 Archive (expand to browse materials):\n%1").arg(QDir::toNativeSeparators(cleanBa2)));
                ba2Node->setForeground(0, QColor(0xa8, 0xb8, 0xd0));
                new QTreeWidgetItem(ba2Node, {tr("Loading…")});
            }

            if (hadItems && self->m_materialBrowser->verticalScrollBar())
                self->m_materialBrowser->verticalScrollBar()->setValue(scrollVal);
            self->m_materialBrowser->setUpdatesEnabled(true);

            if (self->m_browserWatcher) {
                const QStringList existing = self->m_browserWatcher->directories();
                if (!existing.isEmpty()) self->m_browserWatcher->removePaths(existing);
                if (!watchDirs.isEmpty()) self->m_browserWatcher->addPaths(watchDirs);
            }
        }, Qt::QueuedConnection);
    });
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
        // Compute validation severity off the GUI thread so startup never stalls scanning BA2 archives.
        const Pbr::MaterialDocument docSnap = m_document;
        const QString texRootSnap = m_textureRoot;
        QPointer<MainWindow> self(this);
        QThreadPool::globalInstance()->start([self, docSnap, texRootSnap]() {
            int severity = (TextureImage::searchRoots(texRootSnap).isEmpty() && TextureImage::archivePaths().isEmpty()) ? 1 : 0;
            for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
                const QJsonObject slotsObj = docSnap.textureSet(set);
                for (auto it = slotsObj.constBegin(); it != slotsObj.constEnd(); ++it) {
                    const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
                    if (state.enabled && !state.path.trimmed().isEmpty() && TextureImage::resolvePath(state.path, texRootSnap).isEmpty())
                        severity = 2;
                }
            }
            if (severity <= 0) return;
            QMetaObject::invokeMethod(self, [self, severity]() {
                if (!self || !self->m_navigation) return;
                for (int i = 0; i < self->m_navigation->count(); ++i) {
                    QListWidgetItem* it = self->m_navigation->item(i);
                    if (it && it->data(Qt::UserRole + 2).toString() == QLatin1String("Overview")) {
                        it->setText(QStringLiteral("Overview   ●"));
                        it->setForeground(severity > 1 ? QColor(255, 132, 132) : QColor(255, 181, 74));
                        it->setToolTip(severity > 1 ? tr("Open Overview - validation has blocking errors.") : tr("Open Overview - validation has warnings."));
                        break;
                    }
                }
            }, Qt::QueuedConnection);
        });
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
    QWidget* page = (m_legacyBgsmView && m_legacyBgsmView->isVisible()) ? m_legacyBgsmView : m_pages->currentWidget();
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
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && !m_tabs[m_activeTab].isLegacyBgsm) {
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
        if (m_tabs[i].isLegacyBgsm) {
            const QString lp = m_tabs[i].legacyPath;
            const bool isUntitled = lp.startsWith(QStringLiteral("untitled:"));
            const bool fromBa2 = lp.startsWith(QStringLiteral("ba2://"));
            const QString dp = isUntitled
                ? (lp == QLatin1String("untitled:bgem") ? QStringLiteral("Untitled.bgemsrc") : QStringLiteral("Untitled.bgsmsrc"))
                : (fromBa2 ? lp.section(QLatin1Char('|'), 1) : lp);
            m_documentTabs->setTabText(i, QFileInfo(dp).fileName());
            m_documentTabs->setTabToolTip(i, isUntitled
                ? tr("Unsaved legacy material source")
                : (fromBa2
                    ? tr("Fallout 4 archive material: %1 (%2)").arg(dp, QDir::toNativeSeparators(lp.mid(6).section(QLatin1Char('|'), 0, 0)))
                    : QDir::toNativeSeparators(lp)));
        } else {
            const Pbr::MaterialDocument& doc = (i == m_activeTab) ? m_document : m_tabs[i].document;
            const QString base = doc.fileName().isEmpty() ? tr("Untitled") : QFileInfo(doc.fileName()).fileName();
            m_documentTabs->setTabText(i, doc.modified() ? (base + QStringLiteral(" *")) : base);
            m_documentTabs->setTabToolTip(i, doc.fileName().isEmpty() ? tr("Untitled OpenPBR material") : QDir::toNativeSeparators(doc.fileName()));
        }
        if (!m_documentTabs->tabButton(i, QTabBar::RightSide)) {
            auto* holder = new QWidget(m_documentTabs);
            auto* holderLayout = new QHBoxLayout(holder);
            holderLayout->setContentsMargins(4, 0, 6, 0);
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
            closeBtn->setFixedSize(18, 18);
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
        if (m_tabs[i].isLegacyBgsm) continue;
        const QString p = (i == m_activeTab) ? m_document.fileName() : m_tabs[i].document.fileName();
        if (!p.isEmpty()) paths.append(p);
    }
    QSettings settings;
    settings.setValue(QStringLiteral("openTabs"), paths);
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && !m_tabs[m_activeTab].isLegacyBgsm)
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

void MainWindow::stashActiveTabPages()
{
    if (m_activeTab < 0 || m_activeTab >= m_tabs.size() || m_tabs[m_activeTab].isLegacyBgsm) return;
    if (m_pageByName.isEmpty() && m_pageFactories.isEmpty()) return;
    m_tabs[m_activeTab].cachedPageByName = std::move(m_pageByName);
    m_tabs[m_activeTab].cachedPageFactories = std::move(m_pageFactories);
    m_pageByName.clear();
    m_pageFactories.clear();
    if (m_pages) {
        while (m_pages->count() > 0) {
            QWidget* w = m_pages->widget(0);
            m_pages->removeWidget(w);
            w->hide();
        }
    }
}

void MainWindow::disposeTabPages(OpenTab& tab)
{
    for (auto it = tab.cachedPageByName.cbegin(); it != tab.cachedPageByName.cend(); ++it) {
        if (QWidget* w = it.value()) w->deleteLater();
    }
    tab.cachedPageByName.clear();
    tab.cachedPageFactories.clear();
}

bool MainWindow::restoreCachedTabPages()
{
    if (m_activeTab < 0 || m_activeTab >= m_tabs.size() || m_tabs[m_activeTab].isLegacyBgsm) return false;
    auto& tab = m_tabs[m_activeTab];
    if (tab.cachedPageByName.isEmpty()) return false;

    m_pages->setUpdatesEnabled(false);
    while (m_pages->count() > 0) {
        QWidget* w = m_pages->widget(0);
        m_pages->removeWidget(w);
        w->deleteLater();
    }
    m_pageByName = std::move(tab.cachedPageByName);
    m_pageFactories = std::move(tab.cachedPageFactories);
    tab.cachedPageByName.clear();
    tab.cachedPageFactories.clear();
    m_searchIndexDirty = true;

    for (auto it = m_pageByName.cbegin(); it != m_pageByName.cend(); ++it) {
        if (QWidget* w = it.value()) m_pages->addWidget(w);
    }

    const bool readOnly = isCompiledReadOnly();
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
    if (m_compileDropButton) m_compileDropButton->setVisible(!readOnly);

    rebuildNavigation();
    const bool landscape = m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface;
    const QString fallback = landscape ? QStringLiteral("Landscape") : QStringLiteral("Primary UV Textures");
    const QString want = (m_pageByName.contains(tab.currentPage) || m_pageFactories.contains(tab.currentPage))
        ? tab.currentPage : fallback;
    showPage(want);
    filterCurrentPage(m_search->text());
    m_pages->setUpdatesEnabled(true);
    m_preview->setMaterial(m_document);
    QTimer::singleShot(200, this, &MainWindow::updateTextureWatcher);
    return true;
}

void MainWindow::switchToTab(int index)
{
    if (index < 0 || index >= m_tabs.size() || index == m_activeTab) return;
    syncActiveTabToList();
    stashActiveTabPages();
    m_activeTab = index;
    if (m_tabs[m_activeTab].isLegacyBgsm) {
        showLegacyBgsmView(m_tabs[m_activeTab].legacyPath);
        updateWindowTitle();
        saveOpenTabsSession();
        return;
    }
    hideLegacyBgsmView();
    m_document = m_tabs[m_activeTab].document;
    if (const QString inferred = inferTextureRootForMaterial(m_document.fileName());
        !inferred.isEmpty() && inferred.compare(m_textureRoot, Qt::CaseInsensitive) != 0) {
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
    if (!restoreCachedTabPages())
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
        disposeTabPages(m_tabs[0]);
        hideLegacyBgsmView();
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
    if (index != m_activeTab) {
        disposeTabPages(m_tabs[index]);
    }
    m_tabs.removeAt(index);
    if (index < m_activeTab) {
        --m_activeTab;
        refreshTabBar();
        saveOpenTabsSession();
        return;
    }
    m_activeTab = std::min(m_activeTab, int(m_tabs.size()) - 1);
    if (m_tabs[m_activeTab].isLegacyBgsm) {
        showLegacyBgsmView(m_tabs[m_activeTab].legacyPath);
        updateWindowTitle();
        saveOpenTabsSession();
        return;
    }
    hideLegacyBgsmView();
    m_document = m_tabs[m_activeTab].document;
    const bool wasModified = m_document.modified();
    {
        const QSignalBlocker blk(m_undoStack);
        m_undoStack->clear();
        m_undoStack->setClean();
    }
    m_document.setModified(wasModified);
    if (!restoreCachedTabPages())
        rebuildWorkspace(m_tabs[m_activeTab].currentPage);
    m_preview->showFullMaterial();
    updateWindowTitle();
    saveOpenTabsSession();
}

void MainWindow::newDocument()
{
    syncActiveTabToList();
    stashActiveTabPages();
    hideLegacyBgsmView();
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
    if (fileName.endsWith(QStringLiteral(".bgsm"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral(".bgem"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
        || fileName.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)) {
        return openLegacyBgsmTab(fileName);
    }
    const int existing = findOpenTab(fileName);
    if (existing >= 0) {
        switchToTab(existing);
        return true;
    }
    hideLegacyBgsmView();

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
        stashActiveTabPages();
        m_tabs.push_back(OpenTab{loaded, QStringLiteral("Primary UV Textures")});
        m_activeTab = int(m_tabs.size()) - 1;
        m_document = loaded;
    }

    updateRecentDirectory(fileName);
    addRecentFile(fileName);
    if (const QString inferred = inferTextureRootForMaterial(fileName);
        !inferred.isEmpty() && inferred.compare(m_textureRoot, Qt::CaseInsensitive) != 0) {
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
    rebuildWorkspace(QStringLiteral("Primary UV Textures"));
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
    if (m_tabs[index].isLegacyBgsm) return true;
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

void MainWindow::updateWindowTitle()
{
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm) {
        const QString lp = m_tabs[m_activeTab].legacyPath;
        const bool isUntitled = lp.startsWith(QStringLiteral("untitled:"));
        const QString dp = isUntitled
            ? (lp == QLatin1String("untitled:bgem") ? QStringLiteral("Untitled.bgemsrc") : QStringLiteral("Untitled.bgsmsrc"))
            : (lp.startsWith(QStringLiteral("ba2://")) ? lp.section(QLatin1Char('|'), 1) : lp);
        const QString title = tr("%1 - PBRM Editor").arg(QFileInfo(dp).fileName());
        setWindowTitle(title);
        if (m_titleLabel) m_titleLabel->setText(title);
        refreshTabBar();
        return;
    }
    const QString name = m_document.fileName().isEmpty() ? tr("Untitled") : QFileInfo(m_document.fileName()).fileName();
    const QString title = tr("%1%2 - PBRM Editor").arg(name, m_document.modified() ? QStringLiteral(" *") : QString());
    setWindowTitle(title);
    if (m_titleLabel) m_titleLabel->setText(title);
    refreshTabBar();
}

void MainWindow::hideLegacyBgsmView()
{
    m_activeLegacyMat.reset();
    m_activeLegacyPath.clear();
    m_activeLegacyTexRoot.clear();
    if (m_search && m_pbrSearchHost && m_pbrSearchHost->layout() && m_search->parentWidget() != m_pbrSearchHost) {
        m_search->setParent(m_pbrSearchHost);
        m_pbrSearchHost->layout()->addWidget(m_search);
        m_search->show();
    }
    if (m_legacyBgsmView) m_legacyBgsmView->hide();
    if (m_pbrTabbedHost) m_pbrTabbedHost->show();
    if (m_compileButton) {
        m_compileButton->setEnabled(true);
        const bool ro = isCompiledReadOnly();
        m_compileButton->setObjectName(ro ? QStringLiteral("DecompileButton") : QStringLiteral("CompileButton"));
        m_compileButton->style()->unpolish(m_compileButton);
        m_compileButton->style()->polish(m_compileButton);
        m_compileButton->setText(ro ? tr("Decompile…") : tr("Compile"));
    }
    if (m_compileDropButton) m_compileDropButton->setEnabled(!isCompiledReadOnly());
}

bool MainWindow::openLegacyBgsmTab(const QString& pathSpec)
{
    if (pathSpec.trimmed().isEmpty()) return false;
    if (!pathSpec.startsWith(QStringLiteral("untitled:"))) {
        for (int i = 0; i < m_tabs.size(); ++i) {
            if (m_tabs[i].isLegacyBgsm && m_tabs[i].legacyPath.compare(pathSpec, Qt::CaseInsensitive) == 0) {
                switchToTab(i);
                return true;
            }
        }
    }
    syncActiveTabToList();
    stashActiveTabPages();
    OpenTab tab;
    tab.isLegacyBgsm = true;
    tab.legacyPath = pathSpec;
    m_tabs.append(tab);
    m_activeTab = m_tabs.size() - 1;
    showLegacyBgsmView(pathSpec);
    updateWindowTitle();
    saveOpenTabsSession();
    return true;
}

void MainWindow::showLegacyBgsmView(const QString& pathSpec)
{
    if (!m_legacyBgsmView) return;
    if (m_pbrTabbedHost) m_pbrTabbedHost->hide();
    if (m_compileButton) m_compileButton->setEnabled(false);
    if (m_compileDropButton) m_compileDropButton->setEnabled(false);
    m_legacyBgsmView->show();

    auto* outer = qobject_cast<QVBoxLayout*>(m_legacyBgsmView->layout());
    if (!outer) return;
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    if (m_search && m_pbrSearchHost && m_pbrSearchHost->layout() && m_search->parentWidget() != m_pbrSearchHost) {
        m_search->setParent(m_pbrSearchHost);
        m_pbrSearchHost->layout()->addWidget(m_search);
    }
    while (QLayoutItem* item = outer->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }

    auto readBgsmBytes = [](const QString& spec, QByteArray* out) -> bool {
        if (!out) return false;
        if (spec.startsWith(QStringLiteral("ba2://"))) {
            const QString body = spec.mid(6);
            const int sep = body.indexOf(QLatin1Char('|'));
            if (sep <= 0) return false;
            *out = TextureArchive::extract(body.left(sep), body.mid(sep + 1));
            return !out->isEmpty();
        }
        QFile f(spec);
        if (f.open(QIODevice::ReadOnly)) { *out = f.readAll(); return !out->isEmpty(); }
        return false;
    };

    const bool isUntitled = pathSpec.startsWith(QStringLiteral("untitled:"));
    const bool fromBa2 = pathSpec.startsWith(QStringLiteral("ba2://"));
    const QString displayPath = isUntitled
        ? (pathSpec == QLatin1String("untitled:bgem") ? QStringLiteral("Untitled.bgemsrc") : QStringLiteral("Untitled.bgsmsrc"))
        : (fromBa2 ? pathSpec.section(QLatin1Char('|'), 1) : pathSpec);
    const QString ba2File = fromBa2 ? pathSpec.mid(6).section(QLatin1Char('|'), 0, 0) : QString();
    QString texRoot = m_textureRoot;
    if (!fromBa2 && !isUntitled) {
        QDir dir = QFileInfo(pathSpec).absoluteDir();
        for (int up = 0; up < 6 && dir.exists(); ++up) {
            if (dir.dirName().compare(QLatin1String("Materials"), Qt::CaseInsensitive) == 0) {
                QDir parent = dir;
                if (parent.cdUp() && parent.exists(QStringLiteral("Textures"))) {
                    texRoot = QDir::cleanPath(parent.filePath(QStringLiteral("Textures")));
                    break;
                }
            }
            if (!dir.cdUp()) break;
        }
    }

    QByteArray raw;
    Bgsm::Material mat;
    QString parseErr;
    bool ok = false;
    if (isUntitled) {
        mat.kind = (pathSpec == QLatin1String("untitled:bgem")) ? Bgsm::Kind::Bgem : Bgsm::Kind::Bgsm;
        mat.version = 2;
        ok = true;
    } else {
        ok = readBgsmBytes(pathSpec, &raw) && Bgsm::read(raw, &mat, &parseErr);
    }
    if (ok && !mat.rootMaterialPath.isEmpty()) {
        Bgsm::resolveRootChain(&mat, [&](const QString& rel, QByteArray* out) -> bool {
            QString r = QDir::fromNativeSeparators(rel.trimmed());
            if (!r.startsWith(QStringLiteral("materials/"), Qt::CaseInsensitive))
                r.prepend(QStringLiteral("materials/"));
            if (fromBa2 && TextureArchive::contains(ba2File, r)) {
                *out = TextureArchive::extract(ba2File, r);
                return !out->isEmpty();
            }
            return false;
        });
    }

    // Shared mutable state for live viewport editing of this .bgsm / .bgem tab
    auto liveMat = std::make_shared<Bgsm::Material>(mat);
    m_activeLegacyMat = liveMat;
    m_activeLegacyPath = pathSpec;
    m_activeLegacyTexRoot = texRoot;
    const bool isSourceFormat = isUntitled
        || (!fromBa2 && (pathSpec.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                         || pathSpec.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive)));
    if (m_compileButton) {
        m_compileButton->setEnabled(ok);
        m_compileButton->setObjectName(isSourceFormat ? QStringLiteral("CompileButton") : QStringLiteral("DecompileButton"));
        m_compileButton->style()->unpolish(m_compileButton);
        m_compileButton->style()->polish(m_compileButton);
        m_compileButton->setText(isSourceFormat ? tr("Compile") : tr("Decompile…"));
        m_compileButton->setToolTip(isSourceFormat
            ? tr("Pack textures & compile binary FO4 %1 (Ctrl+B).")
                  .arg((mat.kind == Bgsm::Kind::Bgem) ? QStringLiteral(".bgem") : QStringLiteral(".bgsm"))
            : tr("Decompile & unpack textures to editable %1.")
                  .arg((mat.kind == Bgsm::Kind::Bgem) ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc")));
    }
    if (m_compileDropButton) {
        m_compileDropButton->setEnabled(ok && isSourceFormat);
    }
    auto pushLive = [this, pathSpec, liveMat]() {
        if (m_preview) m_preview->updateLiveLegacyMaterial(pathSpec, *liveMat);
    };

    // Native NavBarStrip + PagesTabPane matching the .pbrmsrc editor
    auto* navStrip = new QFrame(m_legacyBgsmView);
    navStrip->setObjectName(QStringLiteral("NavBarStrip"));
    auto* navLay = new QHBoxLayout(navStrip);
    navLay->setContentsMargins(0, 0, 0, 0);
    navLay->setSpacing(0);

    auto* tabPane = new QFrame(m_legacyBgsmView);
    tabPane->setObjectName(QStringLiteral("PagesTabPane"));
    auto* paneLay = new QVBoxLayout(tabPane);
    paneLay->setContentsMargins(4, 4, 4, 4);
    paneLay->setSpacing(6);
    if (m_search) {
        auto* legSearchHost = new QWidget(tabPane);
        auto* legSearchLay = new QHBoxLayout(legSearchHost);
        legSearchLay->setContentsMargins(5, 5, 5, 0);
        legSearchLay->setSpacing(0);
        m_search->setParent(legSearchHost);
        legSearchLay->addWidget(m_search, 1);
        m_search->show();
        paneLay->addWidget(legSearchHost, 0);
    }

    if (!ok) {
        auto* errLbl = new QLabel(parseErr.isEmpty() ? tr("Could not read material file.") : parseErr, tabPane);
        errLbl->setWordWrap(true);
        paneLay->addWidget(errLbl);
        paneLay->addStretch(1);
        outer->addWidget(new TabbedPaneHost(navStrip, tabPane, m_legacyBgsmView), 1);
        return;
    }

    auto* stack = new QStackedWidget(tabPane);
    paneLay->addWidget(stack, 1);

    auto foldButtons = std::make_shared<QVector<QToolButton*>>();
    auto inactiveWidgets = std::make_shared<QVector<QWidget*>>();

    const QString sourceSummary = [&]() {
        if (isUntitled) return tr("Unsaved new %1 - click Save to write to disk").arg((mat.kind == Bgsm::Kind::Bgem) ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc"));
        QString s = fromBa2
            ? tr("%1 - %2").arg(displayPath, QFileInfo(ba2File).fileName())
            : QDir::toNativeSeparators(pathSpec);
        if (!mat.rootMaterialPath.isEmpty())
            s += tr(" - Root: %1").arg(mat.rootMaterialPath);
        if (!mat.compiledOutputPath.isEmpty())
            s += tr(" - Compiled: %1").arg(QFileInfo(mat.compiledOutputPath).fileName());
        return s;
    }();

    auto addHeaderBarsToPage = [&](QVBoxLayout* pageLay, QWidget* pageHost, const QString& pageHeading, bool showBulkControls) {
        auto* bulkCard = new QFrame(pageHost);
        bulkCard->setObjectName(QStringLiteral("Card"));
        bulkCard->setProperty("searchText", pageHeading + QLatin1Char(' ') + displayPath);
        auto* bulkRow = new QHBoxLayout(bulkCard);
        bulkRow->setContentsMargins(8, 5, 5, 5);
        bulkRow->setSpacing(6);
        auto* titleLbl = new QLabel(pageHeading, bulkCard);
        titleLbl->setObjectName(QStringLiteral("SectionTitle"));
        auto* kindBadge = new QLabel((mat.kind == Bgsm::Kind::Bgem) ? QStringLiteral("BGEM") : QStringLiteral("BGSM"), bulkCard);
        kindBadge->setStyleSheet(QStringLiteral("font-size:8pt;font-weight:600;padding:2px 5px;border-radius:3px;background:#263c58;color:#9fc6f0;"));
        auto* eraBadge = new QLabel(mat.isFallout76() ? tr("FO76 v%1").arg(mat.version) : tr("FO4 v%1").arg(mat.version), bulkCard);
        eraBadge->setObjectName(QStringLiteral("PathBadge"));
        bulkRow->addWidget(titleLbl);
        bulkRow->addWidget(kindBadge);
        bulkRow->addWidget(eraBadge);
        bulkRow->addStretch(1);
        const bool isSrcExt = !fromBa2
            && (pathSpec.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
                || pathSpec.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive));
        const QString srcExt = (liveMat->kind == Bgsm::Kind::Bgem) ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc");
        if (isSourceFormat) {
            auto* saveSrcBtn = new QPushButton(isSrcExt ? tr("Save") : tr("Save %1…").arg(srcExt), bulkCard);
            saveSrcBtn->setToolTip(isSrcExt
                ? tr("Save edits to %1").arg(QDir::toNativeSeparators(pathSpec))
                : tr("Save editable source copy as %1").arg(srcExt));
            connect(saveSrcBtn, &QPushButton::clicked, bulkCard, [this, isSrcExt, pathSpec, displayPath, srcExt, liveMat] {
                QString outPath = isSrcExt ? pathSpec : QString();
                if (outPath.isEmpty()) {
                    const QString startDir = !m_browserRoot.isEmpty() ? m_browserRoot : m_recentDirectory;
                    const QString defName = QFileInfo(displayPath).completeBaseName() + srcExt;
                    outPath = QFileDialog::getSaveFileName(this, tr("Save Legacy Material Source"),
                        QDir(startDir).filePath(defName),
                        (liveMat->kind == Bgsm::Kind::Bgem)
                            ? tr("BGEM Source (*.bgemsrc);;All Files (*.*)")
                            : tr("BGSM Source (*.bgsmsrc);;All Files (*.*)"));
                    if (outPath.isEmpty()) return;
                }
                QFile f(outPath);
                if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    QMessageBox::warning(this, tr("Save failed"), tr("Could not write %1").arg(QDir::toNativeSeparators(outPath)));
                    return;
                }
                f.write(Bgsm::writeJson(*liveMat));
                f.close();
                if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm) {
                    m_tabs[m_activeTab].legacyPath = QDir::cleanPath(outPath);
                    updateWindowTitle();
                }
                statusBar()->showMessage(tr("Saved %1").arg(QFileInfo(outPath).fileName()), 2500);
                rebuildMaterialBrowser();
                if (m_preview) m_preview->reloadSubmeshMaterials();
            });
            bulkRow->addWidget(saveSrcBtn);
            auto* toPbrBtn = new QPushButton(tr("Convert to PBR…"), bulkCard);
            toPbrBtn->setObjectName(QStringLiteral("DecompileButton"));
            toPbrBtn->setToolTip(tr("Create a .pbrmsrc linked two-way with this %1 and its input textures (GARDEN OpenPBR math).").arg(srcExt));
            connect(toPbrBtn, &QPushButton::clicked, this, &MainWindow::convertLegacySourceToPbr);
            bulkRow->addWidget(toPbrBtn);
            if (!mat.linkedPbrSourcePath.isEmpty() && QFileInfo::exists(mat.linkedPbrSourcePath)) {
                const QString linkedPbr = mat.linkedPbrSourcePath;
                auto* openPbrBtn = new QPushButton(tr("Open Linked PBR"), bulkCard);
                openPbrBtn->setToolTip(tr("Open linked PBR material:\n%1").arg(QDir::toNativeSeparators(linkedPbr)));
                connect(openPbrBtn, &QPushButton::clicked, this, [this, linkedPbr] { openFile(linkedPbr); });
                bulkRow->addWidget(openPbrBtn);
            }
        } else {
            auto* decompBtn = new QPushButton(tr("Decompile to %1…").arg(srcExt), bulkCard);
            decompBtn->setObjectName(QStringLiteral("DecompileButton"));
            decompBtn->setToolTip(tr("Unpack DDS maps to lossless PNGs and create an editable %1 source file.").arg(srcExt));
            connect(decompBtn, &QPushButton::clicked, this, &MainWindow::decompileLegacyMaterial);
            bulkRow->addWidget(decompBtn);
        }
        if (showBulkControls) {
            auto* enabledOnlyCb = new QCheckBox(tr("Enabled only"), bulkCard);
            enabledOnlyCb->setToolTip(tr("Hide unused texture slots without clearing their settings."));
            auto* bulkMenuBtn = new QToolButton(bulkCard);
            bulkMenuBtn->setObjectName(QStringLiteral("CardMenuButton"));
            bulkMenuBtn->setFixedSize(26, 26);
            bulkMenuBtn->setText(QStringLiteral("…"));
            bulkMenuBtn->setToolTip(tr("Expand or collapse all texture cards"));
            auto* bulkMenu = new QMenu(bulkMenuBtn);
            QAction* actExpandAll = bulkMenu->addAction(tr("Expand All"));
            QAction* actCollapseAll = bulkMenu->addAction(tr("Collapse All"));
            connect(bulkMenuBtn, &QToolButton::clicked, bulkMenuBtn, [bulkMenuBtn, bulkMenu] {
                bulkMenu->exec(bulkMenuBtn->mapToGlobal(QPoint(0, bulkMenuBtn->height())));
            });
            connect(enabledOnlyCb, &QCheckBox::toggled, bulkCard, [inactiveWidgets](bool hideUnused) {
                for (QWidget* w : *inactiveWidgets) if (w) w->setVisible(!hideUnused);
            });
            connect(actExpandAll, &QAction::triggered, bulkCard, [foldButtons] {
                for (QToolButton* b : *foldButtons) if (b && !b->isChecked()) b->setChecked(true);
            });
            connect(actCollapseAll, &QAction::triggered, bulkCard, [foldButtons] {
                for (QToolButton* b : *foldButtons) if (b && b->isChecked()) b->setChecked(false);
            });
            bulkRow->addWidget(enabledOnlyCb);
            bulkRow->addWidget(bulkMenuBtn);
        }
        pageLay->addWidget(bulkCard);

        auto* infoCard = new QFrame(pageHost);
        infoCard->setObjectName(QStringLiteral("Card"));
        infoCard->setProperty("searchText", sourceSummary);
        auto* infoLay = new QHBoxLayout(infoCard);
        infoLay->setContentsMargins(8, 4, 5, 4);
        infoLay->setSpacing(6);
        auto* subLbl = new QLabel(sourceSummary, infoCard);
        subLbl->setObjectName(QStringLiteral("Muted"));
        subLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        subLbl->setWordWrap(true);
        infoLay->addWidget(subLbl, 1);
        pageLay->addWidget(infoCard);
    };

    auto makePage = [&](const QString& tabTitle, QVBoxLayout*& outLay, QWidget*& outContent) {
        auto* scroll = new QScrollArea(stack);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        outContent = new QWidget(scroll);
        outLay = new QVBoxLayout(outContent);
        outLay->setContentsMargins(5, 5, 5, 9);
        outLay->setSpacing(6);
        scroll->setWidget(outContent);
        const int idx = stack->addWidget(scroll);
        auto* btn = new QToolButton(navStrip);
        btn->setObjectName(QStringLiteral("NavBarButton"));
        btn->setText(tabTitle);
        btn->setCheckable(true);
        btn->setAutoExclusive(true);
        connect(btn, &QToolButton::clicked, stack, [stack, idx] { stack->setCurrentIndex(idx); });
        navLay->addWidget(btn);
        return btn;
    };

    auto makeSectionHeader = [](QVBoxLayout* lay, QWidget* parent, const QString& text) -> QLabel* {
        auto* lbl = new QLabel(text, parent);
        lbl->setObjectName(QStringLiteral("GroupTitle"));
        lay->addWidget(lbl);
        return lbl;
    };

    auto makeCard = [](QVBoxLayout* lay, QWidget* parent, const QString& title, const QString& subtitle = QString(), const QString& searchKeys = QString()) -> QVBoxLayout* {
        auto* card = new QFrame(parent);
        card->setObjectName(QStringLiteral("Card"));
        card->setProperty("hoverable", true);
        card->setProperty("searchText", title + QLatin1Char(' ') + subtitle + QLatin1Char(' ') + searchKeys);
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(8, 6, 8, 6);
        cl->setSpacing(6);
        auto* t = new QLabel(title, card);
        t->setObjectName(QStringLiteral("SectionTitle"));
        cl->addWidget(t);
        if (!subtitle.isEmpty()) {
            auto* s = new QLabel(subtitle, card);
            s->setObjectName(QStringLiteral("Muted"));
            cl->addWidget(s);
        }
        auto* rows = new QVBoxLayout();
        rows->setContentsMargins(0, 2, 0, 0);
        rows->setSpacing(6);
        cl->addLayout(rows);
        lay->addWidget(card);
        return rows;
    };

    auto addRowWithLabel = [](QVBoxLayout* rows, QWidget* parent, const QString& label, QWidget* field) {
        auto* row = new QHBoxLayout();
        row->setContentsMargins(0, 0, 0, 0);
        row->setSpacing(6);
        auto* lbl = new QLabel(label, parent);
        lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
        row->addWidget(lbl);
        row->addWidget(field, 1);
        rows->addLayout(row);
    };

    auto installLocalReset = [](QWidget* target, const std::function<void()>& fn) {
        auto* act = new QAction(QObject::tr("Reset to Default\tCtrl+Backspace"), target);
        act->setShortcut(QKeySequence(Qt::CTRL | Qt::Key_Backspace));
        act->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        target->addAction(act);
        QObject::connect(act, &QAction::triggered, target, [fn] { fn(); });
        auto bindMenu = [act](QWidget* w) {
            if (!w) return;
            w->setContextMenuPolicy(Qt::CustomContextMenu);
            QObject::connect(w, &QWidget::customContextMenuRequested, w, [w, act](const QPoint& pos) {
                QMenu menu(w);
                menu.addAction(act);
                menu.exec(w->mapToGlobal(pos));
            });
        };
        bindMenu(target);
        for (QWidget* ch : target->findChildren<QWidget*>()) bindMenu(ch);
    };

    auto addReadOnlyField = [&](QVBoxLayout* rows, QWidget* parent, const QString& label, const QString& val) {
        auto* le = new QLineEdit(val, parent);
        le->setReadOnly(true);
        addRowWithLabel(rows, parent, label, le);
    };

    auto addDragNum = [&](QVBoxLayout* rows, QWidget* parent, const QString& label, double val,
                          double minV, double maxV, double stepV, int decimals,
                          std::function<void(double)> onChange) {
        auto* ed = new DragNumericEdit(parent);
        ed->setRange(minV, maxV);
        ed->setSingleStep(stepV);
        ed->setDragSensitivity(stepV);
        ed->setDecimals(decimals);
        ed->setValue(val);
        connect(ed, QOverload<double>::of(&QDoubleSpinBox::valueChanged), parent, [onChange = std::move(onChange), pushLive](double v) {
            if (onChange) onChange(v);
            pushLive();
        });
        installLocalReset(ed, [ed, val] { ed->setValue(val); });
        addRowWithLabel(rows, parent, label, ed);
    };

    auto addColorPicker = [&](QVBoxLayout* rows, QWidget* parent, const QString& label, const QVector3D& rgb,
                              std::function<void(const QVector3D&)> onChange) {
        const QColor col = QColor::fromRgbF(
            std::clamp(rgb.x(), 0.0f, 1.0f),
            std::clamp(rgb.y(), 0.0f, 1.0f),
            std::clamp(rgb.z(), 0.0f, 1.0f));
        auto* ed = new ColorEdit(col, false, parent);
        connect(ed, &ColorEdit::colorChanged, parent, [onChange = std::move(onChange), pushLive](const QColor& c) {
            if (onChange) onChange(QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF())));
            pushLive();
        });
        installLocalReset(ed, [ed, col] { ed->setColor(col); });
        addRowWithLabel(rows, parent, label, ed);
    };

    auto addCombo = [&](QVBoxLayout* rows, QWidget* parent, const QString& label, const QStringList& items, int curIdx,
                        std::function<void(int)> onChange) {
        auto* cb = new QComboBox(parent);
        cb->addItems(items);
        cb->setCurrentIndex(std::clamp(curIdx, 0, int(items.size()) - 1));
        connect(cb, QOverload<int>::of(&QComboBox::currentIndexChanged), parent, [onChange = std::move(onChange), pushLive](int idx) {
            if (onChange) onChange(idx);
            pushLive();
        });
        addRowWithLabel(rows, parent, label, cb);
    };

    struct FlagSpec { QString label; bool value; std::function<void(bool)> onChange; };
    auto addFlagsGrid = [&](QVBoxLayout* lay, QWidget* parent, const QString& title, const QVector<FlagSpec>& flags) {
        auto* card = new QFrame(parent);
        card->setObjectName(QStringLiteral("Card"));
        card->setProperty("hoverable", true);
        QString keys = title;
        for (const auto& f : flags) keys += QLatin1Char(' ') + f.label;
        card->setProperty("searchText", keys);
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(8, 6, 8, 6);
        cl->setSpacing(6);
        auto* t = new QLabel(title, card);
        t->setObjectName(QStringLiteral("SectionTitle"));
        cl->addWidget(t);
        auto* grid = new QGridLayout();
        grid->setContentsMargins(0, 2, 0, 0);
        grid->setHorizontalSpacing(16);
        grid->setVerticalSpacing(4);
        for (int i = 0; i < flags.size(); ++i) {
            auto* cb = new QCheckBox(flags[i].label, card);
            cb->setChecked(flags[i].value);
            if (!flags[i].value) cb->setStyleSheet(QStringLiteral("color:#9aa0aa;"));
            auto onChg = flags[i].onChange;
            connect(cb, &QCheckBox::toggled, card, [cb, onChg = std::move(onChg), pushLive](bool on) {
                cb->setStyleSheet(on ? QString() : QStringLiteral("color:#9aa0aa;"));
                if (onChg) onChg(on);
                pushLive();
            });
            grid->addWidget(cb, i / 2, i % 2);
        }
        cl->addLayout(grid);
        lay->addWidget(card);
    };

    auto openTexViewer = [this, texRoot](const QString& title, const QString& path, bool isCubemap) {
        if (path.trimmed().isEmpty()) return;
        QImage img;
        if (isCubemap) {
            const QVector<QImage> faces = TextureImage::loadCubemapFaces(path, texRoot);
            if (!faces.isEmpty()) img = faces.front();
        } else {
            img = TextureImage::load(path, texRoot);
        }
        if (img.isNull()) return;
        QDialog dlg(this);
        dlg.setWindowTitle(tr("%1 - %2 (%3×%4)").arg(title, QFileInfo(path).fileName()).arg(img.width()).arg(img.height()));
        dlg.resize(560, 580);
        auto* vl = new QVBoxLayout(&dlg);
        auto* lbl = new QLabel(&dlg);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setPixmap(QPixmap::fromImage(img.scaled(512, 512, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
        vl->addWidget(lbl, 1);
        auto* info = new QLabel(QDir::toNativeSeparators(path), &dlg);
        info->setObjectName(QStringLiteral("Muted"));
        info->setTextInteractionFlags(Qt::TextSelectableByMouse);
        info->setWordWrap(true);
        vl->addWidget(info);
        dlg.exec();
    };

    // Texture input card matching OpenPbrInputCard: exact margins, VCenter controls, colored empty badge, 135px label column
    auto addTextureCard = [&](QVBoxLayout* lay, QWidget* parent, const QString& title, const QString& subtitle,
                              const QString& badgeText, const QColor& badgeColor,
                              QString* texMember, bool isCubemap, bool startExpanded,
                              const std::function<void(QVBoxLayout*, QWidget*)>& extraParams = {}) {
        const QString initialPath = texMember ? *texMember : QString();
        auto* card = new QFrame(parent);
        card->setObjectName(QStringLiteral("Card"));
        card->setProperty("hoverable", true);
        card->setProperty("searchText", title + QLatin1Char(' ') + subtitle + QLatin1Char(' ') + initialPath);
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(6, 4, 6, 4);
        cl->setSpacing(6);

        auto* topRow = new QHBoxLayout();
        topRow->setSpacing(6);
        auto* cb = new QToolButton(card);
        cb->setObjectName(QStringLiteral("InputToggle"));
        cb->setCheckable(true);
        cb->setChecked(!initialPath.isEmpty());
        cb->setFixedSize(26, 26);
        cb->setIcon(!initialPath.isEmpty() ? QIcon(QStringLiteral(":/check.xpm")) : QIcon());
        cb->setIconSize(QSize(14, 14));
        cb->setToolTip(tr("Enable or disable %1.").arg(title));
        topRow->addWidget(cb);

        auto* foldBtn = new QToolButton(card);
        foldBtn->setObjectName(QStringLiteral("DisclosureButton"));
        foldBtn->setCheckable(true);
        foldBtn->setChecked(startExpanded);
        foldBtn->setFixedSize(26, 26);
        foldBtn->setIcon(disclosureArrowIcon(startExpanded, 14, QColor(0xc8, 0xcd, 0xd4)));
        foldBtn->setIconSize(QSize(14, 14));
        foldBtn->setCursor(Qt::PointingHandCursor);
        foldButtons->append(foldBtn);
        topRow->addWidget(foldBtn);

        // Clickable 46x26 thumbnail preview button (exact OpenPbrInputCard dimensions + colored badge)
        auto* thumb = new QToolButton(card);
        thumb->setObjectName(QStringLiteral("InputPreviewButton"));
        thumb->setFixedSize(46, 26);
        thumb->setIconSize(QSize(44, 24));
        thumb->setCursor(Qt::PointingHandCursor);
        thumb->setToolTip(tr("Click to inspect texture"));
        topRow->addWidget(thumb);

        auto* titleCol = new QVBoxLayout();
        titleCol->setContentsMargins(2, 0, 0, 0);
        titleCol->setSpacing(0);
        auto* tLbl = new QLabel(title, card);
        tLbl->setObjectName(QStringLiteral("SectionTitle"));
        tLbl->setEnabled(!initialPath.isEmpty());
        auto* sLbl = new QLabel(subtitle, card);
        sLbl->setObjectName(QStringLiteral("Muted"));
        titleCol->addWidget(tLbl);
        titleCol->addWidget(sLbl);
        topRow->addLayout(titleCol, 1);

        auto* cardMenuBtn = new QToolButton(card);
        cardMenuBtn->setObjectName(QStringLiteral("CardMenuButton"));
        cardMenuBtn->setFixedSize(26, 26);
        cardMenuBtn->setText(QStringLiteral("…"));
        auto* cardMenu = new QMenu(cardMenuBtn);
        QAction* actInspect = cardMenu->addAction(tr("Inspect Texture…"));
        QAction* actCopyPath = cardMenu->addAction(tr("Copy Texture Path"));
        QAction* actReveal = cardMenu->addAction(tr("Show in Explorer"));
        connect(cardMenuBtn, &QToolButton::clicked, cardMenuBtn, [cardMenuBtn, cardMenu] {
            cardMenu->exec(cardMenuBtn->mapToGlobal(QPoint(0, cardMenuBtn->height())));
        });
        topRow->addWidget(cardMenuBtn, 0, Qt::AlignVCenter);
        cl->addLayout(topRow);

        auto* body = new QWidget(card);
        auto* bodyLay = new QVBoxLayout(body);
        bodyLay->setContentsMargins(64, 2, 0, 2);
        bodyLay->setSpacing(6);

        auto* pathRow = new QHBoxLayout();
        pathRow->setContentsMargins(0, 0, 0, 0);
        pathRow->setSpacing(6);
        auto* pathEdit = new QLineEdit(body);
        pathEdit->setPlaceholderText(QStringLiteral("<no texture>"));
        pathEdit->setText(initialPath);
        auto* browseBtn = new QPushButton(tr("Browse…"), body);
        auto* clearBtn = new QPushButton(tr("Clear"), body);
        pathRow->addWidget(pathEdit, 1);
        pathRow->addWidget(browseBtn);
        pathRow->addWidget(clearBtn);
        bodyLay->addLayout(pathRow);

        auto* metaLbl = new QLabel(body);
        metaLbl->setObjectName(QStringLiteral("Muted"));
        bodyLay->addWidget(metaLbl);

        auto savedPath = std::make_shared<QString>(initialPath);
        const QString badgeStyle = QStringLiteral(
            "QToolButton { background: %1; color: white; font-weight: 600; border: 1px solid rgba(255, 255, 255, 28); border-radius: 3px; padding: 0px; }"
            "QToolButton:hover { border: 1px solid #a8b2c2; }"
            "QToolButton:pressed { border: 1px solid #d0d8e4; }").arg(badgeColor.name());
        auto refreshThumbAndMeta = [thumb, metaLbl, tLbl, texRoot, isCubemap, badgeText, badgeStyle, actInspect, actCopyPath, actReveal](const QString& p) {
            actInspect->setEnabled(!p.trimmed().isEmpty());
            actCopyPath->setEnabled(!p.trimmed().isEmpty());
            actReveal->setEnabled(!p.trimmed().isEmpty() && QFileInfo::exists(p));
            tLbl->setEnabled(!p.trimmed().isEmpty());
            if (p.trimmed().isEmpty()) {
                thumb->setIcon(QIcon());
                thumb->setText(badgeText);
                thumb->setStyleSheet(badgeStyle);
                metaLbl->setText(QString());
                metaLbl->hide();
                return;
            }
            QImage img;
            if (isCubemap) {
                const QVector<QImage> faces = TextureImage::loadCubemapFaces(p, texRoot);
                if (!faces.isEmpty()) img = faces.front();
            } else {
                img = TextureImage::load(p, texRoot);
            }
            if (!img.isNull()) {
                thumb->setText(QString());
                thumb->setIcon(QIcon(QPixmap::fromImage(img.scaled(44, 24, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation))));
                thumb->setStyleSheet(badgeStyle);
                metaLbl->setStyleSheet(QString());
                metaLbl->setText(isCubemap
                    ? tr("%1×%2 × 6 faces - Cubemap DDS").arg(img.width()).arg(img.height())
                    : tr("%1×%2 - %3").arg(img.width()).arg(img.height()).arg(QFileInfo(p).suffix().toUpper()));
                metaLbl->show();
            } else {
                thumb->setIcon(QIcon());
                thumb->setText(QStringLiteral("!"));
                thumb->setStyleSheet(QStringLiteral(
                    "QToolButton { background:#3d1f24; color:#ff8484; border:1px solid #8a3a3e; border-radius:3px; font-weight:700; }"
                    "QToolButton:hover { border-color:#ff8484; }"));
                metaLbl->setStyleSheet(QStringLiteral("color:#ff8484;"));
                metaLbl->setText(tr("Missing texture (not found in Sources or Fallout 4 BA2s)"));
                metaLbl->show();
            }
        };
        refreshThumbAndMeta(initialPath);

        auto applyPath = [texMember, savedPath, pathEdit, cb, refreshThumbAndMeta, pushLive](const QString& newPath) {
            if (texMember) *texMember = newPath;
            if (!newPath.trimmed().isEmpty()) *savedPath = newPath;
            {
                QSignalBlocker b1(pathEdit), b2(cb);
                pathEdit->setText(newPath);
                const bool on = !newPath.trimmed().isEmpty();
                cb->setChecked(on);
                cb->setIcon(on ? QIcon(QStringLiteral(":/check.xpm")) : QIcon());
            }
            refreshThumbAndMeta(newPath);
            pushLive();
        };

        connect(thumb, &QToolButton::clicked, card, [openTexViewer, title, pathEdit, isCubemap] {
            openTexViewer(title, pathEdit->text().trimmed(), isCubemap);
        });
        connect(actInspect, &QAction::triggered, card, [openTexViewer, title, pathEdit, isCubemap] {
            openTexViewer(title, pathEdit->text().trimmed(), isCubemap);
        });
        connect(actCopyPath, &QAction::triggered, card, [pathEdit] {
            QApplication::clipboard()->setText(pathEdit->text().trimmed());
        });
        connect(actReveal, &QAction::triggered, card, [pathEdit] {
            const QString p = pathEdit->text().trimmed();
            if (QFileInfo::exists(p)) {
#ifdef Q_OS_WIN
                QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,") + QDir::toNativeSeparators(p)});
#endif
            }
        });
        connect(pathEdit, &QLineEdit::editingFinished, card, [pathEdit, applyPath] {
            applyPath(pathEdit->text().trimmed());
        });
        connect(browseBtn, &QPushButton::clicked, card, [this, title, texRoot, applyPath] {
            const QString chosen = QFileDialog::getOpenFileName(this, tr("Select %1 Texture").arg(title),
                texRoot.isEmpty() ? m_recentDirectory : texRoot,
                tr("Textures (*.dds *.png *.tga *.jpg *.jpeg *.tif *.tiff);;All Files (*.*)"));
            if (!chosen.isEmpty()) applyPath(QDir::cleanPath(chosen));
        });
        connect(clearBtn, &QPushButton::clicked, card, [applyPath] { applyPath(QString()); });
        connect(cb, &QToolButton::toggled, card, [savedPath, applyPath](bool on) {
            applyPath(on ? *savedPath : QString());
        });

        if (extraParams) {
            extraParams(bodyLay, body);
        }
        body->setVisible(startExpanded);
        connect(foldBtn, &QToolButton::toggled, body, [body, foldBtn](bool open) {
            body->setVisible(open);
            foldBtn->setIcon(disclosureArrowIcon(open, 14, QColor(0xc8, 0xcd, 0xd4)));
        });
        cl->addWidget(body);
        lay->addWidget(card);
        if (initialPath.isEmpty()) inactiveWidgets->append(card);
    };

    // ---- Tab 1: General ----
    QVBoxLayout* genLay = nullptr; QWidget* genContent = nullptr;
    QToolButton* genBtn = makePage(tr("General"), genLay, genContent);
    {
        addHeaderBarsToPage(genLay, genContent, QFileInfo(displayPath).fileName(), false);
        auto* uvForm = makeCard(genLay, genContent, tr("UV Transform"), tr("Texture tiling, scale, and offset"), tr("uScale vScale uOffset vOffset"));
        addDragNum(uvForm, genContent, tr("U Scale"), liveMat->uScale, -100.0, 100.0, 0.01, 4, [liveMat](double v) { liveMat->uScale = float(v); });
        addDragNum(uvForm, genContent, tr("V Scale"), liveMat->vScale, -100.0, 100.0, 0.01, 4, [liveMat](double v) { liveMat->vScale = float(v); });
        addDragNum(uvForm, genContent, tr("U Offset"), liveMat->uOffset, -100.0, 100.0, 0.01, 4, [liveMat](double v) { liveMat->uOffset = float(v); });
        addDragNum(uvForm, genContent, tr("V Offset"), liveMat->vOffset, -100.0, 100.0, 0.01, 4, [liveMat](double v) { liveMat->vOffset = float(v); });

        auto* alphaForm = makeCard(genLay, genContent, tr("Alpha & Blending"), tr("Transparency, alpha test, and depth behavior"), tr("alpha blend opacity threshold"));
        const int blendIdx = (liveMat->blendMode == Bgsm::AlphaBlendMode::Standard) ? 1
            : (liveMat->blendMode == Bgsm::AlphaBlendMode::Additive) ? 2
            : (liveMat->blendMode == Bgsm::AlphaBlendMode::Multiplicative) ? 3 : 0;
        addCombo(alphaForm, genContent, tr("Blend Mode"), {tr("None (Opaque)"), tr("Standard"), tr("Additive"), tr("Multiplicative")}, blendIdx,
            [liveMat](int idx) {
                liveMat->blendMode = (idx == 1) ? Bgsm::AlphaBlendMode::Standard
                    : (idx == 2) ? Bgsm::AlphaBlendMode::Additive
                    : (idx == 3) ? Bgsm::AlphaBlendMode::Multiplicative : Bgsm::AlphaBlendMode::None;
            });
        addDragNum(alphaForm, genContent, tr("Alpha"), liveMat->alpha, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->alpha = float(v); });
        addDragNum(alphaForm, genContent, tr("Alpha Test Ref"), liveMat->alphaTestRef, 0.0, 255.0, 1.0, 0, [liveMat](double v) { liveMat->alphaTestRef = quint8(std::clamp(int(std::lround(v)), 0, 255)); });
        addReadOnlyField(alphaForm, genContent, tr("Mask Writes"), QString::number(liveMat->maskWrites));

        addFlagsGrid(genLay, genContent, tr("Rendering Flags"), {
            {tr("Tile U"), liveMat->tileU, [liveMat](bool b) { liveMat->tileU = b; }},
            {tr("Tile V"), liveMat->tileV, [liveMat](bool b) { liveMat->tileV = b; }},
            {tr("Alpha Test"), liveMat->alphaTest, [liveMat](bool b) { liveMat->alphaTest = b; }},
            {tr("Two Sided"), liveMat->twoSided, [liveMat](bool b) { liveMat->twoSided = b; }},
            {tr("Z-Buffer Write"), liveMat->zBufferWrite, [liveMat](bool b) { liveMat->zBufferWrite = b; }},
            {tr("Z-Buffer Test"), liveMat->zBufferTest, [liveMat](bool b) { liveMat->zBufferTest = b; }},
            {tr("Environment Mapping"), liveMat->environmentMapping, [liveMat](bool b) { liveMat->environmentMapping = b; }},
            {tr("Screen Space Reflections"), liveMat->screenSpaceReflections, [liveMat](bool b) { liveMat->screenSpaceReflections = b; }},
            {tr("Wetness Control SSR"), liveMat->wetnessControlScreenSpaceReflections, [liveMat](bool b) { liveMat->wetnessControlScreenSpaceReflections = b; }},
            {tr("Decal"), liveMat->decal, [liveMat](bool b) { liveMat->decal = b; }},
            {tr("Decal No Fade"), liveMat->decalNoFade, [liveMat](bool b) { liveMat->decalNoFade = b; }},
            {tr("Non Occluder"), liveMat->nonOccluder, [liveMat](bool b) { liveMat->nonOccluder = b; }},
            {tr("Refraction"), liveMat->refraction, [liveMat](bool b) { liveMat->refraction = b; }},
            {tr("Refraction Falloff"), liveMat->refractionFalloff, [liveMat](bool b) { liveMat->refractionFalloff = b; }},
            {tr("Depth Bias"), liveMat->depthBias, [liveMat](bool b) { liveMat->depthBias = b; }},
            {tr("Grayscale to Palette"), liveMat->grayscaleToPaletteColor, [liveMat](bool b) { liveMat->grayscaleToPaletteColor = b; }},
        });
        auto* refForm = makeCard(genLay, genContent, tr("Refraction"), QString(), tr("refractionPower"));
        addDragNum(refForm, genContent, tr("Refraction Power"), liveMat->refractionPower, 0.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->refractionPower = float(v); });
        genLay->addStretch(1);
    }

    // ---- Tab 2: Material / Effect ----
    QVBoxLayout* matLay = nullptr; QWidget* matContent = nullptr;
    QToolButton* matBtn = makePage((liveMat->kind == Bgsm::Kind::Bgsm) ? tr("Material") : tr("Effect"), matLay, matContent);
    addHeaderBarsToPage(matLay, matContent, QFileInfo(displayPath).fileName(), true);
    if (liveMat->kind == Bgsm::Kind::Bgsm) {
        struct TexSpec { QString title, sub, badge; QColor badgeCol; QString* ptr; bool cube; std::function<void(QVBoxLayout*, QWidget*)> extra; };
        QVector<TexSpec> specs;
        specs.push_back({tr("Diffuse"), tr("sRGB albedo & opacity - sDiffuseTexture"), QStringLiteral("D"), QColor(74, 126, 179), &liveMat->diffuseTexture, false, {}});
        if (isSourceFormat) {
            specs.push_back({tr("Opacity (Source)"), tr("Unpacked alpha mask - packs into _d.dds A"), QStringLiteral("A"), QColor(120, 128, 140), &liveMat->opacitySource, false, {}});
        }
        specs.push_back({tr("Normal"), tr("Tangent-space normal map - sNormalTexture"), QStringLiteral("N"), QColor(110, 118, 198), &liveMat->normalTexture, false,
            [&](QVBoxLayout* f, QWidget* p) {
                addCombo(f, p, tr("Normal Space"), {tr("Tangent Space"), tr("Model Space")}, liveMat->modelSpaceNormals ? 1 : 0,
                    [liveMat](int idx) { liveMat->modelSpaceNormals = (idx == 1); });
            }});
        if (isSourceFormat) {
            specs.push_back({tr("Gloss (Source)"), tr("Unpacked gloss [0..1] - packs into _s.dds R"), QStringLiteral("GL"), QColor(110, 152, 124), &liveMat->smoothnessSource, false, {}});
            specs.push_back({tr("Specular (Source)"), tr("Unpacked specular [0..1] - packs into _s.dds G"), QStringLiteral("SP"), QColor(142, 146, 108), &liveMat->specularMaskSource, false, {}});
        }
        specs.push_back({tr("Smooth Spec"), tr("R = Gloss, G = Specular - sSmoothSpecTexture"), QStringLiteral("S"), QColor(126, 148, 112), &liveMat->smoothSpecTexture, false,
            [&](QVBoxLayout* f, QWidget* p) {
                addColorPicker(f, p, tr("Specular Color"), liveMat->specularColor, [liveMat](const QVector3D& c) { liveMat->specularColor = c; });
                addDragNum(f, p, tr("Specular Multiplier"), liveMat->specularMult, 0.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->specularMult = float(v); });
                addDragNum(f, p, tr("Smoothness"), liveMat->smoothness, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->smoothness = float(v); });
                addDragNum(f, p, tr("Fresnel Power"), liveMat->fresnelPower, 0.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->fresnelPower = float(v); });
            }});
        specs.push_back({tr("Environment"), tr("Reflection cubemap - sEnvmapTexture"), QStringLiteral("ENV"), QColor(92, 134, 166), &liveMat->envmapTexture, true,
            [&](QVBoxLayout* f, QWidget* p) {
                addDragNum(f, p, tr("Envmap Mask Scale"), liveMat->environmentMappingMaskScale, 0.0, 10.0, 0.05, 4, [liveMat](double v) { liveMat->environmentMappingMaskScale = float(v); });
            }});
        specs.push_back({tr("Glow"), tr("Emissive color map - sGlowTexture"), QStringLiteral("G"), QColor(176, 118, 72), &liveMat->glowTexture, false,
            [&](QVBoxLayout* f, QWidget* p) {
                addColorPicker(f, p, tr("Emittance Color"), liveMat->emittanceColor, [liveMat](const QVector3D& c) { liveMat->emittanceColor = c; });
                addDragNum(f, p, tr("Emittance Multiplier"), liveMat->emittanceMult, 0.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->emittanceMult = float(v); });
            }});
        specs.push_back({tr("Greyscale"), tr("Palette lookup texture - sGreyscaleTexture"), QStringLiteral("GS"), QColor(112, 118, 128), &liveMat->greyscaleTexture, false,
            [&](QVBoxLayout* f, QWidget* p) {
                addDragNum(f, p, tr("Grayscale Palette Scale"), liveMat->grayscaleToPaletteScale, 0.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->grayscaleToPaletteScale = float(v); });
            }});
        specs.push_back({tr("Inner Layer"), tr("Subsurface / inner layer - sInnerLayerTexture"), QStringLiteral("IL"), QColor(156, 98, 112), &liveMat->innerLayerTexture, false, {}});
        specs.push_back({tr("Wrinkles"), tr("Wrinkle normal map - sWrinklesTexture"), QStringLiteral("W"), QColor(122, 112, 172), &liveMat->wrinklesTexture, false, {}});
        specs.push_back({tr("Displacement"), tr("Tessellation height map - sDisplacementTexture"), QStringLiteral("H"), QColor(118, 134, 148), &liveMat->displacementTexture, false,
            [&](QVBoxLayout* f, QWidget* p) {
                addDragNum(f, p, tr("Displacement Bias"), liveMat->displacementTextureBias, -10.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->displacementTextureBias = float(v); });
                addDragNum(f, p, tr("Displacement Scale"), liveMat->displacementTextureScale, 0.0, 100.0, 0.1, 4, [liveMat](double v) { liveMat->displacementTextureScale = float(v); });
                addDragNum(f, p, tr("Tessellation PN Scale"), liveMat->tessellationPnScale, 0.0, 10.0, 0.05, 4, [liveMat](double v) { liveMat->tessellationPnScale = float(v); });
                addDragNum(f, p, tr("Tessellation Base Factor"), liveMat->tessellationBaseFactor, 0.0, 64.0, 0.1, 4, [liveMat](double v) { liveMat->tessellationBaseFactor = float(v); });
                addDragNum(f, p, tr("Tessellation Fade Distance"), liveMat->tessellationFadeDistance, 0.0, 10000.0, 1.0, 2, [liveMat](double v) { liveMat->tessellationFadeDistance = float(v); });
            }});

        makeSectionHeader(matLay, matContent, tr("ACTIVE TEXTURES"));
        int activeCount = 0;
        for (const auto& s : specs) {
            if (!s.ptr->isEmpty()) {
                addTextureCard(matLay, matContent, s.title, s.sub, s.badge, s.badgeCol, s.ptr, s.cube, true, s.extra);
                ++activeCount;
            }
        }
        if (activeCount == 0) {
            auto* noneLbl = new QLabel(tr("No texture maps referenced."), matContent);
            noneLbl->setObjectName(QStringLiteral("Muted"));
            matLay->addWidget(noneLbl);
        }

        bool anyInactive = false;
        for (const auto& s : specs) if (s.ptr->isEmpty()) { anyInactive = true; break; }
        if (anyInactive) {
            QLabel* inactHdr = makeSectionHeader(matLay, matContent, tr("INACTIVE TEXTURES"));
            inactiveWidgets->append(inactHdr);
            for (const auto& s : specs) {
                if (s.ptr->isEmpty())
                    addTextureCard(matLay, matContent, s.title, s.sub, s.badge, s.badgeCol, s.ptr, s.cube, false, s.extra);
            }
        }

        makeSectionHeader(matLay, matContent, tr("SHADING & SURFACE FLAGS"));
        addFlagsGrid(matLay, matContent, tr("Material Flags"), {
            {tr("Specular Enabled"), liveMat->specularEnabled, [liveMat](bool b) { liveMat->specularEnabled = b; }},
            {tr("Emit Enabled"), liveMat->emitEnabled, [liveMat](bool b) { liveMat->emitEnabled = b; }},
            {tr("Glowmap"), liveMat->glowmap, [liveMat](bool b) { liveMat->glowmap = b; }},
            {tr("External Emittance"), liveMat->externalEmittance, [liveMat](bool b) { liveMat->externalEmittance = b; }},
            {tr("Rim Lighting"), liveMat->rimLighting, [liveMat](bool b) { liveMat->rimLighting = b; }},
            {tr("Subsurface Lighting"), liveMat->subsurfaceLighting, [liveMat](bool b) { liveMat->subsurfaceLighting = b; }},
            {tr("Aniso Lighting"), liveMat->anisoLighting, [liveMat](bool b) { liveMat->anisoLighting = b; }},
            {tr("Back Lighting"), liveMat->backLighting, [liveMat](bool b) { liveMat->backLighting = b; }},
            {tr("Model Space Normals"), liveMat->modelSpaceNormals, [liveMat](bool b) { liveMat->modelSpaceNormals = b; }},
            {tr("Enable Editor Alpha Ref"), liveMat->enableEditorAlphaRef, [liveMat](bool b) { liveMat->enableEditorAlphaRef = b; }},
            {tr("Skew Specular Alpha"), liveMat->skewSpecularAlpha, [liveMat](bool b) { liveMat->skewSpecularAlpha = b; }},
            {tr("Receive Shadows"), liveMat->receiveShadows, [liveMat](bool b) { liveMat->receiveShadows = b; }},
            {tr("Cast Shadows"), liveMat->castShadows, [liveMat](bool b) { liveMat->castShadows = b; }},
            {tr("Dissolve Fade"), liveMat->dissolveFade, [liveMat](bool b) { liveMat->dissolveFade = b; }},
            {tr("Assume Shadowmask"), liveMat->assumeShadowmask, [liveMat](bool b) { liveMat->assumeShadowmask = b; }},
            {tr("Envmap Window"), liveMat->environmentMappingWindow, [liveMat](bool b) { liveMat->environmentMappingWindow = b; }},
            {tr("Envmap Eye"), liveMat->environmentMappingEye, [liveMat](bool b) { liveMat->environmentMappingEye = b; }},
            {tr("Hair"), liveMat->hair, [liveMat](bool b) { liveMat->hair = b; }},
            {tr("Tree"), liveMat->tree, [liveMat](bool b) { liveMat->tree = b; }},
            {tr("Facegen"), liveMat->facegen, [liveMat](bool b) { liveMat->facegen = b; }},
            {tr("Skin Tint"), liveMat->skinTint, [liveMat](bool b) { liveMat->skinTint = b; }},
            {tr("Tessellate"), liveMat->tessellate, [liveMat](bool b) { liveMat->tessellate = b; }},
            {tr("Hide Secret"), liveMat->hideSecret, [liveMat](bool b) { liveMat->hideSecret = b; }},
        });

        auto* lightForm = makeCard(matLay, matContent, tr("Lighting & Wetness"), tr("Rim, subsurface, and wetness overrides"), tr("rim backlight subsurface wetness root"));
        if (!liveMat->rootMaterialPath.isEmpty())
            addReadOnlyField(lightForm, matContent, tr("Root Material"), liveMat->rootMaterialPath);
        addDragNum(lightForm, matContent, tr("Rim Power"), liveMat->rimPower, 0.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->rimPower = float(v); });
        addDragNum(lightForm, matContent, tr("Backlight Power"), liveMat->backLightPower, 0.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->backLightPower = float(v); });
        addDragNum(lightForm, matContent, tr("Subsurface Rolloff"), liveMat->subsurfaceLightingRolloff, 0.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->subsurfaceLightingRolloff = float(v); });
        if (liveMat->hair)
            addColorPicker(lightForm, matContent, tr("Hair Tint"), liveMat->hairTintColor, [liveMat](const QVector3D& c) { liveMat->hairTintColor = c; });
        addDragNum(lightForm, matContent, tr("Wetness Spec Scale"), liveMat->wetnessSpecScale, -1.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->wetnessSpecScale = float(v); });
        addDragNum(lightForm, matContent, tr("Wetness Spec Power Scale"), liveMat->wetnessSpecPowerScale, -1.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->wetnessSpecPowerScale = float(v); });
        addDragNum(lightForm, matContent, tr("Wetness Spec Minvar"), liveMat->wetnessSpecMinvar, -1.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->wetnessSpecMinvar = float(v); });
        addDragNum(lightForm, matContent, tr("Wetness Envmap Scale"), liveMat->wetnessEnvMapScale, -1.0, 10.0, 0.01, 4, [liveMat](double v) { liveMat->wetnessEnvMapScale = float(v); });
        addDragNum(lightForm, matContent, tr("Wetness Fresnel Power"), liveMat->wetnessFresnelPower, -1.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->wetnessFresnelPower = float(v); });
        addDragNum(lightForm, matContent, tr("Wetness Metalness"), liveMat->wetnessMetalness, -1.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->wetnessMetalness = float(v); });
        matLay->addStretch(1);
    } else {
        makeSectionHeader(matLay, matContent, tr("ACTIVE TEXTURES"));
        struct TexSpec { QString title, sub, badge; QColor badgeCol; QString* ptr; bool cube; };
        QVector<TexSpec> specs{
            {tr("Base"), tr("Effect base texture - sBaseTexture"), QStringLiteral("B"), QColor(74, 126, 179), &liveMat->baseTexture, false},
        };
        if (isSourceFormat) {
            specs.push_back({tr("Opacity (Source)"), tr("Unpacked alpha mask - packs into Base _d.dds A"), QStringLiteral("A"), QColor(120, 128, 140), &liveMat->opacitySource, false});
        }
        specs.push_back({tr("Normal"), tr("Normal map - sNormalTexture"), QStringLiteral("N"), QColor(110, 118, 198), &liveMat->normalTexture, false});
        specs.push_back({tr("Environment"), tr("Reflection cubemap - sEnvmapTexture"), QStringLiteral("ENV"), QColor(92, 134, 166), &liveMat->envmapTexture, true});
        specs.push_back({tr("Envmap Mask"), tr("Environment reflection mask - sEnvmapMaskTexture"), QStringLiteral("EM"), QColor(115, 130, 148), &liveMat->envmapMaskTexture, false});
        specs.push_back({tr("Grayscale"), tr("Palette lookup - sGreyscaleTexture"), QStringLiteral("GS"), QColor(112, 118, 128), &liveMat->greyscaleTexture, false});
        for (const auto& s : specs) {
            if (!s.ptr->isEmpty()) addTextureCard(matLay, matContent, s.title, s.sub, s.badge, s.badgeCol, s.ptr, s.cube, true);
        }
        bool anyInactive = false;
        for (const auto& s : specs) if (s.ptr->isEmpty()) { anyInactive = true; break; }
        if (anyInactive) {
            QLabel* inactHdr = makeSectionHeader(matLay, matContent, tr("INACTIVE TEXTURES"));
            inactiveWidgets->append(inactHdr);
            for (const auto& s : specs) {
                if (s.ptr->isEmpty()) addTextureCard(matLay, matContent, s.title, s.sub, s.badge, s.badgeCol, s.ptr, s.cube, false);
            }
        }
        makeSectionHeader(matLay, matContent, tr("EFFECT PARAMETERS"));
        auto* efForm = makeCard(matLay, matContent, tr("Color & Falloff"), QString(), tr("baseColor falloff soft lighting"));
        addColorPicker(efForm, matContent, tr("Base Color"), liveMat->baseColor, [liveMat](const QVector3D& c) { liveMat->baseColor = c; });
        addDragNum(efForm, matContent, tr("Base Color Scale"), liveMat->baseColorScale, 0.0, 20.0, 0.05, 4, [liveMat](double v) { liveMat->baseColorScale = float(v); });
        addDragNum(efForm, matContent, tr("Falloff Start Angle"), liveMat->falloffStartAngle, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->falloffStartAngle = float(v); });
        addDragNum(efForm, matContent, tr("Falloff Stop Angle"), liveMat->falloffStopAngle, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->falloffStopAngle = float(v); });
        addDragNum(efForm, matContent, tr("Falloff Start Opacity"), liveMat->falloffStartOpacity, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->falloffStartOpacity = float(v); });
        addDragNum(efForm, matContent, tr("Falloff Stop Opacity"), liveMat->falloffStopOpacity, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->falloffStopOpacity = float(v); });
        addDragNum(efForm, matContent, tr("Soft Depth"), liveMat->softDepth, 0.0, 1000.0, 1.0, 2, [liveMat](double v) { liveMat->softDepth = float(v); });
        addDragNum(efForm, matContent, tr("Lighting Influence"), liveMat->lightingInfluence, 0.0, 1.0, 0.01, 4, [liveMat](double v) { liveMat->lightingInfluence = float(v); });
        addDragNum(efForm, matContent, tr("Envmap Min LOD"), liveMat->envmapMinLOD, 0.0, 16.0, 1.0, 0, [liveMat](double v) { liveMat->envmapMinLOD = quint8(std::clamp(int(std::lround(v)), 0, 16)); });
        addFlagsGrid(matLay, matContent, tr("Effect Flags"), {
            {tr("Blood Enabled"), liveMat->bloodEnabled, [liveMat](bool b) { liveMat->bloodEnabled = b; }},
            {tr("Effect Lighting Enabled"), liveMat->effectLightingEnabled, [liveMat](bool b) { liveMat->effectLightingEnabled = b; }},
            {tr("Falloff Enabled"), liveMat->falloffEnabled, [liveMat](bool b) { liveMat->falloffEnabled = b; }},
            {tr("Falloff Color Enabled"), liveMat->falloffColorEnabled, [liveMat](bool b) { liveMat->falloffColorEnabled = b; }},
            {tr("Grayscale to Palette Alpha"), liveMat->grayscaleToPaletteAlpha, [liveMat](bool b) { liveMat->grayscaleToPaletteAlpha = b; }},
            {tr("Soft Enabled"), liveMat->softEnabled, [liveMat](bool b) { liveMat->softEnabled = b; }},
        });
        matLay->addStretch(1);
    }

    navLay->addStretch(1);
    matBtn->setChecked(true);
    stack->setCurrentIndex(1);
    Q_UNUSED(genBtn);

    outer->addWidget(new TabbedPaneHost(navStrip, tabPane, m_legacyBgsmView), 1);
    if (m_search && !m_search->text().trimmed().isEmpty())
        filterCurrentPage(m_search->text());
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
    for (const QString& ws : settings.value(QStringLiteral("Browser/workspaceFolders")).toStringList())
        addRoot(ws);
    for (const QString& mf : settings.value(QStringLiteral("Compile/modFolders")).toStringList())
        addRoot(mf);
    for (const QString& tf : settings.value(QStringLiteral("TextureSources/modFolders")).toStringList()) {
        QDir d(tf);
        if (d.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0)
            d.cdUp();
        addRoot(d.absolutePath());
    }
    {
        const QString gameData = settings.value(QStringLiteral("TextureSources/fallout4Textures")).toString();
        if (!gameData.trimmed().isEmpty()) {
            QDir d(gameData);
            if (d.dirName().compare(QStringLiteral("Textures"), Qt::CaseInsensitive) == 0)
                d.cdUp();
            addRoot(d.absolutePath());
        }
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
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm && m_activeLegacyMat) {
        compileLegacyMaterial(true);
        return;
    }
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
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm && m_activeLegacyMat) {
        compileLegacyMaterial(false);
        return;
    }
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
    if (m_activeTab >= 0 && m_activeTab < m_tabs.size() && m_tabs[m_activeTab].isLegacyBgsm && m_activeLegacyMat) {
        decompileLegacyMaterial();
        return;
    }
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

void MainWindow::compileLegacyMaterial(bool askOutputPath)
{
    if (!m_activeLegacyMat) return;
    const bool isBgem = (m_activeLegacyMat->kind == Bgsm::Kind::Bgem);
    const QString binExt = isBgem ? QStringLiteral(".bgem") : QStringLiteral(".bgsm");
    const QString srcExt = isBgem ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc");

    QString outPath = askOutputPath ? QString() : m_activeLegacyMat->compiledOutputPath;
    if (outPath.isEmpty()) {
        QString startDir = m_recentDirectory;
        QString baseName = QStringLiteral("Material");
        if (!m_activeLegacyPath.isEmpty()
            && !m_activeLegacyPath.startsWith(QStringLiteral("untitled:"))
            && !m_activeLegacyPath.startsWith(QStringLiteral("ba2://"))) {
            const QFileInfo fi(m_activeLegacyPath);
            startDir = fi.absolutePath();
            if (!fi.completeBaseName().isEmpty()) baseName = fi.completeBaseName();
        } else if (!m_browserRoot.isEmpty()) {
            startDir = m_browserRoot;
        }
        outPath = QFileDialog::getSaveFileName(this,
            tr("Compile Fallout 4 %1 Material").arg(binExt),
            QDir(startDir).filePath(baseName + binExt),
            isBgem ? tr("Fallout 4 Effect Material (*.bgem);;All Files (*.*)")
                   : tr("Fallout 4 Material (*.bgsm);;All Files (*.*)"));
        if (outPath.isEmpty()) return;
    }

    QApplication::setOverrideCursor(Qt::WaitCursor);
    int ddsCount = 0;
    QString err;
    const QString texRoot = m_activeLegacyTexRoot.isEmpty() ? m_textureRoot : m_activeLegacyTexRoot;
    const bool ok = Bgsm::compileToBinary(*m_activeLegacyMat, m_activeLegacyPath, outPath, texRoot, &ddsCount, &err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        QMessageBox::critical(this, tr("Compile %1 failed").arg(binExt), err);
        return;
    }

    m_activeLegacyMat->compiledOutputPath = QDir::cleanPath(outPath);
    // Persist updated compiledOutputPath back into the .bgsmsrc / .bgemsrc file if saved on disk
    if (!m_activeLegacyPath.isEmpty()
        && !m_activeLegacyPath.startsWith(QStringLiteral("untitled:"))
        && !m_activeLegacyPath.startsWith(QStringLiteral("ba2://"))
        && m_activeLegacyPath.endsWith(srcExt, Qt::CaseInsensitive)) {
        QFile f(m_activeLegacyPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(Bgsm::writeJson(*m_activeLegacyMat));
            f.close();
        }
    }

    statusBar()->showMessage(
        tr("Compiled %1 DDS texture(s) -> %2").arg(ddsCount).arg(QFileInfo(outPath).fileName()), 6000);
    rebuildMaterialBrowser();
    if (m_preview) m_preview->reloadSubmeshMaterials();
}

void MainWindow::decompileLegacyMaterial()
{
    if (!m_activeLegacyMat) return;
    const bool isBgem = (m_activeLegacyMat->kind == Bgsm::Kind::Bgem);
    const QString srcExt = isBgem ? QStringLiteral(".bgemsrc") : QStringLiteral(".bgsmsrc");

    const QString displayPath = m_activeLegacyPath.startsWith(QStringLiteral("ba2://"))
        ? m_activeLegacyPath.section(QLatin1Char('|'), 1)
        : m_activeLegacyPath;
    QString startDir = !m_browserRoot.isEmpty() ? m_browserRoot : m_recentDirectory;
    if (!m_activeLegacyPath.startsWith(QStringLiteral("ba2://")) && !m_activeLegacyPath.startsWith(QStringLiteral("untitled:"))) {
        const QFileInfo fi(m_activeLegacyPath);
        if (fi.absoluteDir().exists()) startDir = fi.absolutePath();
    }
    const QString defName = (QFileInfo(displayPath).completeBaseName().isEmpty()
        ? QStringLiteral("Material")
        : QFileInfo(displayPath).completeBaseName()) + srcExt;

    const QString outSrcPath = QFileDialog::getSaveFileName(this,
        tr("Decompile & Unpack to %1").arg(srcExt),
        QDir(startDir).filePath(defName),
        isBgem ? tr("BGEM Source (*.bgemsrc);;All Files (*.*)")
               : tr("BGSM Source (*.bgsmsrc);;All Files (*.*)"));
    if (outSrcPath.isEmpty()) return;

    QApplication::setOverrideCursor(Qt::WaitCursor);
    int extracted = 0;
    QString err;
    const QString texRoot = m_activeLegacyTexRoot.isEmpty() ? m_textureRoot : m_activeLegacyTexRoot;
    const bool ok = Bgsm::decompileFromBinary(*m_activeLegacyMat, m_activeLegacyPath, outSrcPath, texRoot, &extracted, &err);
    QApplication::restoreOverrideCursor();

    if (!ok) {
        QMessageBox::critical(this, tr("Decompile failed"), err);
        return;
    }

    statusBar()->showMessage(
        tr("Decompiled %1 map(s) -> %2").arg(extracted).arg(QFileInfo(outSrcPath).fileName()), 6000);
    rebuildMaterialBrowser();
    if (QMessageBox::question(this, tr("Decompile complete"),
            tr("Unpacked %1 lossless PNG map(s) and created:\n%2\n\nOpen this %3 in a new tab now?")
                .arg(extracted).arg(QDir::toNativeSeparators(outSrcPath), srcExt),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes) {
        openLegacyBgsmTab(QDir::cleanPath(outSrcPath));
    }
}

void MainWindow::convertLegacySourceToPbr()
{
    if (!m_activeLegacyMat) return;
    const Bgsm::Material& mat = *m_activeLegacyMat;
    const QString srcPath = QDir::cleanPath(QDir::fromNativeSeparators(m_activeLegacyPath));
    const bool isSavedSrc = !srcPath.startsWith(QStringLiteral("ba2://"))
        && !srcPath.startsWith(QStringLiteral("untitled:"))
        && (srcPath.endsWith(QStringLiteral(".bgsmsrc"), Qt::CaseInsensitive)
            || srcPath.endsWith(QStringLiteral(".bgemsrc"), Qt::CaseInsensitive));

    QString startDir = !m_browserRoot.isEmpty() ? m_browserRoot : m_recentDirectory;
    if (isSavedSrc) {
        const QFileInfo fi(srcPath);
        if (fi.absoluteDir().exists()) startDir = fi.absolutePath();
    }
    const QString baseStem = (isSavedSrc && !QFileInfo(srcPath).completeBaseName().isEmpty())
        ? QFileInfo(srcPath).completeBaseName()
        : QStringLiteral("Material");

    const QString outPbrmSrc = QFileDialog::getSaveFileName(this,
        tr("Convert to PBR Material Source (.pbrmsrc)"),
        QDir(startDir).filePath(baseStem + QStringLiteral(".pbrmsrc")),
        tr("PBR Material Source (*.pbrmsrc);;All Files (*.*)"));
    if (outPbrmSrc.isEmpty()) return;

    const QString cleanOut = QDir::cleanPath(QDir::fromNativeSeparators(outPbrmSrc));
    const QString texRoot = m_activeLegacyTexRoot.isEmpty() ? m_textureRoot : m_activeLegacyTexRoot;
    const QString srcDir = isSavedSrc ? QFileInfo(srcPath).absolutePath() : QString();

    auto resolveTex = [&](const QString& raw) -> QString {
        const QString t = QDir::fromNativeSeparators(raw.trimmed());
        if (t.isEmpty()) return {};
        if (QFileInfo(t).isAbsolute() && QFileInfo::exists(t)) return QDir::cleanPath(t);
        if (!srcDir.isEmpty()) {
            const QString beside = QDir(srcDir).filePath(t);
            if (QFileInfo::exists(beside)) return QDir::cleanPath(beside);
        }
        const QString viaRoot = TextureImage::resolvePath(t, texRoot);
        if (!viaRoot.isEmpty() && QFileInfo::exists(viaRoot)) return QDir::cleanPath(viaRoot);
        return t;
    };
    auto vecToHex = [](const QVector3D& c) -> QString {
        const int r = std::clamp(int(std::lround(c.x() * 255.0f)), 0, 255);
        const int g = std::clamp(int(std::lround(c.y() * 255.0f)), 0, 255);
        const int b = std::clamp(int(std::lround(c.z() * 255.0f)), 0, 255);
        return QColor(r, g, b).name().toUpper();
    };
    auto makeLink = [&](const QString& absPath, const QString& swz, bool srgb) -> QJsonObject {
        QJsonObject obj;
        obj.insert(QStringLiteral("path"), absPath);
        obj.insert(QStringLiteral("swizzle"), swz);
        obj.insert(QStringLiteral("srgb"), srgb);
        if (isSavedSrc) obj.insert(QStringLiteral("sourceBgsmSrc"), srcPath);
        return obj;
    };

    Pbr::MaterialDocument doc;
    doc.reset();
    doc.setShaderMode(Pbr::ShaderMode::StandardSurface);
    if (isSavedSrc)
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("file"), srcPath);

    // 1. Base Color & Geometry Opacity
    const QString diffPath = resolveTex(mat.kind == Bgsm::Kind::Bgsm ? mat.diffuseTexture : mat.baseTexture);
    const QString opPath = resolveTex(mat.opacitySource);
    {
        Pbr::TextureSlotState bc;
        bc.enabled = true;
        bc.expanded = true;
        if (!diffPath.isEmpty()) {
            bc.path = diffPath;
            bc.values.insert(QStringLiteral("base_color_enabled"), true);
            bc.values.insert(QStringLiteral("base_color_override"), false);
            bc.values.insert(QStringLiteral("link_base_color"), makeLink(diffPath, QStringLiteral("rgb"), true));
        } else {
            bc.values.insert(QStringLiteral("base_color_enabled"), true);
            bc.values.insert(QStringLiteral("base_color_override"), true);
        }
        if (mat.kind == Bgsm::Kind::Bgem) {
            bc.values.insert(QStringLiteral("base_color"), vecToHex(mat.baseColor));
        }
        const bool isAlphaBlend = (mat.blendMode != Bgsm::AlphaBlendMode::None && mat.blendMode != Bgsm::AlphaBlendMode::Unknown);
        if (!opPath.isEmpty()) {
            bc.values.insert(QStringLiteral("geometry_opacity_enabled"), true);
            bc.values.insert(QStringLiteral("geometry_opacity_override"), false);
            bc.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), opPath}, {QStringLiteral("channel"), QStringLiteral("R")}});
            bc.values.insert(QStringLiteral("link_geometry_opacity"), makeLink(opPath, QStringLiteral("r"), false));
        } else if ((mat.alphaTest || isAlphaBlend) && !diffPath.isEmpty()) {
            bc.values.insert(QStringLiteral("geometry_opacity_enabled"), true);
            bc.values.insert(QStringLiteral("geometry_opacity_override"), false);
            bc.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), diffPath}, {QStringLiteral("channel"), QStringLiteral("A")}});
            bc.values.insert(QStringLiteral("link_geometry_opacity"), makeLink(diffPath, QStringLiteral("a"), false));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"), bc);
    }

    // 2. Geometry Normal
    const QString nrmPath = resolveTex(mat.normalTexture);
    if (!nrmPath.isEmpty()) {
        Pbr::TextureSlotState nrm;
        nrm.enabled = true;
        nrm.expanded = true;
        nrm.path = nrmPath;
        nrm.values.insert(QStringLiteral("geometry_normal_enabled"), true);
        nrm.values.insert(QStringLiteral("geometry_normal_override"), false);
        nrm.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("None"));
        nrm.values.insert(QStringLiteral("link_geometry_normal"), makeLink(nrmPath, QStringLiteral("rg"), false));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), nrm);
    }

    // ── GARDEN OpenPBR math helpers (Fo4OpenPbrMath.cs) ─────────────────────
    auto srgbToLinear = [](double c) -> double {
        c = std::clamp(c, 0.0, 1.0);
        return (c <= 0.04045) ? (c / 12.92) : std::pow((c + 0.055) / 1.055, 2.4);
    };
    auto linearToSrgb = [](double c) -> double {
        c = std::clamp(c, 0.0, 1.0);
        return (c <= 0.0031308) ? (c * 12.92) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
    };
    auto linearVecToHex = [&](double lr, double lg, double lb) -> QString {
        const int r = std::clamp(int(std::lround(linearToSrgb(lr) * 255.0)), 0, 255);
        const int g = std::clamp(int(std::lround(linearToSrgb(lg) * 255.0)), 0, 255);
        const int b = std::clamp(int(std::lround(linearToSrgb(lb) * 255.0)), 0, 255);
        return QColor(r, g, b).name().toUpper();
    };

    // Analyze FO4 cubemap (if environmentMapping is enabled) to derive specular tint & luminance gain
    // matching GARDEN's CubemapBake + Fo4OpenPbrMath::SplitSpecular / SpecularLook.
    bool hasCubeTint = false;
    double cubeLinR = 1.0, cubeLinG = 1.0, cubeLinB = 1.0;
    double cubeLuma = 1.0;
    const QString envMapPath = resolveTex(mat.envmapTexture);
    if (mat.environmentMapping && !envMapPath.isEmpty()) {
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("envmap"), envMapPath);
        doc.setSetting(QStringLiteral("LegacySource"), QStringLiteral("envmapScale"), double(mat.environmentMappingMaskScale));
        const QVector<QImage> faces = TextureImage::loadCubemapFaces(envMapPath, texRoot);
        if (!faces.isEmpty()) {
            double sumR = 0.0, sumG = 0.0, sumB = 0.0;
            qint64 count = 0;
            for (const QImage& rawFace : faces) {
                if (rawFace.isNull()) continue;
                const QImage face = rawFace.convertToFormat(QImage::Format_RGBA8888);
                const int stepY = std::max(1, face.height() / 32);
                const int stepX = std::max(1, face.width() / 32);
                for (int y = 0; y < face.height(); y += stepY) {
                    const uchar* row = face.constScanLine(y);
                    for (int x = 0; x < face.width(); x += stepX) {
                        sumR += srgbToLinear(row[x * 4 + 0] / 255.0);
                        sumG += srgbToLinear(row[x * 4 + 1] / 255.0);
                        sumB += srgbToLinear(row[x * 4 + 2] / 255.0);
                        ++count;
                    }
                }
            }
            if (count > 0) {
                const double avgR = sumR / double(count);
                const double avgG = sumG / double(count);
                const double avgB = sumB / double(count);
                const double peak = std::max({avgR, avgG, avgB});
                cubeLuma = 0.2126 * avgR + 0.7152 * avgG + 0.0722 * avgB;
                if (peak > 1e-4) {
                    cubeLinR = avgR / peak;
                    cubeLinG = avgG / peak;
                    cubeLinB = avgB / peak;
                    const double chroma = std::max({std::abs(cubeLinR - cubeLinG), std::abs(cubeLinG - cubeLinB), std::abs(cubeLinR - cubeLinB)});
                    hasCubeTint = (chroma > 0.04);
                }
            }
        }
    }

    // 3. RMAOS: GARDEN Fo4OpenPbrMath:
    //    roughness = 1 - clamp(smoothness, 0, 1) * clamp(gloss, 0, 1)
    //      -> exact algebraic form via texSettings: invert=true, brightnessScale=s, brightnessOffset=(1-s)
    //    base_metalness = 0.0, ambient_occlusion = 1.0
    //    specular_weight = clamp(specMask * specularMult * cubeGain, 0, 1) when specularEnabled
    const QString glossPath = resolveTex(mat.smoothnessSource);
    const QString specMaskPath = resolveTex(mat.specularMaskSource);
    const QString envMaskPath = resolveTex(mat.envmapMaskTexture);
    const QString smoothSpecPath = resolveTex(mat.kind == Bgsm::Kind::Bgsm ? mat.smoothSpecTexture : QString());
    const double smoothness = std::clamp(double(mat.smoothness), 0.0, 1.0);
    const double envGain = mat.environmentMapping ? std::clamp(double(mat.environmentMappingMaskScale), 0.0, 2.0) : 1.0;
    const double specWeightScale = mat.specularEnabled
        ? std::clamp(double(mat.specularMult) * (mat.environmentMapping ? std::clamp(envGain * std::max(cubeLuma * 2.0, 0.5), 0.5, 2.0) : 1.0), 0.0, 1.0)
        : 0.0;
    {
        Pbr::TextureSlotState rmaos;
        rmaos.enabled = true;
        rmaos.expanded = true;
        // Metalness = 0.0, AO = 1.0 (FO4 is Specular/Gloss; GARDEN never guesses metalness from _s)
        rmaos.values.insert(QStringLiteral("base_metalness_enabled"), true);
        rmaos.values.insert(QStringLiteral("base_metalness_override"), true);
        rmaos.values.insert(QStringLiteral("base_metalness"), 0.0);
        rmaos.values.insert(QStringLiteral("ambient_occlusion_enabled"), true);
        rmaos.values.insert(QStringLiteral("ambient_occlusion_override"), true);
        rmaos.values.insert(QStringLiteral("ambient_occlusion"), 1.0);

        const QString roughSrc = !glossPath.isEmpty() ? glossPath : smoothSpecPath;
        if (!roughSrc.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_roughness_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness_override"), false);
            rmaos.values.insert(QStringLiteral("swapR"), QJsonObject{{QStringLiteral("path"), roughSrc}, {QStringLiteral("channel"), QStringLiteral("R")}});
            QJsonObject roughTs{{QStringLiteral("invert"), true}};
            if (std::abs(smoothness - 1.0) > 1e-4) {
                roughTs.insert(QStringLiteral("brightnessScale"), smoothness);
                roughTs.insert(QStringLiteral("brightnessOffset"), 1.0 - smoothness);
            }
            rmaos.values.insert(QStringLiteral("texSettings_specular_roughness"), roughTs);
            rmaos.values.insert(QStringLiteral("link_specular_roughness"), makeLink(roughSrc, QStringLiteral("r"), false));
        } else {
            rmaos.values.insert(QStringLiteral("specular_roughness_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness_override"), true);
            rmaos.values.insert(QStringLiteral("specular_roughness"), std::clamp(1.0 - smoothness, 0.0, 1.0));
        }

        const QString effSpecMask = !specMaskPath.isEmpty() ? specMaskPath : envMaskPath;
        if (mat.specularEnabled && !effSpecMask.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), false);
            rmaos.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), effSpecMask}, {QStringLiteral("channel"), QStringLiteral("R")}});
            if (std::abs(specWeightScale - 1.0) > 1e-4)
                rmaos.values.insert(QStringLiteral("texSettings_specular_weight"), QJsonObject{{QStringLiteral("brightnessScale"), specWeightScale}});
            rmaos.values.insert(QStringLiteral("link_specular_weight"), makeLink(effSpecMask, QStringLiteral("r"), false));
        } else if (mat.specularEnabled && !smoothSpecPath.isEmpty()) {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), false);
            rmaos.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), smoothSpecPath}, {QStringLiteral("channel"), QStringLiteral("G")}});
            if (std::abs(specWeightScale - 1.0) > 1e-4)
                rmaos.values.insert(QStringLiteral("texSettings_specular_weight"), QJsonObject{{QStringLiteral("brightnessScale"), specWeightScale}});
            rmaos.values.insert(QStringLiteral("link_specular_weight"), makeLink(smoothSpecPath, QStringLiteral("g"), false));
        } else {
            rmaos.values.insert(QStringLiteral("specular_weight_enabled"), true);
            rmaos.values.insert(QStringLiteral("specular_weight_override"), true);
            rmaos.values.insert(QStringLiteral("specular_weight"), specWeightScale);
        }

        if (mat.customPorosity) {
            rmaos.values.insert(QStringLiteral("porosity_enabled"), true);
            rmaos.values.insert(QStringLiteral("porosity_override"), true);
            rmaos.values.insert(QStringLiteral("porosity"), std::clamp(double(mat.porosityValue), 0.0, 1.0));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), rmaos);
    }

    // 4. Specular Color & Specular IOR (combining BGSM SpecularColor + cubemap tint)
    {
        const double scR = srgbToLinear(mat.specularColor.x()) * (hasCubeTint ? cubeLinR : 1.0);
        const double scG = srgbToLinear(mat.specularColor.y()) * (hasCubeTint ? cubeLinG : 1.0);
        const double scB = srgbToLinear(mat.specularColor.z()) * (hasCubeTint ? cubeLinB : 1.0);
        const double scPeak = std::max({scR, scG, scB, 1e-6});
        const double nR = scR / scPeak, nG = scG / scPeak, nB = scB / scPeak;
        const bool nonWhiteSpec = (std::abs(nR - 1.0) > 0.02 || std::abs(nG - 1.0) > 0.02 || std::abs(nB - 1.0) > 0.02);
        if (mat.specularEnabled && nonWhiteSpec) {
            Pbr::TextureSlotState sc;
            sc.enabled = true;
            sc.values.insert(QStringLiteral("specular_color_enabled"), true);
            sc.values.insert(QStringLiteral("specular_color_override"), true);
            sc.values.insert(QStringLiteral("specular_color"), linearVecToHex(nR, nG, nB));
            sc.values.insert(QStringLiteral("specular_ior_enabled"), true);
            sc.values.insert(QStringLiteral("specular_ior_override"), true);
            sc.values.insert(QStringLiteral("specular_ior"), 1.5);
            doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySpecularColor"), sc);
        }
    }

    // 4b. Glass / Transmission (FO4 environmentMappingWindow / glassEnabled / refraction -> OpenPBR Transmission)
    if (mat.environmentMappingWindow || mat.glassEnabled || mat.refraction) {
        Pbr::TextureSlotState tx;
        tx.enabled = true;
        tx.expanded = true;
        const double txWeight = (mat.alpha < 0.99f) ? std::clamp(1.0 - double(mat.alpha), 0.1, 1.0) : 0.85;
        tx.values.insert(QStringLiteral("transmission_weight_enabled"), true);
        tx.values.insert(QStringLiteral("transmission_weight_override"), true);
        tx.values.insert(QStringLiteral("transmission_weight"), txWeight);
        tx.values.insert(QStringLiteral("transmission_color_enabled"), true);
        tx.values.insert(QStringLiteral("transmission_color_override"), true);
        tx.values.insert(QStringLiteral("transmission_color"), QStringLiteral("#FFFFFF"));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryTransmission"), tx);
        if (mat.environmentMappingWindow)
            doc.setThinWalled(true);
    }

    // 5. Emission (GARDEN Fo4OpenPbrMath::GlowTint: normalize linear EmissiveColor by peak, scale luminance by peak)
    const QString glowPath = resolveTex(mat.glowTexture);
    if ((mat.emitEnabled && !mat.externalEmittance) || !glowPath.isEmpty()) {
        const double er = srgbToLinear(mat.emittanceColor.x());
        const double eg = srgbToLinear(mat.emittanceColor.y());
        const double eb = srgbToLinear(mat.emittanceColor.z());
        const double ePeak = std::max({er, eg, eb});
        const double normR = (ePeak > 1e-6) ? (er / ePeak) : 1.0;
        const double normG = (ePeak > 1e-6) ? (eg / ePeak) : 1.0;
        const double normB = (ePeak > 1e-6) ? (eb / ePeak) : 1.0;

        Pbr::TextureSlotState em;
        em.enabled = true;
        em.expanded = true;
        em.values.insert(QStringLiteral("emission_color_enabled"), true);
        if (!glowPath.isEmpty()) {
            em.path = glowPath;
            em.values.insert(QStringLiteral("emission_color_override"), false);
            em.values.insert(QStringLiteral("link_emission_color"), makeLink(glowPath, QStringLiteral("rgb"), true));
        } else {
            em.values.insert(QStringLiteral("emission_color_override"), true);
            em.values.insert(QStringLiteral("emission_color"), linearVecToHex(normR, normG, normB));
        }
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissive"), em);

        Pbr::TextureSlotState ep;
        ep.enabled = true;
        ep.values.insert(QStringLiteral("emission_luminance_enabled"), true);
        ep.values.insert(QStringLiteral("emission_luminance_override"), true);
        const double lumScale = (ePeak > 1e-6) ? ePeak : 1.0;
        ep.values.insert(QStringLiteral("emission_luminance"), std::max(0.0, double(mat.emittanceMult) * lumScale * 100.0));
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissiveParams"), ep);
    }

    // 6. Subsurface / Soft Lighting / Back Lighting (GARDEN BackLightingWeight & SoftLightingRolloff)
    if (mat.subsurfaceLighting || mat.backLighting || mat.rimLighting || mat.translucency) {
        Pbr::TextureSlotState sss;
        sss.enabled = true;
        sss.expanded = true;
        const bool isWhite = (mat.translucencySubsurfaceColor - QVector3D(1.0f, 1.0f, 1.0f)).lengthSquared() < 1e-4f;
        sss.values.insert(QStringLiteral("subsurface_color_enabled"), true);
        sss.values.insert(QStringLiteral("subsurface_color_override"), true);
        sss.values.insert(QStringLiteral("subsurface_color"), vecToHex(mat.translucencySubsurfaceColor));
        sss.values.insert(QStringLiteral("subsurface_use_base_color"), isWhite);
        sss.values.insert(QStringLiteral("subsurface_weight_enabled"), true);
        sss.values.insert(QStringLiteral("subsurface_weight_override"), true);
        const double sssWeight = mat.backLighting
            ? std::clamp(double(mat.backLightPower), 0.0, 1.0)
            : std::clamp(double(mat.subsurfaceLightingRolloff), 0.0, 1.0);
        sss.values.insert(QStringLiteral("subsurface_weight"), sssWeight > 0.01 ? sssWeight : 0.3);
        doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), sss);
        if (mat.backLighting || mat.twoSided || (mat.translucency && !mat.translucencyThickObject))
            doc.setThinWalled(true);
    }

    // 7. Transparency, Depth, Core Shading, Decal, UV0 Transform
    const QString blendMode = mat.alphaTest ? QStringLiteral("Alpha Test")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Standard ? QStringLiteral("Alpha Blend")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Additive ? QStringLiteral("Additive")
        : (mat.blendMode == Bgsm::AlphaBlendMode::Multiplicative ? QStringLiteral("Multiply") : QStringLiteral("Opaque"))));
    doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), blendMode);
    if (mat.alphaTest)
        doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), double(mat.alphaTestRef) / 255.0);
    if (mat.alpha < 0.999f)
        doc.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("alpha"), double(mat.alpha));
    doc.setSetting(QStringLiteral("Transparency/Depth"), QStringLiteral("depthWrite"), mat.zBufferWrite);
    doc.setSetting(QStringLiteral("Transparency/Depth"), QStringLiteral("depthTest"), mat.zBufferTest);
    if (mat.twoSided || mat.environmentMappingWindow)
        doc.setSetting(QStringLiteral("Shading/Core"), QStringLiteral("twoSided"), true);
    if (mat.modelSpaceNormals)
        doc.setSetting(QStringLiteral("Shading/Core"), QStringLiteral("normalSpace"), QStringLiteral("Model"));
    if (mat.decal)
        doc.setSetting(QStringLiteral("Decal"), QStringLiteral("enabled"), true);

    if (std::abs(mat.uScale - 1.0f) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("scaleU"), double(mat.uScale));
    if (std::abs(mat.vScale - 1.0f) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("scaleV"), double(mat.vScale));
    if (std::abs(mat.uOffset) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("offsetU"), double(mat.uOffset));
    if (std::abs(mat.vOffset) > 1e-4f) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("offsetV"), double(mat.vOffset));
    if (!mat.tileU) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("addressU"), QStringLiteral("Clamp"));
    if (!mat.tileV) doc.setSetting(QStringLiteral("UV0"), QStringLiteral("addressV"), QStringLiteral("Clamp"));

    // 8. Pre-populate CompileTarget mirroring Materials/<subpath> -> Textures/<subpath>
    TexturePacker::SourceCompileTarget target;
    target.baseName = QFileInfo(cleanOut).completeBaseName();
    target.outputPbrmPath = QFileInfo(cleanOut).absolutePath() + QLatin1Char('/') + target.baseName + QStringLiteral(".pbrm");
    const int matIdx = cleanOut.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
    if (matIdx > 0) {
        target.modFolder = cleanOut.left(matIdx);
        const QString relDir = QFileInfo(cleanOut.mid(matIdx + 11)).path();
        const QString cleanRel = (relDir == QLatin1String(".")) ? QString() : relDir;
        target.outputTextureDir = cleanRel.isEmpty()
            ? QDir(target.modFolder).filePath(QStringLiteral("Textures"))
            : QDir(target.modFolder).filePath(QStringLiteral("Textures/") + cleanRel);
        target.relativeTexturePrefix = QDir::toNativeSeparators(cleanRel);
    } else {
        target.modFolder = QFileInfo(cleanOut).absolutePath();
        target.outputTextureDir = target.modFolder;
    }

    QString err;
    if (!TexturePacker::saveSourceFile(cleanOut, doc, target, &err)) {
        QMessageBox::critical(this, tr("Convert to PBR failed"), err);
        return;
    }

    // Two-way link: persist linkedPbrSourcePath back into the .bgsmsrc / .bgemsrc file so both know about each other
    if (isSavedSrc) {
        m_activeLegacyMat->linkedPbrSourcePath = cleanOut;
        QFile sf(srcPath);
        if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate))
            sf.write(Bgsm::writeJson(*m_activeLegacyMat));
    }

    statusBar()->showMessage(tr("Converted %1 -> %2 (two-way linked)")
        .arg(QFileInfo(srcPath).fileName(), QFileInfo(cleanOut).fileName()), 5000);
    rebuildMaterialBrowser();
    if (m_preview) m_preview->reloadSubmeshMaterials();
    openFile(cleanOut);
}

void MainWindow::regenerateFromLegacySource(const QString& singleSlotKey, const QString& singleSwapKey,
                                            const QString& singleOverrideKey, const QString& singleParam)
{
    const QString legacySrc = m_document.setting(QStringLiteral("LegacySource"), QStringLiteral("file"), QString()).toString().trimmed();
    if (legacySrc.isEmpty() || !QFileInfo::exists(legacySrc)) {
        QMessageBox::warning(this, tr("Missing Legacy Source"),
            tr("No linked legacy source (.bgsmsrc / .bgemsrc) found:\n%1").arg(QDir::toNativeSeparators(legacySrc)));
        return;
    }
    Bgsm::Material mat;
    QString err;
    if (!Bgsm::readFile(legacySrc, &mat, &err)) {
        QMessageBox::warning(this, tr("Regenerate Failed"), tr("Could not read %1:\n%2").arg(QFileInfo(legacySrc).fileName(), err));
        return;
    }

    const QString outPath = m_document.fileName().isEmpty() ? legacySrc : m_document.fileName();
    Pbr::MaterialDocument regen;
    buildPbrFromLegacyBgsm(mat, QDir::cleanPath(QDir::fromNativeSeparators(legacySrc)), true,
                           QDir::cleanPath(QDir::fromNativeSeparators(outPath)), m_textureRoot, &regen, nullptr);

    if (singleParam.isEmpty()) {
        if (QMessageBox::question(this, tr("Regenerate All from Legacy Source"),
                tr("Re-derive all PBR inputs and settings from \"%1\" using GARDEN OpenPBR math?\n\nYou can Undo (Ctrl+Z) at any time.")
                    .arg(QFileInfo(legacySrc).fileName()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Yes) != QMessageBox::Yes)
            return;
        applyDocumentChange(tr("Regenerate All from Legacy Source"), [this, regen] {
            const QString curFile = m_document.fileName();
            const QJsonObject regenJson = regen.toJson();
            const QJsonObject uv0 = regenJson.value(QStringLiteral("textures")).toObject().value(QStringLiteral("UV0")).toObject();
            for (auto it = uv0.constBegin(); it != uv0.constEnd(); ++it)
                m_document.setTextureSlot(QStringLiteral("UV0"), it.key(), Pbr::TextureSlotState::fromJson(it.value().toObject()));
            const QJsonObject settings = regenJson.value(QStringLiteral("settings")).toObject();
            for (auto sit = settings.constBegin(); sit != settings.constEnd(); ++sit) {
                const QJsonObject grp = sit.value().toObject();
                for (auto kit = grp.constBegin(); kit != grp.constEnd(); ++kit)
                    m_document.setSetting(sit.key(), kit.key(), kit.value());
            }
            m_document.setThinWalled(regen.thinWalled());
            if (!curFile.isEmpty()) m_document.setFileName(curFile);
        });
        rebuildWorkspace(m_currentPage);
        statusBar()->showMessage(tr("Regenerated all PBR inputs from %1").arg(QFileInfo(legacySrc).fileName()), 5000);
        return;
    }

    // Regenerate just a single OpenPBR input from the linked legacy source without touching other authored inputs
    const Pbr::TextureSlotState regenSlot = regen.textureSlot(QStringLiteral("UV0"), singleSlotKey);
    applyDocumentChange(tr("Regenerate %1 from Legacy Source").arg(singleParam), [this, regenSlot, singleSlotKey, singleSwapKey, singleOverrideKey, singleParam] {
        Pbr::TextureSlotState cur = m_document.textureSlot(QStringLiteral("UV0"), singleSlotKey);
        const QString ek = singleParam + QStringLiteral("_enabled");
        const QString tsk = QStringLiteral("texSettings_") + singleParam;
        const QString lk = QStringLiteral("link_") + singleParam;

        if (regenSlot.enabled) cur.enabled = true;
        if (regenSlot.values.contains(ek)) cur.values.insert(ek, regenSlot.values.value(ek));
        else cur.values.remove(ek);

        if (!singleOverrideKey.isEmpty()) {
            if (regenSlot.values.contains(singleOverrideKey)) cur.values.insert(singleOverrideKey, regenSlot.values.value(singleOverrideKey));
            else cur.values.remove(singleOverrideKey);
        }
        if (regenSlot.values.contains(singleParam)) cur.values.insert(singleParam, regenSlot.values.value(singleParam));
        else cur.values.remove(singleParam);

        if (regenSlot.values.contains(tsk)) cur.values.insert(tsk, regenSlot.values.value(tsk));
        else cur.values.remove(tsk);

        if (regenSlot.values.contains(lk)) cur.values.insert(lk, regenSlot.values.value(lk));
        else cur.values.remove(lk);

        if (singleSwapKey.isEmpty()) {
            cur.path = regenSlot.path;
        } else {
            if (regenSlot.values.contains(singleSwapKey)) cur.values.insert(singleSwapKey, regenSlot.values.value(singleSwapKey));
            else cur.values.remove(singleSwapKey);
        }
        m_document.setTextureSlot(QStringLiteral("UV0"), singleSlotKey, cur);
    });
    rebuildWorkspace(m_currentPage);
    statusBar()->showMessage(tr("Regenerated %1 from %2").arg(singleParam, QFileInfo(legacySrc).fileName()), 5000);
}
