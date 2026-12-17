#include "clicommands.h"
#include "mainwindow.h"
#include "previewenvironmentsettings.h"
#include "materialpreviewwidget.h"
#include "proximityscrollbar.h"
#include "textureimage.h"
#include "texturepacker.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLibrary>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSaveFile>
#include <QToolButton>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
#include <utility>

#ifdef Q_OS_WIN
// Prefer the discrete GPU (e.g. NVIDIA RTX) over integrated graphics on
// Windows hybrid graphics / Optimus systems.
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

namespace {

void applyDarkWindowChrome(QWidget* w)
{
#ifdef Q_OS_WIN
    if (!w || !w->isWindow() || !w->testAttribute(Qt::WA_WState_Created))
        return;
    const Qt::WindowFlags flags = w->windowFlags();
    if ((flags & Qt::Popup) == Qt::Popup || (flags & Qt::ToolTip) == Qt::ToolTip)
        return;
    using DwmSetAttrFn = long(__stdcall*)(void*, unsigned long, const void*, unsigned long);
    static auto dwmSetAttr = reinterpret_cast<DwmSetAttrFn>(
        QLibrary::resolve(QStringLiteral("dwmapi"), "DwmSetWindowAttribute"));
    if (!dwmSetAttr)
        return;
    void* hwnd = reinterpret_cast<void*>(w->winId());
    if (!hwnd)
        return;
    // DWMWA_USE_IMMERSIVE_DARK_MODE (20): dark title bar on Windows 10 2004+ and Windows 11.
    const unsigned long useDark = 1ul;
    dwmSetAttr(hwnd, 20ul, &useDark, sizeof(useDark));
    // DWMWA_CAPTION_COLOR (35): #141517 in COLORREF (0x00BBGGRR) on Windows 11.
    const unsigned long captionColor = 0x00171514ul;
    dwmSetAttr(hwnd, 35ul, &captionColor, sizeof(captionColor));
    // DWMWA_WINDOW_CORNER_PREFERENCE (33): DWMWCP_ROUND (2) on Windows 11.
    const unsigned long cornerPref = 2ul;
    dwmSetAttr(hwnd, 33ul, &cornerPref, sizeof(cornerPref));
#else
    Q_UNUSED(w);
#endif
}

class DialogTitleBar final : public QWidget
{
public:
    explicit DialogTitleBar(QDialog* dlg)
        : QWidget(dlg), m_dialog(dlg)
    {
        setObjectName(QStringLiteral("DialogTitleBar"));
        setFixedHeight(32);
        auto* row = new QHBoxLayout(this);
        row->setContentsMargins(10, 0, 2, 0);
        row->setSpacing(6);

        auto* iconLabel = new QLabel(this);
        iconLabel->setFixedSize(16, 16);
        iconLabel->setScaledContents(true);
        iconLabel->setPixmap(QPixmap(QStringLiteral(":/app-icon.png"))
            .scaled(32, 32, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        row->addWidget(iconLabel, 0, Qt::AlignVCenter);

        m_title = new QLabel(dlg->windowTitle(), this);
        m_title->setObjectName(QStringLiteral("DialogTitleText"));
        row->addWidget(m_title, 1, Qt::AlignVCenter);

        m_close = new QToolButton(this);
        m_close->setObjectName(QStringLiteral("DialogCloseButton"));
        m_close->setFixedSize(34, 26);
        m_close->setFocusPolicy(Qt::NoFocus);
        m_close->setToolTip(QObject::tr("Close"));
        {
            QPixmap pm(24, 24);
            pm.setDevicePixelRatio(2.0);
            pm.fill(Qt::transparent);
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(QColor(0xd4, 0xd8, 0xe0), 1.25, Qt::SolidLine, Qt::RoundCap));
            p.drawLine(QPointF(2.5, 2.5), QPointF(9.5, 9.5));
            p.drawLine(QPointF(9.5, 2.5), QPointF(2.5, 9.5));
            m_close->setIcon(QIcon(pm));
            m_close->setIconSize(QSize(12, 12));
        }
        connect(m_close, &QToolButton::clicked, dlg, &QDialog::reject);
        row->addWidget(m_close, 0, Qt::AlignVCenter);
    }

    void syncTitle()
    {
        if (m_dialog && m_title)
            m_title->setText(m_dialog->windowTitle());
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && m_dialog) {
            m_dragging = true;
            m_dragOffset = event->globalPosition().toPoint() - m_dialog->frameGeometry().topLeft();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (m_dragging && m_dialog && (event->buttons() & Qt::LeftButton)) {
            m_dialog->move(event->globalPosition().toPoint() - m_dragOffset);
            event->accept();
            return;
        }
        QWidget::mouseMoveEvent(event);
    }
    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
            m_dragging = false;
        QWidget::mouseReleaseEvent(event);
    }

private:
    QDialog* m_dialog = nullptr;
    QLabel* m_title = nullptr;
    QToolButton* m_close = nullptr;
    bool m_dragging = false;
    QPoint m_dragOffset;
};

class WindowChromeFilter final : public QObject
{
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (!widget || !widget->isWindow())
            return false;

        const QEvent::Type type = event->type();
        auto* dlg = qobject_cast<QDialog*>(widget);
        const bool customDialog = dlg && !qobject_cast<QFileDialog*>(dlg);

        if (customDialog && (type == QEvent::Polish || type == QEvent::Show)) {
            if (!dlg->property("_pbrmDialogFramed").toBool()) {
                dlg->setProperty("_pbrmDialogFramed", true);
                if (!dlg->isVisible()) {
                    dlg->setWindowFlags(dlg->windowFlags() | Qt::FramelessWindowHint);
                }
                auto* tb = new DialogTitleBar(dlg);
                tb->setGeometry(1, 1, qMax(120, dlg->width() - 2), 32);
                tb->show();
                tb->raise();
                if (QLayout* lay = dlg->layout()) {
                    const QMargins m = lay->contentsMargins();
                    lay->setContentsMargins(m.left() + 6, m.top() + 36,
                                            m.right() + 6, m.bottom() + 6);
                }
            }
            if (auto* tb = static_cast<DialogTitleBar*>(dlg->findChild<QWidget*>(QStringLiteral("DialogTitleBar"), Qt::FindDirectChildrenOnly))) {
                tb->syncTitle();
                tb->setGeometry(1, 1, qMax(0, dlg->width() - 2), 32);
                tb->raise();
            }
            return false;
        }

        if (customDialog && type == QEvent::Resize) {
            if (auto* tb = static_cast<DialogTitleBar*>(dlg->findChild<QWidget*>(QStringLiteral("DialogTitleBar"), Qt::FindDirectChildrenOnly))) {
                tb->setGeometry(1, 1, qMax(0, dlg->width() - 2), 32);
                tb->raise();
            }
            return false;
        }

        if (customDialog && type == QEvent::WindowTitleChange) {
            if (auto* tb = static_cast<DialogTitleBar*>(dlg->findChild<QWidget*>(QStringLiteral("DialogTitleBar"), Qt::FindDirectChildrenOnly)))
                tb->syncTitle();
            return false;
        }

        if (!customDialog && (type == QEvent::Show || type == QEvent::WinIdChange)) {
            applyDarkWindowChrome(widget);
            return false;
        }

        if (customDialog && type == QEvent::Paint) {
            QPainter p(dlg);
            p.setRenderHint(QPainter::Antialiasing, true);
            // Outer square dark window frame
            const QRectF outer = QRectF(dlg->rect()).adjusted(0.5, 0.5, -0.5, -0.5);
            p.setBrush(QColor(0x14, 0x15, 0x17));
            p.setPen(QPen(QColor(0x44, 0x48, 0x50), 1.0));
            p.drawRect(outer);
            // Inner beveled body card matching MainWindow panels
            const QRectF card = QRectF(dlg->rect()).adjusted(6.5, 34.5, -6.5, -6.5);
            if (card.height() > 16.0 && card.width() > 16.0) {
                p.setBrush(QColor(0x2d, 0x2f, 0x33));
                p.setPen(QPen(QColor(0x44, 0x48, 0x50), 1.0));
                p.drawRoundedRect(card, 6.0, 6.0);
            }
            return true;
        }
        return false;
    }
};

} // namespace

int main(int argc, char* argv[])
{
    QApplication application(argc, argv);
    WindowChromeFilter chromeFilter(&application);
    application.installEventFilter(&chromeFilter);
    QCoreApplication::setOrganizationName(QStringLiteral("FO4CommunityShaders"));
    QCoreApplication::setApplicationName(QStringLiteral("PBRMaterialEditor"));
    QCoreApplication::setApplicationVersion(QStringLiteral("0.5.0"));
    PreviewEnvironmentSettings::configurePortableStorage();
    application.setWindowIcon(QIcon(QStringLiteral(":/app-icon.png")));

    // Compatibility alias; the pbrm.exe console companion is the primary CLI.
    const int validateIndex = application.arguments().indexOf(QStringLiteral("--validate"));
    if (validateIndex >= 0)
        return PbrmCli::runValidate(application.arguments().mid(validateIndex + 1));

    const int batchCompileIndex = application.arguments().indexOf(QStringLiteral("--batch-compile"));
    if (batchCompileIndex >= 0 && batchCompileIndex + 1 < application.arguments().size()) {
        const QStringList args = application.arguments();
        const QString rootDir = args.at(batchCompileIndex + 1);
        QString logPath;
        const int logIdx = args.indexOf(QStringLiteral("--log"));
        if (logIdx >= 0 && logIdx + 1 < args.size()) logPath = args.at(logIdx + 1);

        QFile logFile;
        if (!logPath.isEmpty()) {
            logFile.setFileName(logPath);
            logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
        }
        std::mutex logMutex;
        auto emitLine = [&](const QString& line) {
            std::lock_guard<std::mutex> lk(logMutex);
            const QByteArray bytes = (line + QLatin1Char('\n')).toUtf8();
            if (logFile.isOpen()) { logFile.write(bytes); logFile.flush(); }
            std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
            std::fflush(stdout);
        };

        QStringList srcFiles;
        QDirIterator it(rootDir, {QStringLiteral("*.pbrmsrc")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) srcFiles.append(it.next());
        srcFiles.sort(Qt::CaseInsensitive);

        QElapsedTimer timer;
        timer.start();
        emitLine(QStringLiteral("Batch compile: %1 .pbrmsrc files under %2").arg(srcFiles.size()).arg(rootDir));

        // Preflight: validate all targets and reject duplicate/conflicting output paths before writing anything.
        {
            QHash<QString, QString> seenPbrm;
            QHash<QString, QString> seenDds;
            int preflightErrors = 0;
            const auto normPath = [](const QString& p) {
                return QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath())).toLower();
            };
            for (const QString& srcPath : srcFiles) {
                Pbr::MaterialDocument doc;
                TexturePacker::SourceCompileTarget target;
                QString err;
                if (!TexturePacker::loadSourceFile(srcPath, &doc, &target, &err)) {
                    ++preflightErrors;
                    emitLine(QStringLiteral("PREFLIGHT FAIL [load] %1: %2").arg(srcPath, err));
                    continue;
                }
                if (target.outputPbrmPath.isEmpty() || target.outputTextureDir.isEmpty()) {
                    ++preflightErrors;
                    emitLine(QStringLiteral("PREFLIGHT FAIL [no target] %1").arg(srcPath));
                    continue;
                }
                const QString normOutPbrm = normPath(target.outputPbrmPath);
                if (seenPbrm.contains(normOutPbrm)) {
                    ++preflightErrors;
                    emitLine(QStringLiteral("PREFLIGHT FAIL [duplicate outputPbrmPath] %1 and %2 -> %3")
                        .arg(seenPbrm.value(normOutPbrm), srcPath, target.outputPbrmPath));
                } else {
                    seenPbrm.insert(normOutPbrm, srcPath);
                }
                QString textureRoot;
                const QString normOut = QDir::fromNativeSeparators(target.outputPbrmPath);
                const int matIdx = normOut.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
                if (matIdx > 0) textureRoot = normOut.left(matIdx) + QStringLiteral("/Textures");
                else textureRoot = QFileInfo(target.outputTextureDir).absolutePath();
                const QVector<TexturePacker::PackInput> inputs = TexturePacker::extractInputsFromDocument(doc, textureRoot);
                TexturePacker::PackOptions opts;
                opts.baseName = target.baseName.isEmpty() ? QFileInfo(srcPath).completeBaseName() : target.baseName;
                opts.outputTextureDir = target.outputTextureDir;
                opts.relativeTexturePrefix = target.relativeTexturePrefix;
                opts.opaqueBaseColor = doc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
                opts.packIntoOpaqueBaseColorAlpha = target.packIntoOpaqueBaseColorAlpha;
                opts.packIntoNormalBA = target.packIntoNormalBA;
                opts.normalPackMode = target.normalPackMode;
                opts.allowCrossSlotPacking = target.allowCrossSlotPacking;
                opts.foldConstantChannels = target.foldConstantChannels;
                opts.toksvigRoughnessMips = target.toksvigRoughnessMips;
                opts.grayscaleChromaThreshold = target.grayscaleChromaThreshold;
                const TexturePacker::PackPlan plan = TexturePacker::planPack(inputs, opts);
                for (const auto& o : plan.outputs) {
                    const QString ddsKey = normPath(QDir(target.outputTextureDir).filePath(o.fileName));
                    const QString sig = srcPath + QLatin1Char('|') + o.contentHash;
                    if (seenDds.contains(ddsKey)) {
                        const QString prev = seenDds.value(ddsKey);
                        const int bar = prev.lastIndexOf(QLatin1Char('|'));
                        const QString prevHash = bar >= 0 ? prev.mid(bar + 1) : QString();
                        const QString prevSrc = bar >= 0 ? prev.left(bar) : prev;
                        if (prevHash != o.contentHash || o.contentHash.isEmpty()) {
                            ++preflightErrors;
                            emitLine(QStringLiteral("PREFLIGHT FAIL [conflicting DDS output] %1 and %2 -> %3")
                                .arg(prevSrc, srcPath, o.fileName));
                        }
                    } else {
                        seenDds.insert(ddsKey, sig);
                    }
                }
            }
            if (preflightErrors > 0) {
                emitLine(QStringLiteral("Batch compile aborted: %1 preflight conflict/validation error(s).").arg(preflightErrors));
                return 1;
            }
        }

        std::atomic<int> okCount{0}, failCount{0}, totalDds{0}, totalSkipped{0}, totalStale{0}, nextIdx{0};
        std::mutex pathMutex;

        auto compileOne = [&](const QString& srcPath) {
            Pbr::MaterialDocument doc;
            TexturePacker::SourceCompileTarget target;
            QString err;
            if (!TexturePacker::loadSourceFile(srcPath, &doc, &target, &err)) {
                ++failCount;
                emitLine(QStringLiteral("FAIL [load] %1: %2").arg(srcPath, err));
                return;
            }
            if (target.outputPbrmPath.isEmpty() || target.outputTextureDir.isEmpty()) {
                ++failCount;
                emitLine(QStringLiteral("FAIL [no target] %1").arg(srcPath));
                return;
            }
            // Derive textureRoot (<modRoot>/Textures) from compileTarget.outputPbrmPath for any relative texture paths
            QString textureRoot;
            const QString normOut = QDir::fromNativeSeparators(target.outputPbrmPath);
            const int matIdx = normOut.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
            if (matIdx > 0) textureRoot = normOut.left(matIdx) + QStringLiteral("/Textures");
            else textureRoot = QFileInfo(target.outputTextureDir).absolutePath();

            const QVector<TexturePacker::PackInput> inputs = TexturePacker::extractInputsFromDocument(doc, textureRoot);
            TexturePacker::PackOptions opts;
            opts.baseName = target.baseName.isEmpty() ? QFileInfo(srcPath).completeBaseName() : target.baseName;
            opts.outputTextureDir = target.outputTextureDir;
            opts.relativeTexturePrefix = target.relativeTexturePrefix;
            opts.opaqueBaseColor = doc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
            opts.packIntoOpaqueBaseColorAlpha = target.packIntoOpaqueBaseColorAlpha;
            opts.packIntoNormalBA = target.packIntoNormalBA;
            opts.normalPackMode = target.normalPackMode;
            opts.allowCrossSlotPacking = target.allowCrossSlotPacking;
            opts.foldConstantChannels = target.foldConstantChannels;
            opts.toksvigRoughnessMips = target.toksvigRoughnessMips;
            opts.grayscaleChromaThreshold = target.grayscaleChromaThreshold;
            opts.previousOutputHashes = target.lastOutputHashes;

            const TexturePacker::PackPlan plan = TexturePacker::planPack(inputs, opts);
            QStringList removedStale;
            int skipped = 0;
            const bool okPack = TexturePacker::executePack(plan, inputs, opts, target.lastCompiledFiles, &removedStale, &skipped, &err);
            bool okSave = okPack && TexturePacker::saveCompiledV7(target.outputPbrmPath, doc, plan, &err);
            if (okSave) {
                const QString hsSetting = doc.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString().trimmed();
                if (!hsSetting.isEmpty()) {
                    QString srcHs = hsSetting;
                    if (!QFileInfo(srcHs).isAbsolute())
                        srcHs = QFileInfo(srcPath).absoluteDir().filePath(hsSetting);
                    if (QFileInfo::exists(srcHs)) {
                        const QFileInfo outPbrm(target.outputPbrmPath);
                        const QString dstHs = outPbrm.absoluteDir().filePath(outPbrm.completeBaseName() + QStringLiteral(".hotspot"));
                        if (QFileInfo(srcHs).canonicalFilePath() != QFileInfo(dstHs).canonicalFilePath()) {
                            std::lock_guard<std::mutex> lk(pathMutex);
                            QFile inHs(srcHs);
                            QSaveFile outHs(dstHs);
                            if (!inHs.open(QIODevice::ReadOnly) || !outHs.open(QIODevice::WriteOnly)
                                || outHs.write(inHs.readAll()) == -1 || !outHs.commit()) {
                                okSave = false;
                                err = QStringLiteral("failed to copy hotspot sidecar to %1").arg(dstHs);
                            }
                        }
                    }
                }
            }
            if (okSave) {
                target.lastCompiledFiles.clear();
                target.lastOutputHashes.clear();
                for (const auto& out : plan.outputs) {
                    target.lastCompiledFiles.append(out.fileName);
                    target.lastOutputHashes.insert(out.fileName, out.contentHash);
                }
                if (!TexturePacker::saveSourceFile(srcPath, doc, target, &err)) {
                    ++failCount;
                    emitLine(QStringLiteral("FAIL [save-source] %1: %2").arg(srcPath, err));
                    return;
                }
                const int done = ++okCount;
                totalDds += plan.outputs.size();
                totalSkipped += skipped;
                totalStale += removedStale.size();
                if (done % 25 == 0 || done == srcFiles.size()) {
                    emitLine(QStringLiteral("Progress: %1 / %2 ok (%3 failed, %4 DDS, %5 skipped, %6s)")
                        .arg(done).arg(srcFiles.size()).arg(failCount.load()).arg(totalDds.load()).arg(totalSkipped.load())
                        .arg(timer.elapsed() / 1000.0, 0, 'f', 1));
                }
            } else {
                ++failCount;
                emitLine(QStringLiteral("FAIL [compile] %1: %2").arg(srcPath, err));
            }
        };

        if (!srcFiles.isEmpty()) {
            // Warm up bc7enc static tables on main thread before spawning workers
            compileOne(srcFiles.at(0));
            nextIdx.store(1);
            const unsigned int numThreads = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
            std::vector<std::thread> workers;
            workers.reserve(numThreads);
            for (unsigned int t = 0; t < numThreads; ++t) {
                workers.emplace_back([&] {
                    while (true) {
                        const int i = nextIdx.fetch_add(1);
                        if (i >= srcFiles.size()) break;
                        compileOne(srcFiles.at(i));
                    }
                });
            }
            for (auto& w : workers) w.join();
        }

        emitLine(QStringLiteral("DONE: %1 ok, %2 failed, %3 DDS (%4 skipped, %5 stale removed) in %6s")
            .arg(okCount.load()).arg(failCount.load()).arg(totalDds.load())
            .arg(totalSkipped.load()).arg(totalStale.load()).arg(timer.elapsed() / 1000.0, 0, 'f', 1));
        return failCount.load() > 0 ? 1 : 0;
    }

    const int repairIndex = application.arguments().indexOf(QStringLiteral("--repair-source"));
    if (repairIndex >= 0 && repairIndex + 1 < application.arguments().size()) {
        const QStringList args = application.arguments();
        const QString rootDir = args.at(repairIndex + 1);
        QString logPath;
        const int logIdx = args.indexOf(QStringLiteral("--log"));
        if (logIdx >= 0 && logIdx + 1 < args.size()) logPath = args.at(logIdx + 1);
        QFile logFile;
        if (!logPath.isEmpty()) { logFile.setFileName(logPath); (void)logFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text); }
        auto emitLine = [&](const QString& line) {
            const QByteArray bytes = (line + QLatin1Char('\n')).toUtf8();
            if (logFile.isOpen()) { logFile.write(bytes); logFile.flush(); }
            std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stdout);
            std::fflush(stdout);
        };

        QStringList srcFiles;
        QDirIterator it(rootDir, {QStringLiteral("*.pbrmsrc")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) srcFiles.append(it.next());
        srcFiles.sort(Qt::CaseInsensitive);

        int fixedNormals = 0, strippedCurv = 0, recoveredOpacity = 0, extractedOpPngs = 0, touchedFiles = 0, saveFailures = 0;
        QHash<QString, QString> stemOpacityCache; // stemPath -> opacityPngPath (or "" if opaque)

        for (const QString& srcPath : srcFiles) {
            Pbr::MaterialDocument doc;
            TexturePacker::SourceCompileTarget target;
            if (!TexturePacker::loadSourceFile(srcPath, &doc, &target)) continue;
            bool changed = false;

            Pbr::TextureSlotState bc = doc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"));
            Pbr::TextureSlotState norm = doc.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"));

            const QString bcPath = bc.path.trimmed();
            QString bcStem;
            if (bcPath.endsWith(QStringLiteral("_base_color.png"), Qt::CaseInsensitive))
                bcStem = bcPath.left(bcPath.size() - 15);

            // 1. Plug missing geometry_normal if *_geometry_normal.png exists on disk
            if (norm.path.trimmed().isEmpty() && !bcStem.isEmpty()) {
                const QString candNorm = bcStem + QStringLiteral("_geometry_normal.png");
                if (QFileInfo::exists(candNorm)) {
                    norm.enabled = true;
                    norm.path = candNorm;
                    norm.values.insert(QStringLiteral("geometry_normal_override"), false);
                    doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), norm);
                    ++fixedNormals;
                    changed = true;
                    emitLine(QStringLiteral("FIXED_NORMAL: %1 -> %2").arg(QFileInfo(srcPath).fileName(), QFileInfo(candNorm).fileName()));
                }
            }

            // 2. Strip unwanted Curvature from primaryNormal.swapA
            const QString swapAPath = norm.values.value(QStringLiteral("swapA")).toObject().value(QStringLiteral("path")).toString();
            if (norm.values.value(QStringLiteral("geometry_normal_alpha_carries")).toString() == QLatin1String("Curvature")
                || swapAPath.contains(QStringLiteral("curvature"), Qt::CaseInsensitive)) {
                norm.values.remove(QStringLiteral("swapA"));
                norm.values.remove(QStringLiteral("geometry_normal_alpha_carries"));
                doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryNormal"), norm);
                ++strippedCurv;
                changed = true;
                emitLine(QStringLiteral("STRIPPED_CURVATURE: %1").arg(QFileInfo(srcPath).fileName()));
            }

            // 3. Recover missing geometry_opacity for Alpha Test / Alpha Blend materials from original diffuse DDS
            const QString compMode = doc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
            const QString curOp = bc.values.value(QStringLiteral("swapA")).toObject().value(QStringLiteral("path")).toString().trimmed();
            if (compMode != QLatin1String("Opaque") && curOp.isEmpty() && !bcStem.isEmpty()) {
                QString opPng;
                QString resolvedDds;
                if (!target.outputTextureDir.isEmpty()) {
                    const QString baseStemName = QFileInfo(bcStem).fileName();
                    const QDir ddsDir(target.outputTextureDir);
                    const QStringList candidates = {
                        ddsDir.filePath(baseStemName + QStringLiteral("_BC.dds")),
                        ddsDir.filePath(baseStemName + QStringLiteral("_D.dds")),
                        ddsDir.filePath(baseStemName + QStringLiteral("_d.dds")),
                        ddsDir.filePath(baseStemName + QStringLiteral("_bc.dds")),
                        ddsDir.filePath(baseStemName + QStringLiteral(".dds")),
                    };
                    for (const QString& ddsPath : candidates) {
                        if (QFileInfo::exists(ddsPath)) {
                            resolvedDds = QDir::cleanPath(QDir::fromNativeSeparators(QFileInfo(ddsPath).absoluteFilePath()));
                            break;
                        }
                    }
                }
                const QString cacheKey = !resolvedDds.isEmpty() ? resolvedDds.toLower() : bcStem.toLower();
                if (stemOpacityCache.contains(cacheKey)) {
                    opPng = stemOpacityCache.value(cacheKey);
                } else {
                    const QString ddsHash = resolvedDds.isEmpty()
                        ? QString()
                        : QString::fromLatin1(QCryptographicHash::hash(resolvedDds.toLower().toUtf8(), QCryptographicHash::Sha1).toHex().left(8));
                    const QString candOp = ddsHash.isEmpty()
                        ? (bcStem + QStringLiteral("_geometry_opacity.png"))
                        : QStringLiteral("%1_%2_geometry_opacity.png").arg(bcStem, ddsHash);
                    if (QFileInfo::exists(candOp)) {
                        opPng = candOp;
                    } else if (!resolvedDds.isEmpty()) {
                        QImage img = TextureImage::load(resolvedDds, target.outputTextureDir);
                        if (!img.isNull()) {
                            img = img.convertToFormat(QImage::Format_ARGB32);
                            bool hasAlpha = false;
                            for (int y = 0; y < img.height() && !hasAlpha; y += 2) {
                                const auto* row = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                                for (int x = 0; x < img.width(); x += 2) {
                                    if (qAlpha(row[x]) < 250) { hasAlpha = true; break; }
                                }
                            }
                            if (hasAlpha) {
                                QImage opImg(img.width(), img.height(), QImage::Format_ARGB32);
                                for (int y = 0; y < img.height(); ++y) {
                                    const auto* sRow = reinterpret_cast<const QRgb*>(img.constScanLine(y));
                                    auto* dRow = reinterpret_cast<QRgb*>(opImg.scanLine(y));
                                    for (int x = 0; x < img.width(); ++x) {
                                        const int a = qAlpha(sRow[x]);
                                        dRow[x] = qRgba(a, a, a, 255);
                                    }
                                }
                                if (opImg.save(candOp, "PNG")) {
                                    opPng = candOp;
                                    ++extractedOpPngs;
                                    emitLine(QStringLiteral("EXTRACTED_OPACITY: %1 -> %2").arg(QFileInfo(resolvedDds).fileName(), QFileInfo(candOp).fileName()));
                                }
                            }
                        }
                    }
                    stemOpacityCache.insert(cacheKey, opPng);
                }
                if (!opPng.isEmpty()) {
                    bc.values.insert(QStringLiteral("swapA"), QJsonObject{{QStringLiteral("path"), opPng}, {QStringLiteral("channel"), QStringLiteral("R")}});
                    bc.values.insert(QStringLiteral("geometry_opacity_override"), false);
                    doc.setTextureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"), bc);
                    ++recoveredOpacity;
                    changed = true;
                }
            }

            if (changed) {
                QString saveErr;
                if (TexturePacker::saveSourceFile(srcPath, doc, target, &saveErr)) {
                    ++touchedFiles;
                } else {
                    ++saveFailures;
                    emitLine(QStringLiteral("FAIL [save-source] %1: %2").arg(srcPath, saveErr));
                }
            }
        }
        emitLine(QStringLiteral("REPAIR DONE: %1 files updated, %2 save failure(s) (%3 normals plugged, %4 curvature stripped, %5 opacity wired from %6 extracted PNGs)")
            .arg(touchedFiles).arg(saveFailures).arg(fixedNormals).arg(strippedCurv).arg(recoveredOpacity).arg(extractedOpPngs));
        return saveFailures == 0 ? 0 : 1;
    }

    const int renderBatchIndex = application.arguments().indexOf(QStringLiteral("--render-batch"));
    if (renderBatchIndex >= 0 && renderBatchIndex + 2 < application.arguments().size()) {
        const QStringList args = application.arguments();
        const QString inDir = args.at(renderBatchIndex + 1);
        const QString outDir = args.at(renderBatchIndex + 2);
        const bool pathTraced = args.contains(QStringLiteral("--pathtrace"));
        int sz = 512;
        if (renderBatchIndex + 3 < args.size() && !args.at(renderBatchIndex + 3).startsWith(QLatin1String("--")))
            sz = std::clamp(args.at(renderBatchIndex + 3).toInt(), 128, 2048);
        QDir().mkpath(outDir);
        PbrPreviewGL preview;
        preview.resize(sz, sz);
        preview.setShape(PbrPreviewGL::Shape::Sphere);
        preview.setSyncTextureLoading(true);
        preview.setGroundEnabled(true);
        // --tonemap N: 0 ACES, 1 AgX, 2 Reinhard, 3 Linear, 4 GT7 (Physical)
        const int tonemapIndex = args.indexOf(QStringLiteral("--tonemap"));
        if (tonemapIndex >= 0 && tonemapIndex + 1 < args.size())
            preview.setTonemapOperator(args.at(tonemapIndex + 1).toInt());
        // --exposure EV, --glare F (physical glare at f/F), --no-bloom (no bloom or glare)
        const int exposureIndex = args.indexOf(QStringLiteral("--exposure"));
        if (exposureIndex >= 0 && exposureIndex + 1 < args.size())
            preview.setExposure(args.at(exposureIndex + 1).toFloat());
        const int glareIndex = args.indexOf(QStringLiteral("--glare"));
        if (glareIndex >= 0 && glareIndex + 1 < args.size())
            preview.setGlare(true, args.at(glareIndex + 1).toFloat());
        if (args.contains(QStringLiteral("--no-bloom")))
            preview.setBloom(false, 0.4f);
        if (args.contains(QStringLiteral("--no-ssao")))
            preview.setSsao(false, 0.5f);
        if (pathTraced) {
            preview.setPathTraced(true);
            preview.setPathTraceSettings(4, 48, 20.0f);
            preview.setTraceDenoiserMode(0);
        }
        QStringList files;
        QDirIterator it(inDir, {QStringLiteral("*.pbrmsrc")}, QDir::Files);
        while (it.hasNext()) files.append(it.next());
        files.sort(Qt::CaseInsensitive);
        int ok = 0;
        for (const QString& f : files) {
            Pbr::MaterialDocument doc;
            if (!TexturePacker::loadSourceFile(f, &doc, nullptr)) continue;
            preview.setMaterial(doc, QFileInfo(f).absolutePath());
            QImage img;
            if (pathTraced) {
                for (int s = 0; s < 32; ++s) img = preview.captureScreenshot();
            } else {
                img = preview.captureScreenshot();
            }
            const QString outPath = QDir(outDir).filePath(QFileInfo(f).completeBaseName() + QStringLiteral(".png"));
            if (!img.isNull() && img.save(outPath, "PNG")) ++ok;
        }
        std::fprintf(stdout, "RENDER_BATCH (%s): %d / %d rendered to %s\n",
            pathTraced ? "PathTraced" : "RealTime", ok, int(files.size()), outDir.toUtf8().constData());
        return ok == files.size() ? 0 : 1;
    }

    ProximityScrollBarController::install(&application);

    // Enable translucent rounded corners on every QMenu popup (avoids sharp square Windows DWM corners).
    class RoundedMenuFilter final : public QObject {
    public:
        explicit RoundedMenuFilter(QObject* parent) : QObject(parent) {}
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (event->type() == QEvent::Polish || event->type() == QEvent::Show) {
                if (auto* menu = qobject_cast<QMenu*>(watched)) {
                    if (!menu->testAttribute(Qt::WA_TranslucentBackground)) {
                        menu->setWindowFlags(menu->windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
                        menu->setAttribute(Qt::WA_TranslucentBackground, true);
                    }
                    if (event->type() == QEvent::Show) {
                        if (auto* parentMenu = qobject_cast<QMenu*>(menu->parentWidget())) {
                            const QRect pr = parentMenu->frameGeometry();
                            constexpr int kSubmenuGap = 3;
                            if (menu->x() > pr.left() && menu->x() <= pr.right() + kSubmenuGap) {
                                menu->move(pr.right() + 1 + kSubmenuGap, menu->y());
                            } else if (menu->x() < pr.left() && menu->x() + menu->width() >= pr.left() - kSubmenuGap) {
                                menu->move(pr.left() - menu->width() - kSubmenuGap, menu->y());
                            }
                        }
                    }
                }
            }
            return QObject::eventFilter(watched, event);
        }
    };
    application.installEventFilter(new RoundedMenuFilter(&application));

    QApplication::setEffectEnabled(Qt::UI_AnimateCombo, false);
    QApplication::setEffectEnabled(Qt::UI_AnimateMenu, false);
    QApplication::setEffectEnabled(Qt::UI_FadeMenu, false);
    QFile style(QStringLiteral(":/style.qss"));
    if (style.open(QIODevice::ReadOnly))
        application.setStyleSheet(QString::fromUtf8(style.readAll()));

    const QString profilePath = qEnvironmentVariable("PBRM_STARTUP_PROFILE");
    const bool profileStartup = !profilePath.isEmpty();
    QElapsedTimer startupTimer;
    auto logStartup = [&](const char* phase) {
        if (!profileStartup) return;
        const QString line = QStringLiteral("startup: %1 = %2 ms\n").arg(QLatin1String(phase)).arg(startupTimer.elapsed());
        QFile f(profilePath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
            f.write(line.toUtf8());
    };
    if (profileStartup) {
        QFile::remove(profilePath);
        startupTimer.start();
        logStartup("pre-MainWindow");
    }
    MainWindow window(nullptr, true);
    logStartup("MainWindow()");
    // Only a real path opens a document. Testing argv[1] against one specific
    // flag meant every other flag was handed to openFile as a filename.
    static const QStringList flagsTakingAValue{QStringLiteral("--ui-smoke")};
    QString startupFile;
    for (int i = 1; i < application.arguments().size(); ++i) {
        const QString argument = application.arguments().at(i);
        if (argument.startsWith(QStringLiteral("--"))) {
            if (flagsTakingAValue.contains(argument)) ++i; // its value is not a document
            continue;
        }
        startupFile = argument;
        break;
    }
#ifdef Q_OS_WIN
    // Cloak the Win32 window via DWMWA_CLOAK before showMaximized() so Windows never flashes
    // an un-painted white frame before Qt flushes the dark backing store.
    using DwmSetAttrFn = long(__stdcall*)(void*, unsigned long, const void*, unsigned long);
    auto dwmSetAttr = reinterpret_cast<DwmSetAttrFn>(
        QLibrary::resolve(QStringLiteral("dwmapi"), "DwmSetWindowAttribute"));
    void* winHwnd = reinterpret_cast<void*>(window.winId());
    if (dwmSetAttr && winHwnd) {
        const unsigned long cloakOn = 1ul;
        dwmSetAttr(winHwnd, 13ul /*DWMWA_CLOAK*/, &cloakOn, sizeof(cloakOn));
    }
#endif
    window.showMaximized();
#ifdef Q_OS_WIN
    // Flush the initial dark frame into Qt's backing store, then uncloak seamlessly.
    QApplication::processEvents();
    if (dwmSetAttr && winHwnd) {
        const unsigned long cloakOff = 0ul;
        dwmSetAttr(winHwnd, 13ul /*DWMWA_CLOAK*/, &cloakOff, sizeof(cloakOff));
    }
#endif
    logStartup("showMaximized()");
    // Restore tabs and build the active editor page after the first paint flushes
    // so the dark UI window appears immediately before thumbnails and the 3D viewport load.
    QTimer::singleShot(0, &window, [&window, startupFile, profileStartup, profilePath, startupTimer] {
        auto logPhase = [&](const char* phase) {
            if (!profileStartup) return;
            QFile f(profilePath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text))
                f.write(QStringLiteral("startup: %1 = %2 ms\n").arg(QLatin1String(phase)).arg(startupTimer.elapsed()).toUtf8());
        };
        logPhase("session-start");
        if (!startupFile.isEmpty()) window.openFile(startupFile);
        else window.restoreLastSession();
        logPhase("session-restored");
        window.ensureWorkspaceBuilt();
        logPhase("workspace-built");
    });
    const int smokeIndex = application.arguments().indexOf(QStringLiteral("--ui-smoke"));
    if (smokeIndex >= 0 && smokeIndex + 1 < application.arguments().size()) {
        const QString output = application.arguments().at(smokeIndex + 1);
        QTimer::singleShot(1800, &window, [&application, &window, output] {
            window.grab().save(output);
            const auto* preview = window.findChild<PbrPreviewGL*>();
            application.exit(preview && preview->rendererReady() ? 0 : 2);
        });
    }
    return application.exec();
}
