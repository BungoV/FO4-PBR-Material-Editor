#include "mainwindow.h"

#include "colorpicker.h"
#include "colorrampwidget.h"
#include "hotspoteditorwidget.h"
#include "disclosureicon.h"
#include "dragnumericedit.h"
#include "materialpreviewwidget.h"
#include "openpbrinputcard.h"
#include "previewenvironmentsettings.h"
#include "texturearchive.h"
#include "texturebrowserdialog.h"
#include "texturecache.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "wheelfocusguard.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QPointer>
#include <QThreadPool>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenuBar>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QSplitter>
#include <QUrl>
#include <QStackedWidget>
#include <QTabWidget>
#include <QStatusBar>
#include <QStandardPaths>
#include <QStringListModel>
#include <QToolButton>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>
#include "mainwindow_detail.h"
#include "normaltoao.h"

MainWindow::PageLayout MainWindow::createPage(const QString& title, const QString& description)
{
    auto* scroll = new QScrollArea(m_pages);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* host = new QWidget(scroll);
    auto* content = new QVBoxLayout(host);
    content->setContentsMargins(5, 5, 5, 9);
    content->setSpacing(6);
    auto* intro = new QFrame(host);
    intro->setObjectName(QStringLiteral("Card"));
    intro->setProperty("searchText", title + QStringLiteral(" ") + description);
    auto* introLayout = new QVBoxLayout(intro);
    introLayout->setContentsMargins(8, 4, 8, 4);
    auto* heading = new QLabel(title, intro);
    heading->setObjectName(QStringLiteral("SectionTitle"));
    auto* copy = new QLabel(description, intro);
    copy->setObjectName(QStringLiteral("Muted"));
    copy->setWordWrap(true);
    introLayout->addWidget(heading);
    if (m_advancedInterface) introLayout->addWidget(copy);
    else { intro->setToolTip(description); copy->deleteLater(); }
    content->addWidget(intro);
    scroll->setWidget(host);
    return {scroll, content, intro, introLayout};
}

QWidget* MainWindow::createOverviewPage()
{
    auto* tabs = new QTabWidget(m_pages);
    tabs->setObjectName(QStringLiteral("OverviewTabs"));
    tabs->addTab(createValidationPage(), tr("Validation"));
    tabs->addTab(createMaterialInfoPage(), tr("Material"));
    tabs->addTab(createOverridesPage(), tr("Authored Overrides"));
    return tabs;
}

QWidget* MainWindow::createHeaderPage()
{
    const Pbr::ShaderMode mode = m_document.shaderMode();
    const bool all = mode == Pbr::ShaderMode::AllFeatures;
    auto* tabs = new QTabWidget(m_pages);
    tabs->setObjectName(QStringLiteral("HeaderTabs"));

    auto page = createPage(tr("Material Header"), tr("Top-level shader family and render-pass flags written into the material header."));
    auto* shaderCard = new QFrame(page.page);
    shaderCard->setObjectName(QStringLiteral("Card"));
    shaderCard->setProperty("searchText", tr("header shader family surface mode standard hair eye glass water landscape"));
    auto* shaderForm = new QFormLayout(shaderCard);
    shaderForm->setContentsMargins(10, 8, 10, 8);
    shaderForm->setSpacing(6);
    auto* shaderCombo = new QComboBox(shaderCard);
    shaderCombo->addItems(Pbr::shaderModeNames());
    const int curIdx = shaderCombo->findText(Pbr::shaderModeName(m_document.shaderMode()));
    if (curIdx >= 0) shaderCombo->setCurrentIndex(curIdx);
    connect(shaderCombo, &QComboBox::currentTextChanged, this, [this](const QString& text) {
        const auto nextMode = Pbr::shaderModeFromName(text);
        if (nextMode == m_document.shaderMode()) return;
        applyDocumentChange(tr("Change Shader Family"), [this, nextMode] { m_document.setShaderMode(nextMode); });
        rebuildWorkspace(m_currentPage);
    });
    shaderForm->addRow(tr("Shader family"), shaderCombo);
    page.content->addWidget(shaderCard);

    QFrame* renderCard = addSettingsCard(page.content, QStringLiteral("Advanced/Rendering"), tr("Render pass flags"), {
        toggleField("receiveShadows", "Receive shadows", true, "Allows scene shadows to darken this material."),
        toggleField("castShadows", "Cast shadows", true, "Includes geometry using this material in shadow maps."),
        toggleField("receiveFog", "Receive fog", true, "Blends world distance and atmospheric fog over this material."),
        toggleField("receiveDecals", "Receive decals", true, "Allows projected decals (bullet holes, blood, scorch marks) on this surface."),
        toggleField("editorOnly", "Editor only", false, "Visible in editors and Creation Kit, skipped at runtime in-game (markers, triggers, helper geometry)."),
        toggleField("nonOccluder", "Non-occluder", false, "Prevents this mesh from acting as an occlusion blocker in-game (windows, grates, chain-link fences, foliage).")
    });
    if (auto* form = renderCard ? renderCard->findChild<QFormLayout*>() : nullptr) {
        const FieldSpec twoSidedField = toggleField("twoSided", "Two sided",
            m_document.thinWalled() || m_document.shaderMode() == Pbr::ShaderMode::HairSurface,
            "Renders both sides of thin geometry.");
        auto* lbl = new QLabel(twoSidedField.label, renderCard);
        lbl->setObjectName(QStringLiteral("Muted"));
        lbl->setToolTip(twoSidedField.tooltip);
        form->insertRow(0, lbl, createSettingEditor(QStringLiteral("Shading/Core"), twoSidedField));

        const FieldSpec depthTestField = toggleField("depthTest", "Depth test", true,
            "Rejects fragments hidden by existing scene depth.");
        auto* dtLbl = new QLabel(depthTestField.label, renderCard);
        dtLbl->setObjectName(QStringLiteral("Muted"));
        dtLbl->setToolTip(depthTestField.tooltip);
        form->addRow(dtLbl, createSettingEditor(QStringLiteral("Transparency/Depth"), depthTestField));

        const FieldSpec depthWriteField = toggleField("depthWrite", "Depth write", true,
            "Writes accepted pixels to the depth buffer.");
        auto* dwLbl = new QLabel(depthWriteField.label, renderCard);
        dwLbl->setObjectName(QStringLiteral("Muted"));
        dwLbl->setToolTip(depthWriteField.tooltip);
        form->addRow(dwLbl, createSettingEditor(QStringLiteral("Transparency/Depth"), depthWriteField));
    }
    if (mode == Pbr::ShaderMode::StandardSurface || all) {
        addSettingsCard(page.content, QStringLiteral("SurfaceResponse"), tr("Surface response"), {
            numberField("adhesion", "Adhesion", 1.0, 0.0, 1.0, 0.005, "Where runtime states (rain, dust, frost, blood) can settle: 1 = ordinary surface, 0 = sheds everything."),
            choiceField("shelterChannel", "Shelter vertex channel", "None", {"None", "Red", "Green", "Blue", "Alpha"}, "Vertex-color channel painted 1 where geometry shelters the surface (under awnings, inside collars).")
        });
    }
    page.content->addStretch();
    tabs->addTab(page.page, tr("General"));
    if (mode != Pbr::ShaderMode::LandscapeSurface)
        tabs->addTab(createUvMappingPage(), tr("UV Mapping"));
    if (mode == Pbr::ShaderMode::StandardSurface || mode == Pbr::ShaderMode::LandscapeSurface || all)
        tabs->addTab(createDecalsPage(), tr("Decals"));
    return tabs;
}

QWidget* MainWindow::createMaterialPage()
{
    const Pbr::ShaderMode mode = m_document.shaderMode();
    const bool all = mode == Pbr::ShaderMode::AllFeatures;
    const bool hasCustomShading = mode == Pbr::ShaderMode::GlassSurface || mode == Pbr::ShaderMode::WaterSurface
        || mode == Pbr::ShaderMode::UnlitEffect || all;
    const bool hasDistortion = mode == Pbr::ShaderMode::GlassSurface || mode == Pbr::ShaderMode::WaterSurface
        || mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect
        || mode == Pbr::ShaderMode::PhysicallyLitEffect || all;
    auto* tabs = new QTabWidget(m_pages);
    tabs->setObjectName(QStringLiteral("MaterialTabs"));
    if (hasCustomShading)
        tabs->addTab(createShadingPage(), tr("Shading"));
    if (hasDistortion)
        tabs->addTab(createTransparencyPage(), tr("Transparency"));
    return tabs;
}

QWidget* MainWindow::createGeometryGroupPage()
{
    const Pbr::ShaderMode mode = m_document.shaderMode();
    const bool all = mode == Pbr::ShaderMode::AllFeatures;
    auto* tabs = new QTabWidget(m_pages);
    tabs->setObjectName(QStringLiteral("GeometryTabs"));
    if (mode == Pbr::ShaderMode::StandardSurface || mode == Pbr::ShaderMode::LandscapeSurface || all)
        tabs->addTab(createGeometryPage(), tr("Height & Parallax"));
    if (mode == Pbr::ShaderMode::StandardSurface || all)
        tabs->addTab(createDecalsPage(), tr("Decals"));
    if (mode == Pbr::ShaderMode::StandardSurface || all)
        tabs->addTab(createDynamicNormalsPage(), tr("Dynamic Normals"));
    return tabs;
}

QWidget* MainWindow::createMaterialInfoPage()
{
    auto page = createPage(tr("Overview — %1").arg(Pbr::shaderModeName(m_document.shaderMode())), Pbr::shaderModeDescription(m_document.shaderMode()));
    {
        const QString legacySrc = m_document.setting(QStringLiteral("LegacySource"), QStringLiteral("file"), QString()).toString().trimmed();
        if (!legacySrc.isEmpty()) {
            auto* linkCard = new QFrame(page.page);
            linkCard->setObjectName(QStringLiteral("Card"));
            auto* lay = new QHBoxLayout(linkCard);
            lay->setContentsMargins(10, 7, 10, 7);
            lay->setSpacing(8);
            auto* lbl = new QLabel(tr("Linked Legacy Source"), linkCard);
            lbl->setObjectName(QStringLiteral("SectionTitle"));
            lay->addWidget(lbl);
            auto* pathEd = new QLineEdit(QDir::toNativeSeparators(legacySrc), linkCard);
            pathEd->setReadOnly(true);
            lay->addWidget(pathEd, 1);
            auto* openBtn = new QPushButton(tr("Open Source"), linkCard);
            openBtn->setToolTip(tr("Open the linked %1 in a tab.").arg(QFileInfo(legacySrc).fileName()));
            connect(openBtn, &QPushButton::clicked, this, [this, legacySrc] {
                if (QFileInfo::exists(legacySrc)) openLegacyBgsmTab(legacySrc);
                else QMessageBox::warning(this, tr("Missing Legacy Source"), tr("Could not find:\n%1").arg(QDir::toNativeSeparators(legacySrc)));
            });
            auto* regenAllBtn = new QPushButton(tr("Regenerate All from Source"), linkCard);
            regenAllBtn->setToolTip(tr("Re-derive all PBR inputs and settings from the linked legacy source using GARDEN OpenPBR math (undoable)."));
            connect(regenAllBtn, &QPushButton::clicked, this, [this] { regenerateFromLegacySource(); });
            lay->addWidget(openBtn);
            lay->addWidget(regenAllBtn);
            page.content->addWidget(linkCard);
        }
    }
    if (m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface) {
        addInfoCard(page.content, tr("Landscape workflow"),
            tr("Author terrain resources entirely in Landscape. LAND weights choose LTEX/TXST layers; texture arrays supply base color, normal/height, and RMAOS. Primary and Secondary UV are intentionally hidden."));
    } else {
        addInfoCard(page.content, tr("Authoring workflow"),
            tr("1. Author the base material in Primary UV.\n2. Optionally enable Secondary UV for overlays, detail, clearcoat, or independent animation.\n3. Tune the selected shader behavior.\n4. Open Validation before saving PBRM V5."));
    }
    if (m_document.shaderMode() == Pbr::ShaderMode::AllFeatures) {
        addInfoCard(page.content, tr("Advanced warning"),
            tr("This shader is for prototype and combination validation. Final assets should use the narrowest applicable shader to avoid expensive or invalid combinations."), true);
    }
    {
        qint64 totalFileBytes = 0;
        double vramMegabytes = 0;
        int textureCount = 0;
        QStringList outliers;
        const auto tally = [this, &totalFileBytes, &vramMegabytes, &textureCount, &outliers](const QString& setName, const QJsonObject& set) {
            for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
                const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
                if (!state.enabled || state.path.trimmed().isEmpty()) continue;
                const TextureImage::Diagnostics info = TextureImage::inspect(state.path, m_textureRoot);
                if (!info.valid) continue;
                ++textureCount;
                totalFileBytes += info.fileSize;
                const bool halfByte = info.format == QStringLiteral("BC1") || info.format == QStringLiteral("DXT1")
                    || info.format == QStringLiteral("BC4") || info.format == QStringLiteral("ATI1");
                const bool compressed = info.format.startsWith(QStringLiteral("BC"))
                    || info.format.startsWith(QStringLiteral("DXT")) || info.format.startsWith(QStringLiteral("ATI"));
                const double bytesPerTexel = halfByte ? .5 : (compressed ? 1.0 : 4.0);
                vramMegabytes += double(info.width) * info.height * bytesPerTexel * (info.mipLevels > 1 ? 4.0 / 3.0 : 1.0) / (1024.0 * 1024.0);
                if (qMax(info.width, info.height) > 2048)
                    outliers << tr("%1/%2 is %3×%4").arg(setName, it.key()).arg(info.width).arg(info.height);
                if (!compressed)
                    outliers << tr("%1/%2 is uncompressed").arg(setName, it.key());
            }
        };
        for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")})
            tally(set, m_document.textureSet(set));
        const QJsonObject resources = m_document.toJson().value(QStringLiteral("resources")).toObject();
        for (auto it = resources.constBegin(); it != resources.constEnd(); ++it)
            tally(it.key(), it.value().toObject());
        if (textureCount > 0) {
            QStringList lines;
            lines << tr("%1 resolved texture(s) · %2 MiB on disk · ~%3 MiB VRAM with mips")
                .arg(textureCount).arg(double(totalFileBytes) / (1024.0 * 1024.0), 0, 'f', 1).arg(vramMegabytes, 0, 'f', 1);
            if (!outliers.isEmpty()) lines << outliers.join(QStringLiteral("\n"));
            addInfoCard(page.content, tr("Texture budget"), lines.join(QStringLiteral("\n")), !outliers.isEmpty());
        }
    }
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createOverridesPage()
{
    auto page = createPage(tr("Authored Overrides"),
        tr("Shows only values stored by this material that differ from the implicit new-material defaults."));
    QStringList general;
    if (m_document.shaderMode() != Pbr::ShaderMode::StandardSurface)
        general.append(tr("Shader: %1").arg(Pbr::shaderModeName(m_document.shaderMode())));
    if (m_document.secondaryUvEnabled()) general.append(tr("Secondary UV: enabled"));
    if (m_document.tertiaryUvEnabled()) general.append(tr("Tertiary UV: enabled"));
    if (m_document.thinWalled()) general.append(tr("Geometry thin-walled: enabled"));
    if (!general.isEmpty()) addInfoCard(page.content, tr("Material"), general.join(QStringLiteral("\n")));

    const auto addTextureOverrides = [this, &page](const QString& title, const QJsonObject& set) {
        QStringList lines;
        for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
            const Pbr::TextureSlotState state = Pbr::TextureSlotState::fromJson(it.value().toObject());
            QString detail = state.enabled ? tr("enabled") : tr("disabled");
            detail += state.path.trimmed().isEmpty() ? tr(", constants") : tr(", %1").arg(state.path);
            if (!state.values.isEmpty()) detail += tr(", %1 authored value(s)").arg(state.values.size());
            lines.append(QStringLiteral("%1 — %2").arg(it.key(), detail));
        }
        if (!lines.isEmpty()) addInfoCard(page.content, title, lines.join(QStringLiteral("\n")));
    };
    addTextureOverrides(tr("Primary UV"), m_document.textureSet(QStringLiteral("UV0")));
    addTextureOverrides(tr("Secondary UV"), m_document.textureSet(QStringLiteral("UV1")));
    addTextureOverrides(tr("Tertiary UV"), m_document.textureSet(QStringLiteral("UV2")));
    const QJsonObject resources = m_document.toJson().value(QStringLiteral("resources")).toObject();
    for (auto it = resources.constBegin(); it != resources.constEnd(); ++it)
        addTextureOverrides(tr("Resource: %1").arg(it.key()), it.value().toObject());

    QStringList settings;
    const QJsonObject groups = m_document.toJson().value(QStringLiteral("settings")).toObject();
    for (auto group = groups.constBegin(); group != groups.constEnd(); ++group) {
        const QJsonObject values = group.value().toObject();
        for (auto value = values.constBegin(); value != values.constEnd(); ++value)
            settings.append(QStringLiteral("%1 / %2 = %3").arg(group.key(), value.key(), value.value().toVariant().toString()));
    }
    if (!settings.isEmpty()) addInfoCard(page.content, tr("Settings"), settings.join(QStringLiteral("\n")));

    if (general.isEmpty() && m_document.textureSet(QStringLiteral("UV0")).isEmpty()
        && m_document.textureSet(QStringLiteral("UV1")).isEmpty() && resources.isEmpty() && settings.isEmpty())
        addInfoCard(page.content, tr("No authored overrides"), tr("This material currently matches the implicit new-material defaults."));
    page.content->addStretch();
    return page.page;
}

void MainWindow::addInfoCard(QVBoxLayout* layout, const QString& title, const QString& text, bool warning)
{
    auto* card = new QFrame(layout->parentWidget());
    card->setObjectName(QStringLiteral("Card"));
    card->setProperty("searchText", title + QStringLiteral(" ") + text);
    if (warning) card->setStyleSheet(QStringLiteral("QFrame#Card { border-color:#9a6d2c; background:#392f24; }"));
    auto* outer = new QVBoxLayout(card);
    outer->setContentsMargins(8, 5, 8, 5);
    auto* heading = new QLabel(title, card);
    heading->setObjectName(QStringLiteral("SectionTitle"));
    auto* copy = new QLabel(text, card);
    copy->setObjectName(QStringLiteral("Muted"));
    copy->setWordWrap(true);
    outer->addWidget(heading);
    outer->addWidget(copy);
    layout->addWidget(card);
}

QWidget* MainWindow::createUvPage(const QString& uvSet)
{
    const bool tertiary = uvSet == QStringLiteral("UV2");
    const bool secondary = uvSet == QStringLiteral("UV1") || tertiary;
    const QString layerName = tertiary ? tr("Tertiary") : tr("Secondary");
    const QString pageTitle = tertiary ? tr("Tertiary UV Textures")
        : (secondary ? tr("Secondary UV Textures") : tr("Primary UV Textures"));
    auto page = createPage(pageTitle,
        secondary ? tr("Optional independently transformed material layer. Every texture input can be enabled, collapsed, inspected, and assigned a constant fallback.")
                  : tr("Base material layer. Texture sockets live here; feature pages contain only algorithms and behavior."));
    const bool layerEnabled = tertiary ? m_document.tertiaryUvEnabled() : m_document.secondaryUvEnabled();
    if (secondary && !layerEnabled)
        addInfoCard(page.content, tr("%1 UV is inactive").arg(layerName), tr("You can author this layer while it is disabled. Toggle %1 UV on above to include it in the material.").arg(layerName), true);
    page.content->removeWidget(page.header);
    delete page.header;
    auto* bulkActions = new QFrame(page.page);
    bulkActions->setObjectName(QStringLiteral("Card"));
    bulkActions->setProperty("searchText", tr("copy paste reset UV layer texture overrides expand collapse all"));
    auto* bulkRow = new QHBoxLayout(bulkActions);
    bulkRow->setContentsMargins(8, 5, 5, 5);
    if (secondary) {
        auto* layerToggle = new QToolButton(bulkActions);
        layerToggle->setObjectName(QStringLiteral("InputToggle"));
        layerToggle->setCheckable(true);
        layerToggle->setChecked(layerEnabled);
        layerToggle->setFixedSize(26, 26);
        layerToggle->setToolTip(tr("Enable or disable %1 UV layer.").arg(layerName));
        connect(layerToggle, &QToolButton::toggled, this, [this, tertiary, layerName, pageTitle](bool checked) {
            applyDocumentChange(tr("Toggle %1 UV").arg(layerName), [this, tertiary, checked] {
                if (tertiary) m_document.setTertiaryUvEnabled(checked);
                else m_document.setSecondaryUvEnabled(checked);
            });
            updateWindowTitle();
            QTimer::singleShot(0, this, [this, pageTitle] { rebuildWorkspace(pageTitle); });
        });
        bulkRow->addWidget(layerToggle);
    }
    auto* bulkLabel = new QLabel(pageTitle, bulkActions);
    bulkLabel->setObjectName(QStringLiteral("SectionTitle"));
    auto* uvBadge = new QLabel(tertiary ? tr("UV2") : (secondary ? tr("UV1") : tr("UV0")), bulkActions);
    uvBadge->setObjectName(QStringLiteral("PathBadge"));
    uvBadge->setToolTip(tertiary ? tr("Independent third layer; its mesh coordinate source is chosen in UV Mapping.")
        : (secondary ? tr("TEXCOORD1") : tr("TEXCOORD0")));
    auto* enabledOnly = new QCheckBox(tr("Enabled only"), bulkActions);
    enabledOnly->setProperty("inspectOnly", true);
    enabledOnly->setToolTip(tr("Hide disabled texture inputs without deleting their settings."));
    auto* bulkMenuButton = new QToolButton(bulkActions);
    bulkMenuButton->setObjectName(QStringLiteral("CardMenuButton"));
    bulkMenuButton->setFixedSize(26, 26);
    bulkMenuButton->setText(QStringLiteral("…"));
    bulkMenuButton->setToolTip(tr("Bulk texture-input actions."));
    auto* bulkMenu = new QMenu(bulkMenuButton);
    auto* useTextureChannels = bulkMenu->addAction(tr("Use Available Texture Channels"));
    auto* useConstantChannels = bulkMenu->addAction(tr("Enable All Constant Overrides"));
    bulkMenu->addSeparator();
    auto* expandAll = bulkMenu->addAction(tr("Expand All"));
    auto* collapseAll = bulkMenu->addAction(tr("Collapse All"));
    bulkMenu->addSeparator();
    bulkMenu->addAction(tr("Compile / Auto-Pack to v7 .pbrm…"), this, &MainWindow::showCompileDialog);
    bulkMenu->addAction(tr("Decompile / Unpack to .pbrmsrc…"), this, &MainWindow::decompileToSourceDialog);
    bulkMenu->addSeparator();
    bulkMenu->addAction(tr("Copy Layer"), this, [this, uvSet] { copyUvLayer(uvSet); });
    bulkMenu->addAction(tr("Paste Layer"), this, [this, uvSet] { pasteUvLayer(uvSet); });
    bulkMenu->addAction(tr("Reset Layer"), this, [this, uvSet] { resetUvLayer(uvSet); });
    connect(bulkMenuButton, &QToolButton::clicked, bulkMenuButton, [bulkMenuButton, bulkMenu] {
        bulkMenu->exec(bulkMenuButton->mapToGlobal(QPoint(0, bulkMenuButton->height())));
    });
    bulkRow->addWidget(bulkLabel);
    bulkRow->addWidget(uvBadge);
    bulkRow->addStretch();
    bulkRow->addWidget(enabledOnly);
    bulkRow->addWidget(bulkMenuButton);
    page.content->insertWidget(0, bulkActions);

    // Live Source 2-style compiled v7 output summary strip on UV0 (computed asynchronously off the GUI thread).
    if (!secondary) {
        auto* packStrip = new QFrame(page.page);
        packStrip->setObjectName(QStringLiteral("Card"));
        auto* stripRow = new QHBoxLayout(packStrip);
        stripRow->setContentsMargins(8, 4, 5, 4);
        stripRow->setSpacing(6);
        auto* stripLabel = new QLabel(packStrip);
        stripLabel->setObjectName(QStringLiteral("Muted"));
        stripLabel->setWordWrap(true);
        stripRow->addWidget(stripLabel, 1);
        packStrip->hide();
        page.content->insertWidget(1, packStrip);

        const Pbr::MaterialDocument docSnap = m_document;
        const QString texRootSnap = m_textureRoot;
        QPointer<QFrame> stripPtr(packStrip);
        QPointer<QLabel> labelPtr(stripLabel);
        QThreadPool::globalInstance()->start([docSnap, texRootSnap, stripPtr, labelPtr]() {
            qint64 beforeBytes = 0;
            const auto packInputs = TexturePacker::extractInputsFromDocument(docSnap, texRootSnap, &beforeBytes);
            if (packInputs.isEmpty()) return;
            TexturePacker::PackOptions previewOpts;
            const QFileInfo fi(docSnap.fileName());
            previewOpts.baseName = fi.completeBaseName().isEmpty() ? QStringLiteral("Material") : fi.completeBaseName();
            previewOpts.opaqueBaseColor = docSnap.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
            previewOpts.foldConstantChannels = false;
            const TexturePacker::PackPlan plan = TexturePacker::planPack(packInputs, previewOpts);
            if (plan.outputs.isEmpty()) return;
            QStringList parts;
            for (const auto& o : plan.outputs)
                parts.append(QStringLiteral("%1 (%2)").arg(o.fileName, TexturePacker::formatLabel(o.format)));
            const double afterMib = double(plan.afterBytes) / (1024.0 * 1024.0);
            const QString summary = QObject::tr("Compiled v7: %1 - %2 MiB")
                .arg(parts.join(QStringLiteral(" - "))).arg(afterMib, 0, 'f', 1);
            QMetaObject::invokeMethod(stripPtr, [stripPtr, labelPtr, summary]() {
                if (!stripPtr || !labelPtr) return;
                labelPtr->setText(summary);
                stripPtr->show();
            }, Qt::QueuedConnection);
        });
    }
    bulkActions->setContextMenuPolicy(Qt::CustomContextMenu);
    bulkActions->setToolTip(tr("Right-click for Copy Layer, Paste Layer, and Reset Layer."));
    connect(bulkActions, &QWidget::customContextMenuRequested, this, [this, bulkActions, uvSet](const QPoint& position) {
        QMenu menu(bulkActions);
        menu.addAction(tr("Copy Layer"), this, [this, uvSet] { copyUvLayer(uvSet); });
        auto* pasteAct = menu.addAction(tr("Paste Layer"), this, [this, uvSet] { pasteUvLayer(uvSet); });
        pasteAct->setEnabled(!isCompiledReadOnly());
        menu.addSeparator();
        auto* resetAct = menu.addAction(tr("Reset Layer"), this, [this, uvSet] { resetUvLayer(uvSet); });
        resetAct->setEnabled(!isCompiledReadOnly());
        menu.exec(bulkActions->mapToGlobal(position));
    });

    // Coordinate transforms and controller binding live on the dedicated UV Mapping page.
    // On Primary, Secondary, and Tertiary UV (Standard / AllFeatures), render Valve Source 2-style 1-card-per-input OpenPBR cards!
    const bool usePerInputOpenPbr = (m_document.shaderMode() == Pbr::ShaderMode::StandardSurface || m_document.shaderMode() == Pbr::ShaderMode::AllFeatures);
    if (usePerInputOpenPbr) {
        const QString prefix = tertiary ? QStringLiteral("tertiary") : (secondary ? QStringLiteral("secondary") : QStringLiteral("primary"));
        const auto sk = [prefix](const char* suffix) { return prefix + QString::fromLatin1(suffix); };
        const bool isSrcFile = m_document.fileName().endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
        QVector<OpenPbrInputSpec> allSpecs{
            // Base
            {QStringLiteral("base_color"), tr("Base Color"), tr("sRGB albedo color"), QStringLiteral("BC"), QColor(74, 126, 179),
                sk("BaseColor"), {}, QStringLiteral("base_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), !secondary},
            {QStringLiteral("geometry_opacity"), tr("Geometry Opacity"), tr("Linear opacity / alpha mask [0..1]"), QStringLiteral("OP"), QColor(108, 128, 140),
                sk("BaseColor"), QStringLiteral("swapA"), QStringLiteral("geometry_opacity_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("base_metalness"), tr("Base Metalness"), tr("Linear scalar [0..1]"), QStringLiteral("M"), QColor(115, 130, 148),
                sk("Rmaos"), QStringLiteral("swapG"), QStringLiteral("base_metalness_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), !secondary},
            {QStringLiteral("base_weight"), tr("Base Weight"), tr("Linear diffuse / base scale [0..1]"), QStringLiteral("BW"), QColor(78, 118, 162),
                sk("BaseExtras"), QStringLiteral("swapR"), QStringLiteral("base_weight_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("base_diffuse_roughness"), tr("Diffuse Roughness"), tr("Linear Oren-Nayar diffuse roughness [0..1]"), QStringLiteral("DR"), QColor(88, 124, 144),
                sk("BaseExtras"), QStringLiteral("swapG"), QStringLiteral("base_diffuse_roughness_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Specular
            {QStringLiteral("specular_roughness"), tr("Specular Roughness"), tr("Linear microsurface roughness [0..1]"), QStringLiteral("R"), QColor(96, 142, 118),
                sk("Rmaos"), QStringLiteral("swapR"), QStringLiteral("specular_roughness_override"), false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), !secondary},
            {QStringLiteral("specular_weight"), tr("Specular Weight"), tr("Linear dielectric specular scale [0..1]"), QStringLiteral("SW"), QColor(102, 132, 152),
                sk("Rmaos"), QStringLiteral("swapA"), QStringLiteral("specular_weight_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("specular_color"), tr("Specular Color"), tr("sRGB dielectric Fresnel tint"), QStringLiteral("SC"), QColor(120, 136, 168),
                sk("SpecularColor"), {}, QStringLiteral("specular_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("specular_ior"), tr("Specular IOR"), tr("Linear index of refraction [1.0..3.0]"), QStringLiteral("SI"), QColor(114, 130, 162),
                sk("SpecularColor"), QStringLiteral("swapA"), QStringLiteral("specular_ior_override"), false, false, 1.5, 1.0, 3.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Geometry & Surface
            {QStringLiteral("geometry_normal"), tr("Geometry Normal"), tr("Tangent-space RG normal"), QStringLiteral("N"), QColor(112, 108, 186),
                sk("Normal"), {}, QStringLiteral("geometry_normal_override"), true, true, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#8080FF"), !secondary},
            {QStringLiteral("ambient_occlusion"), tr("Ambient Occlusion"), tr("Linear indirect occlusion [0..1]"), QStringLiteral("AO"), QColor(96, 118, 104),
                sk("Rmaos"), QStringLiteral("swapB"), QStringLiteral("ambient_occlusion_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), !secondary},
            {QStringLiteral("geometry_height"), tr("Geometry Height"), tr("Linear height / parallax [0..1]"), QStringLiteral("H"), QColor(124, 118, 146),
                sk("Normal"), QStringLiteral("swapB"), QStringLiteral("geometry_height_override"), false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("curvature"), tr("Curvature"), tr("Linear signed curvature [0..1]"), QStringLiteral("CV"), QColor(120, 116, 132),
                sk("Normal"), QStringLiteral("swapA"), {}, false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("porosity"), tr("Porosity"), tr("Linear fluid absorption [0..1]"), QStringLiteral("PO"), QColor(108, 122, 134),
                sk("Rmaos"), QStringLiteral("swapA"), QStringLiteral("porosity_override"), false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Coat
            {QStringLiteral("coat_weight"), tr("Coat Weight"), tr("Linear clearcoat weight [0..1]"), QStringLiteral("CW"), QColor(92, 138, 168),
                sk("Coat"), QStringLiteral("swapA"), QStringLiteral("coat_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("coat_color"), tr("Coat Color"), tr("sRGB clearcoat absorption tint"), QStringLiteral("CC"), QColor(96, 142, 174),
                sk("CoatColor"), {}, QStringLiteral("coat_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("coat_roughness"), tr("Coat Roughness"), tr("Linear clearcoat roughness [0..1]"), QStringLiteral("CR"), QColor(92, 132, 152),
                sk("Coat"), QStringLiteral("swapB"), QStringLiteral("coat_roughness_override"), false, false, 0.1, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("coat_roughness_anisotropy"), tr("Coat Anisotropy"), tr("Linear clearcoat roughness anisotropy [0..1]"), QStringLiteral("CA"), QColor(90, 128, 156),
                sk("CoatParams"), QStringLiteral("swapB"), QStringLiteral("coat_roughness_anisotropy_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("coat_ior"), tr("Coat IOR"), tr("Linear clearcoat index of refraction [1.0..3.0]"), QStringLiteral("CI"), QColor(88, 126, 158),
                sk("CoatParams"), QStringLiteral("swapR"), QStringLiteral("coat_ior_override"), false, false, 1.6, 1.0, 3.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("coat_darkening"), tr("Coat Darkening"), tr("Linear clearcoat internal reflection darkening [0..1]"), QStringLiteral("CD"), QColor(84, 120, 148),
                sk("CoatParams"), QStringLiteral("swapG"), QStringLiteral("coat_darkening_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("geometry_coat_normal"), tr("Geometry Coat Normal"), tr("Tangent-space RG coat normal"), QStringLiteral("CN"), QColor(112, 112, 178),
                sk("Coat"), {}, QStringLiteral("geometry_coat_normal_override"), true, true, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#8080FF"), false},
            // Transmission
            {QStringLiteral("transmission_weight"), tr("Transmission Weight"), tr("Linear glass / dielectric refraction weight [0..1]"), QStringLiteral("TW"), QColor(86, 152, 172),
                sk("Transmission"), QStringLiteral("swapA"), QStringLiteral("transmission_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("transmission_color"), tr("Transmission Color"), tr("sRGB transmitted / Beer-Lambert tint color"), QStringLiteral("TC"), QColor(92, 158, 178),
                sk("Transmission"), {}, QStringLiteral("transmission_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("transmission_depth"), tr("Transmission Depth"), tr("Linear absorption distance (0 = thin tint)"), QStringLiteral("TD"), QColor(82, 144, 166),
                sk("TransmissionParams"), QStringLiteral("swapR"), QStringLiteral("transmission_depth_override"), false, false, 0.0, 0.0, 100.0, 0.01, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("transmission_scatter"), tr("Transmission Scatter"), tr("sRGB volumetric interior scatter color"), QStringLiteral("TS"), QColor(84, 140, 162),
                sk("TransmissionScatter"), {}, QStringLiteral("transmission_scatter_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#000000"), false},
            {QStringLiteral("transmission_scatter_anisotropy"), tr("Transmission Scatter Anisotropy"), tr("Linear scatter phase anisotropy [-1..1]"), QStringLiteral("TSA"), QColor(78, 134, 156),
                sk("TransmissionParams"), QStringLiteral("swapG"), QStringLiteral("transmission_scatter_anisotropy_override"), false, false, 0.0, -1.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Emission
            {QStringLiteral("emission_color"), tr("Emission Color"), tr("sRGB emitted color"), QStringLiteral("EC"), QColor(196, 128, 66),
                sk("Emissive"), {}, QStringLiteral("emission_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#000000"), false},
            {QStringLiteral("emission_luminance"), tr("Emission Luminance"), tr("Linear emitted intensity (nits / scale)"), QStringLiteral("EL"), QColor(192, 124, 64),
                sk("EmissiveParams"), QStringLiteral("swapR"), QStringLiteral("emission_luminance_override"), false, false, 100.0, 0.0, 10000.0, 1.0, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("emission_mask"), tr("Emission Mask"), tr("Linear emission mask [0..1]"), QStringLiteral("EM"), QColor(186, 118, 62),
                sk("Emissive"), QStringLiteral("swapA"), QStringLiteral("emission_mask_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Subsurface
            {QStringLiteral("subsurface_color"), tr("Subsurface Color"), tr("sRGB subsurface scatter color"), QStringLiteral("SSC"), QColor(188, 96, 92),
                sk("Subsurface"), {}, QStringLiteral("subsurface_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("subsurface_weight"), tr("Subsurface Weight"), tr("Linear subsurface blend [0..1]"), QStringLiteral("SSW"), QColor(178, 88, 86),
                sk("Subsurface"), QStringLiteral("swapA"), QStringLiteral("subsurface_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("subsurface_scale"), tr("Subsurface Radius Scale"), tr("Linear scatter radius multiplier"), QStringLiteral("SSS"), QColor(172, 86, 92),
                sk("SubsurfaceParams"), QStringLiteral("swapA"), QStringLiteral("subsurface_scale_override"), false, false, 1.0, 0.0, 100.0, 0.01, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("subsurface_radius"), tr("Subsurface Radius"), tr("Linear mean free path"), QStringLiteral("SSR"), QColor(168, 86, 98),
                sk("SubsurfaceParams"), QStringLiteral("swapR"), QStringLiteral("subsurface_radius_override"), false, false, 1.0, 0.0, 100.0, 0.01, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("subsurface_thickness"), tr("Subsurface Thickness"), tr("Linear normalized thickness [0..1]"), QStringLiteral("SST"), QColor(164, 84, 96),
                sk("SubsurfaceParams"), QStringLiteral("swapG"), QStringLiteral("subsurface_thickness_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("subsurface_scatter_anisotropy"), tr("Subsurface Scatter Anisotropy"), tr("Scatter anisotropy [-1..1]"), QStringLiteral("SSA"), QColor(158, 82, 96),
                sk("SubsurfaceParams"), QStringLiteral("swapB"), QStringLiteral("subsurface_scatter_anisotropy_override"), false, false, 0.0, -1.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Surface Effects
            {QStringLiteral("fuzz_weight"), tr("Fuzz Weight"), tr("Linear sheen / fuzz weight [0..1]"), QStringLiteral("FW"), QColor(148, 114, 152),
                sk("SurfaceEffects"), QStringLiteral("swapR"), QStringLiteral("fuzz_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("fuzz_color"), tr("Fuzz Color"), tr("sRGB sheen / fuzz tint color"), QStringLiteral("FC"), QColor(154, 120, 158),
                sk("FuzzColor"), {}, QStringLiteral("fuzz_color_override"), true, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("fuzz_roughness"), tr("Fuzz Roughness"), tr("Linear sheen / fuzz roughness [0..1]"), QStringLiteral("FR"), QColor(142, 108, 146),
                sk("FuzzColor"), QStringLiteral("swapA"), QStringLiteral("fuzz_roughness_override"), false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("glints_weight"), tr("Glints Weight"), tr("Linear micro-glints weight [0..1]"), QStringLiteral("GW"), QColor(162, 134, 92),
                sk("SurfaceEffects"), QStringLiteral("swapG"), QStringLiteral("glints_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("thin_film_thickness"), tr("Thin Film Thickness"), tr("Linear film thickness (um)"), QStringLiteral("TFT"), QColor(94, 146, 156),
                sk("SurfaceEffects"), QStringLiteral("swapB"), QStringLiteral("thin_film_thickness_override"), false, false, 0.5, 0.0, 3.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("thin_film_weight"), tr("Thin Film Weight"), tr("Linear iridescence weight [0..1]"), QStringLiteral("TFW"), QColor(88, 138, 152),
                sk("SurfaceEffects"), QStringLiteral("swapA"), QStringLiteral("thin_film_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("thin_film_ior"), tr("Thin Film IOR"), tr("Linear iridescence film IOR [1.0..3.0]"), QStringLiteral("TFI"), QColor(84, 132, 148),
                sk("ThinFilmParams"), QStringLiteral("swapR"), QStringLiteral("thin_film_ior_override"), false, false, 1.4, 1.0, 3.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("retroreflection_weight"), tr("Retroreflection Weight"), tr("Linear retroreflection weight [0..1]"), QStringLiteral("RRW"), QColor(156, 146, 94),
                sk("Retroreflection"), QStringLiteral("swapR"), QStringLiteral("retroreflection_weight_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("retroreflection_roughness"), tr("Retroreflection Roughness"), tr("Linear retroreflection lobe roughness [0..1]"), QStringLiteral("RRR"), QColor(148, 138, 88),
                sk("Retroreflection"), QStringLiteral("swapG"), QStringLiteral("retroreflection_roughness_override"), false, false, 0.25, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Anisotropy & Extra Normals
            {QStringLiteral("specular_roughness_anisotropy"), tr("Specular Anisotropy"), tr("Linear anisotropy strength [0..1]"), QStringLiteral("AN"), QColor(106, 138, 158),
                sk("Anisotropy"), QStringLiteral("swapR"), QStringLiteral("specular_roughness_anisotropy_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("geometry_tangent"), tr("Geometry Tangent"), tr("Linear tangent rotation [0..1]"), QStringLiteral("GT"), QColor(100, 130, 152),
                sk("Anisotropy"), QStringLiteral("swapG"), QStringLiteral("geometry_tangent_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("bent_normal"), tr("Bent Normal"), tr("Tangent-space RG bent normal"), QStringLiteral("BN"), QColor(108, 108, 174),
                sk("BentNormal"), {}, {}, true, true, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#8080FF"), false},
            {QStringLiteral("detail_normal"), tr("Detail Normal"), tr("Tangent-space RG detail normal"), QStringLiteral("DN"), QColor(118, 114, 182),
                sk("DetailNormal"), {}, {}, true, true, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#8080FF"), false},
            {QStringLiteral("detail_normal_mask"), tr("Detail Normal Mask"), tr("Linear detail normal blend mask [0..1]"), QStringLiteral("DNM"), QColor(112, 108, 176),
                sk("DetailNormal"), QStringLiteral("swapA"), QStringLiteral("detail_normal_mask_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("dynamic_normal"), tr("Dynamic Normal"), tr("Tangent-space RG animated / expression normal"), QStringLiteral("DYN"), QColor(126, 114, 190),
                sk("DynamicNormal"), {}, {}, true, true, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#8080FF"), false},
            {QStringLiteral("distortion"), tr("Distortion"), tr("Linear RG refraction / heat-haze offset field"), QStringLiteral("DIST"), QColor(94, 142, 166),
                sk("Distortion"), {}, {}, true, true, 0.0, 0.0, 2.0, 0.005, QStringLiteral("#8080FF"), false},
            {QStringLiteral("fresnel_rim_mask"), tr("Fresnel Rim"), tr("Linear mask for view-angle rim / center gradient effects"), QStringLiteral("RIM"), QColor(96, 134, 188),
                sk("FresnelRim"), QStringLiteral("swapR"), QStringLiteral("fresnel_rim_mask_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Foliage Wind Animation (Source 2-style vertex-displacement weight masks -> packs into BC4/BC5/BC7)
            {QStringLiteral("foliage_sway"), tr("Foliage Sway"), tr("Linear trunk/canopy wind sway weight [0..1]"), QStringLiteral("FSW"), QColor(98, 152, 92),
                sk("FoliageAnim"), QStringLiteral("swapR"), QStringLiteral("foliage_sway_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("foliage_branch"), tr("Foliage Branch Bend"), tr("Linear secondary branch bend weight [0..1]"), QStringLiteral("FBR"), QColor(90, 142, 86),
                sk("FoliageAnim"), QStringLiteral("swapG"), QStringLiteral("foliage_branch_override"), false, false, 0.5, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("foliage_flutter"), tr("Foliage Flutter"), tr("Linear high-frequency leaf/edge flutter weight [0..1]"), QStringLiteral("FFL"), QColor(108, 162, 98),
                sk("FoliageAnim"), QStringLiteral("swapB"), QStringLiteral("foliage_flutter_override"), false, false, 1.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("foliage_phase"), tr("Foliage Phase"), tr("Linear per-leaf/frond oscillation phase offset [0..1]"), QStringLiteral("FPH"), QColor(84, 134, 96),
                sk("FoliageAnim"), QStringLiteral("swapA"), QStringLiteral("foliage_phase_override"), false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Tint Masks 1..4 (individual scalar masks -> auto-packed into BC4/BC5/BC7)
            {QStringLiteral("tint_mask_1"), tr("Tint Mask 1"), tr("Linear tint mask channel 1 [0..1]"), QStringLiteral("TM1"), QColor(168, 92, 92),
                sk("TintMask"), QStringLiteral("swapR"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("tint_mask_2"), tr("Tint Mask 2"), tr("Linear tint mask channel 2 [0..1]"), QStringLiteral("TM2"), QColor(96, 156, 104),
                sk("TintMask"), QStringLiteral("swapG"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("tint_mask_3"), tr("Tint Mask 3"), tr("Linear tint mask channel 3 [0..1]"), QStringLiteral("TM3"), QColor(92, 126, 178),
                sk("TintMask"), QStringLiteral("swapB"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("tint_mask_4"), tr("Tint Mask 4"), tr("Linear tint mask channel 4 [0..1]"), QStringLiteral("TM4"), QColor(152, 116, 168),
                sk("TintMask"), QStringLiteral("swapA"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            // Surface State Masks 1..4 (optional FO4CS runtime extension)
            {QStringLiteral("surface_state_mask_1"), tr("Surface State Mask 1"), tr("Linear runtime state mask 1 [0..1]"), QStringLiteral("SM1"), QColor(134, 118, 96),
                sk("SurfaceStateMasks"), QStringLiteral("swapR"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("surface_state_mask_2"), tr("Surface State Mask 2"), tr("Linear runtime state mask 2 [0..1]"), QStringLiteral("SM2"), QColor(126, 112, 94),
                sk("SurfaceStateMasks"), QStringLiteral("swapG"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("surface_state_mask_3"), tr("Surface State Mask 3"), tr("Linear runtime state mask 3 [0..1]"), QStringLiteral("SM3"), QColor(118, 108, 92),
                sk("SurfaceStateMasks"), QStringLiteral("swapB"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
            {QStringLiteral("surface_state_mask_4"), tr("Surface State Mask 4"), tr("Linear runtime state mask 4 [0..1]"), QStringLiteral("SM4"), QColor(110, 104, 90),
                sk("SurfaceStateMasks"), QStringLiteral("swapA"), {}, false, false, 0.0, 0.0, 1.0, 0.005, QStringLiteral("#FFFFFF"), false},
        };

        // Append any user-defined Custom Texture inputs authored on this UV layer.
        {
            const QString customPrefix = prefix + QStringLiteral("Custom_");
            const QJsonObject setObj = m_document.textureSet(uvSet);
            QStringList customKeys;
            for (auto it = setObj.constBegin(); it != setObj.constEnd(); ++it) {
                if (it.key().startsWith(customPrefix)) customKeys.append(it.key());
            }
            customKeys.sort(Qt::CaseInsensitive);
            for (const QString& slotKey : customKeys) {
                const QJsonObject vals = setObj.value(slotKey).toObject().value(QStringLiteral("values")).toObject();
                const QString rawName = vals.value(QStringLiteral("custom_name")).toString(slotKey.mid(customPrefix.size()));
                const QString typeStr = vals.value(QStringLiteral("custom_type")).toString(QStringLiteral("Scalar / Mask (1ch Linear — BC4)"));
                const bool isColorType = typeStr.contains(QLatin1String("Color")) || typeStr.contains(QLatin1String("Normal")) || typeStr.contains(QLatin1String("Data"));
                const bool isNormalType = typeStr.contains(QLatin1String("Normal"));
                const QString defHex = isNormalType ? QStringLiteral("#8080FF") : QStringLiteral("#FFFFFF");
                allSpecs.append({
                    QStringLiteral("custom_") + rawName,
                    tr("Custom: %1").arg(rawName),
                    typeStr,
                    QStringLiteral("CUST"),
                    QColor(116, 130, 152),
                    slotKey,
                    {},
                    QStringLiteral("custom_") + rawName + QStringLiteral("_override"),
                    isColorType,
                    isNormalType,
                    1.0, 0.0, 1.0, 0.005,
                    defHex,
                    false
                });
            }
        }

        // Helper: fold CS2-style map-owned parameters directly inside each OpenPBR input card.
        const auto attachCardExtras = [this, uvSet, sk, secondary, tertiary, pageTitle](OpenPbrInputCard* card) {
            const QString pid = card->spec().paramName;
            auto* grid = new QWidget();
            auto* form = new QFormLayout(grid);
            form->setContentsMargins(0, 0, 0, 0);
            form->setHorizontalSpacing(6);
            form->setVerticalSpacing(6);
            form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            auto addSettingField = [&](const QString& section, const FieldSpec& f) {
                QWidget* ed = createSettingEditor(section, f);
                auto* lbl = new QLabel(f.label, grid);
                lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                lbl->setToolTip(f.tooltip);
                form->addRow(lbl, ed);
            };
            auto addSlotNumber = [&](const QString& slotKey, const QString& valKey, const QString& label,
                                     double defVal, double minV, double maxV, double stepV) {
                const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
                auto* ed = new DragNumericEdit(grid);
                ed->setRange(minV, maxV);
                ed->setSingleStep(stepV);
                ed->setDecimals(4);
                ed->setValue(st.values.value(valKey).toDouble(defVal));
                installDefaultReset(ed, defVal);
                connect(ed, &DragNumericEdit::valueChanged, this, [this, uvSet, slotKey, valKey, label](double v) {
                    applyDocumentChange(tr("Change %1").arg(label), [this, uvSet, slotKey, valKey, v] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.values.insert(valKey, v);
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
                auto* lbl = new QLabel(label, grid);
                lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(lbl, ed);
                return std::pair<QLabel*, DragNumericEdit*>{lbl, ed};
            };
            auto addSlotColor = [&](const QString& slotKey, const QString& valKey, const QString& label, const QString& defHex) {
                const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
                auto* ed = new ColorEdit(QColor(st.values.value(valKey).toString(defHex)), grid);
                installDefaultReset(ed, defHex);
                connect(ed, &ColorEdit::colorChanged, this, [this, uvSet, slotKey, valKey, label](const QColor& c) {
                    applyDocumentChange(tr("Change %1").arg(label), [this, uvSet, slotKey, valKey, c] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.values.insert(valKey, c.name().toUpper());
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
                auto* lbl = new QLabel(label, grid);
                lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(lbl, ed);
            };
            auto addSlotToggle = [&](const QString& slotKey, const QString& valKey, const QString& label, bool defVal) {
                const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
                auto* ed = new QCheckBox(grid);
                ed->setChecked(st.values.value(valKey).toBool(defVal));
                installDefaultReset(ed, defVal);
                connect(ed, &QCheckBox::toggled, this, [this, uvSet, slotKey, valKey, label](bool on) {
                    applyDocumentChange(tr("Toggle %1").arg(label), [this, uvSet, slotKey, valKey, on] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.values.insert(valKey, on);
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
                auto* lbl = new QLabel(label, grid);
                lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(lbl, ed);
                return ed;
            };

            auto addSlotChoice = [&](const QString& slotKey, const QString& valKey, const QString& label, const QString& defVal, const QStringList& choices) {
                const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
                auto* ed = new QComboBox(grid);
                ed->addItems(choices);
                const int idx = ed->findText(st.values.value(valKey).toString(defVal));
                if (idx >= 0) ed->setCurrentIndex(idx);
                installDefaultReset(ed, defVal);
                connect(ed, &QComboBox::currentTextChanged, this, [this, uvSet, slotKey, valKey, label](const QString& v) {
                    applyDocumentChange(tr("Change %1").arg(label), [this, uvSet, slotKey, valKey, v] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.values.insert(valKey, v);
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
                auto* lbl = new QLabel(label, grid);
                lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(lbl, ed);
            };

            if (pid == QLatin1String("base_color")) {
                addSlotColor(sk("BaseColor"), QStringLiteral("base_color_tint"), tr("Color tint"), QStringLiteral("#FFFFFF"));
                addSlotNumber(sk("BaseColor"), QStringLiteral("base_color_tint_amount"), tr("Tint amount"), 1.0, 0.0, 1.0, 0.005);
                if (secondary) {
                    const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, sk("BaseColor"));
                    auto* blendBox = new QComboBox(grid);
                    blendBox->addItems({QStringLiteral("Masked Replace"), QStringLiteral("Overlay"), QStringLiteral("Multiply"), QStringLiteral("Add"), QStringLiteral("Base")});
                    const QString cur = st.values.value(QStringLiteral("layer_blend")).toString(QStringLiteral("Masked Replace"));
                    const int idx = blendBox->findText(cur);
                    if (idx >= 0) blendBox->setCurrentIndex(idx);
                    installDefaultReset(blendBox, QStringLiteral("Masked Replace"));
                    connect(blendBox, &QComboBox::currentTextChanged, this, [this, uvSet, slotKey = sk("BaseColor")](const QString& mode) {
                        applyDocumentChange(tr("Change Layer Blend"), [this, uvSet, slotKey, mode] {
                            Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                            s.values.insert(QStringLiteral("layer_blend"), mode);
                            m_document.setTextureSlot(uvSet, slotKey, s);
                        });
                    });
                    auto* lbl = new QLabel(tr("Layer blend"), grid);
                    lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                    form->addRow(lbl, blendBox);
                }
            } else if (pid == QLatin1String("geometry_opacity")) {
                if (!secondary) {
                    addSettingField(QStringLiteral("Transparency/Composition"),
                        choiceField("mode", "Blend mode", "Opaque", {"Opaque", "Alpha Test", "Alpha Blend", "Premultiplied", "Additive", "Multiply"}, "Composition mode for opacity."));
                    addSettingField(QStringLiteral("Transparency/Composition"),
                        numberField("threshold", "Alpha threshold", 0.5, 0.0, 1.0, 0.005, "Alpha-test cutout threshold."));
                    addSettingField(QStringLiteral("Transparency/Composition"),
                        toggleField("dither", "Dithered cutout", false, "Uses dithered alpha-test transitions."));
                    addSettingField(QStringLiteral("Transparency/Depth"),
                        choiceField("sort", "Sort mode", "Automatic", {"Automatic", "Object", "Per Triangle", "Priority"}, "Transparency sorting strategy."));
                    addSettingField(QStringLiteral("Transparency/Depth"),
                        numberField("softIntersection", "Soft intersection", 0.0, 0.0, 1000.0, 0.01, "Fades translucent effects near scene intersections."));
                }
            } else if (pid == QLatin1String("geometry_normal")) {
                addSlotNumber(sk("Normal"), QStringLiteral("normal_strength"), tr("Normal strength"), 1.0, 0.0, 4.0, 0.01);
                if (!secondary) {
                    addSettingField(QStringLiteral("Shading/Core"),
                        choiceField("normalSpace", "Normal space", "Tangent", {"Tangent", "Model", "World"}, "Coordinate space used to decode the normal map."));
                    addSettingField(QStringLiteral("Shading/Core"),
                        toggleField("specularAa", "Specular AA", true, "Folds normal variance into roughness at distance."));
                    addSettingField(QStringLiteral("Shading/Core"),
                        numberField("specularAaStrength", "Specular AA scale", 1.0, 0.0, 4.0, 0.01, "Scales specular anti-aliasing."));
                }
            } else if (pid == QLatin1String("geometry_height")) {
                if (!secondary) {
                    addSettingField(QStringLiteral("Geometry/Source"), toggleField("invert", "Invert height", false, "Reverses high and low values."));
                    addSettingField(QStringLiteral("Geometry/Source"), numberField("center", "Height center", 0.5, 0.0, 1.0, 0.005, "Undisplaced reference height."));
                    addSettingField(QStringLiteral("Geometry/Parallax"), toggleField("enabled", "Parallax enabled", false, "Offsets UVs using height."));
                    addSettingField(QStringLiteral("Geometry/Parallax"), choiceField("mode", "Parallax mode", "Offset", {"Offset", "Parallax Occlusion Mapping", "Self-Shadowed POM"}, "Parallax algorithm."));
                    addSettingField(QStringLiteral("Geometry/Parallax"), numberField("depth", "Parallax depth", 0.05, 0.0, 1.0, 0.001, "Apparent parallax depth."));
                }
            } else if (pid == QLatin1String("emission_color")) {
                addSlotToggle(sk("Emissive"), QStringLiteral("emission_alpha_tint_mask"), tr("Alpha tint mask"), false);
            } else if (pid == QLatin1String("subsurface_color")) {
                QCheckBox* useBaseCb = addSlotToggle(sk("Subsurface"), QStringLiteral("subsurface_use_base_color"), tr("Use base color"), false);
                auto [satLbl, satEd] = addSlotNumber(sk("Subsurface"), QStringLiteral("subsurface_base_color_saturation"), tr("Base color saturation"), 2.0, 0.0, 4.0, 0.01);
                auto [briLbl, briEd] = addSlotNumber(sk("Subsurface"), QStringLiteral("subsurface_base_color_brightness"), tr("Base color brightness"), 1.0, 0.0, 4.0, 0.01);
                auto syncBaseShapeEnabled = [satLbl, satEd, briLbl, briEd](bool on) {
                    satLbl->setEnabled(on);
                    satEd->setEnabled(on);
                    briLbl->setEnabled(on);
                    briEd->setEnabled(on);
                };
                syncBaseShapeEnabled(useBaseCb->isChecked());
                connect(useBaseCb, &QCheckBox::toggled, this, syncBaseShapeEnabled);
            } else if (pid == QLatin1String("subsurface_weight")) {
                if (!secondary) {
                    auto* tw = new QCheckBox(grid);
                    tw->setChecked(m_document.thinWalled());
                    connect(tw, &QCheckBox::toggled, this, [this](bool on) {
                        applyDocumentChange(tr("Toggle Thin-Walled"), [this, on] { m_document.setThinWalled(on); });
                    });
                    auto* lbl = new QLabel(tr("Thin-walled"), grid);
                    lbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                    form->addRow(lbl, tw);
                }
            } else if (pid == QLatin1String("detail_normal")) {
                addSlotNumber(sk("DetailNormal"), QStringLiteral("detail_normal_strength"), tr("Detail strength"), 1.0, 0.0, 4.0, 0.01);
                addSlotNumber(sk("DetailNormal"), QStringLiteral("detail_normal_scale"), tr("UV tiling"), 4.0, 0.1, 64.0, 0.1);
            } else if (pid == QLatin1String("dynamic_normal")) {
                const QString dynSec = tertiary ? QStringLiteral("DynamicNormals/Tertiary")
                    : (secondary ? QStringLiteral("DynamicNormals/Secondary") : QStringLiteral("DynamicNormals/Primary"));
                addSettingField(dynSec, choiceField("source", "Driver source", "Facial Expression", {"Facial Expression", "Animation Parameter", "Vertex Value", "Constant"}, "Runtime driver controlling dynamic normal blend."));
                addSettingField(dynSec, textField("parameter", "Parameter", "ExpressionWeight", "Animation or runtime parameter name."));
                addSettingField(dynSec, choiceField("blend", "Normal blend", "Reoriented", {"Reoriented", "Whiteout", "Linear"}, "Normal-combination method."));
                addSettingField(dynSec, toggleField("invert", "Invert driver", false, "Reverses driver response."));
            } else if (pid == QLatin1String("distortion")) {
                addSlotNumber(sk("Distortion"), QStringLiteral("distortion_strength"), tr("Distortion strength"), 0.05, 0.0, 2.0, 0.005);
                if (!secondary) {
                    addSettingField(QStringLiteral("Transparency/Distortion"), choiceField("combine", "Combine mode", "Add", {"Add", "Maximum", "Primary Overrides Secondary"}, "Combines enabled Primary and Secondary UV distortion inputs."));
                    addSettingField(QStringLiteral("Transparency/Distortion"), toggleField("writeDepth", "Write distortion depth", false, "Allows later distortion layers to respect this surface."));
                }
            } else if (pid == QLatin1String("fresnel_rim_mask")) {
                const QString rimSlot = sk("FresnelRim");
                const auto curRim = m_document.textureSlot(uvSet, rimSlot);
                auto* ramp = new ColorRampWidget(grid);
                if (curRim.values.value(QStringLiteral("fresnel_rim_stops")).isArray())
                    ramp->setStops(ColorRampWidget::fromJson(curRim.values.value(QStringLiteral("fresnel_rim_stops")).toArray()));
                ramp->setInterpolation(curRim.values.value(QStringLiteral("fresnel_rim_interp")).toString(QStringLiteral("Linear")));
                connect(ramp, &ColorRampWidget::changed, this, [this, uvSet, rimSlot, ramp] {
                    applyDocumentChange(tr("Edit Fresnel Rim Gradient"), [this, uvSet, rimSlot, ramp] {
                        auto s = m_document.textureSlot(uvSet, rimSlot);
                        s.values.insert(QStringLiteral("fresnel_rim_stops"), ramp->toJson());
                        s.values.insert(QStringLiteral("fresnel_rim_interp"), ramp->interpolation());
                        m_document.setTextureSlot(uvSet, rimSlot, s);
                    });
                });
                auto* rampLbl = new QLabel(tr("Color ramp"), grid);
                rampLbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(rampLbl, ramp);

                // Optional custom 1D LUT texture override (e.g. 256x1 RGBA strip)
                auto* lutRowWidget = new QWidget(grid);
                auto* lutRow = new QHBoxLayout(lutRowWidget);
                lutRow->setContentsMargins(0, 0, 0, 0);
                lutRow->setSpacing(6);
                auto* lutEdit = new QLineEdit(curRim.values.value(QStringLiteral("fresnel_rim_lut")).toString(), lutRowWidget);
                lutEdit->setPlaceholderText(tr("Optional 1D gradient LUT (.png / .dds) — uses Color Ramp when empty"));
                auto* lutBrowse = new QPushButton(tr("Browse…"), lutRowWidget);
                auto* lutClear = new QPushButton(tr("Clear"), lutRowWidget);
                lutRow->addWidget(lutEdit, 1);
                lutRow->addWidget(lutBrowse);
                lutRow->addWidget(lutClear);
                auto commitLut = [this, uvSet, rimSlot](const QString& path) {
                    applyDocumentChange(tr("Set Fresnel Rim LUT"), [this, uvSet, rimSlot, path] {
                        auto s = m_document.textureSlot(uvSet, rimSlot);
                        if (path.trimmed().isEmpty()) s.values.remove(QStringLiteral("fresnel_rim_lut"));
                        else s.values.insert(QStringLiteral("fresnel_rim_lut"), path.trimmed());
                        m_document.setTextureSlot(uvSet, rimSlot, s);
                    });
                };
                connect(lutEdit, &QLineEdit::editingFinished, this, [lutEdit, commitLut] { commitLut(lutEdit->text()); });
                connect(lutBrowse, &QPushButton::clicked, this, [this, lutEdit, commitLut] {
                    const QString picked = QFileDialog::getOpenFileName(this, tr("Select 1D Gradient LUT"), m_recentDirectory,
                        tr("Textures (*.png *.tga *.dds *.tif *.tiff *.exr *.psd *.jpg *.webp *.bmp);;All Files (*.*)"));
                    if (picked.isEmpty()) return;
                    const QString authored = TextureImage::authoredPathForFile(picked, m_textureRoot);
                    lutEdit->setText(authored);
                    commitLut(authored);
                });
                connect(lutClear, &QPushButton::clicked, this, [lutEdit, commitLut] {
                    lutEdit->clear();
                    commitLut(QString());
                });
                auto* lutLbl = new QLabel(tr("Custom LUT"), grid);
                lutLbl->setFixedWidth(OpenPbrInputCard::LabelColumnWidth);
                form->addRow(lutLbl, lutRowWidget);

                addSlotChoice(rimSlot, QStringLiteral("fresnel_rim_lighting"), tr("Lighting mode"), QStringLiteral("Emissive (Glow)"),
                    {QStringLiteral("Emissive (Glow)"), QStringLiteral("Lit (Shaded)"), QStringLiteral("Lit Rim (Key-masked)")});
                addSlotToggle(rimSlot, QStringLiteral("fresnel_rim_use_normal"), tr("Use normal map"), true);
                addSlotToggle(rimSlot, QStringLiteral("fresnel_rim_use_parallax"), tr("Use parallax UVs"), true);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_start"), tr("Start (center)"), 0.0, 0.0, 1.0, 0.005);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_end"), tr("End (edge)"), 1.0, 0.0, 1.0, 0.005);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_power"), tr("Falloff power"), 2.0, 0.1, 16.0, 0.05);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_intensity"), tr("Intensity"), 1.0, 0.0, 1000.0, 0.05);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_opacity"), tr("Opacity falloff"), 0.0, 0.0, 1.0, 0.005);
                addSlotChoice(rimSlot, QStringLiteral("fresnel_rim_animation"), tr("Animation"), QStringLiteral("None"),
                    {QStringLiteral("None"), QStringLiteral("Pulse"), QStringLiteral("Scanline"), QStringLiteral("Flicker"), QStringLiteral("Shift Gradient")});
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_anim_speed"), tr("Anim speed (Hz)"), 1.0, 0.0, 20.0, 0.05);
                addSlotNumber(rimSlot, QStringLiteral("fresnel_rim_anim_amp"), tr("Anim amplitude"), 0.5, 0.0, 1.0, 0.01);
            } else if (pid.startsWith(QLatin1String("tint_mask_"))) {
                const QString ch = pid.right(1); // "1".."4"
                const QString chLetter = (ch == QLatin1String("1")) ? QStringLiteral("r")
                    : (ch == QLatin1String("2")) ? QStringLiteral("g")
                    : (ch == QLatin1String("3")) ? QStringLiteral("b") : QStringLiteral("a");
                addSlotColor(sk("TintMask"), QStringLiteral("tint_color_") + chLetter, tr("Tint color"), QStringLiteral("#FFFFFF"));
                addSlotToggle(sk("TintMask"), QStringLiteral("tint_animate_") + chLetter, tr("Animate"), false);
                addSlotColor(sk("TintMask"), QStringLiteral("tint_color2_") + chLetter, tr("Second color"), QStringLiteral("#FFFFFF"));
                addSlotNumber(sk("TintMask"), QStringLiteral("tint_period_") + chLetter, tr("Period (s)"), 2.0, 0.1, 60.0, 0.1);
            } else if (pid.startsWith(QLatin1String("surface_state_mask_")) && !secondary) {
                const QString ch = pid.right(1);
                const QString key = (ch == QLatin1String("1")) ? QStringLiteral("maskR")
                    : (ch == QLatin1String("2")) ? QStringLiteral("maskG")
                    : (ch == QLatin1String("3")) ? QStringLiteral("maskB") : QStringLiteral("maskA");
                addSettingField(QStringLiteral("SurfaceResponse"),
                    textField(key.toUtf8().constData(), "State name", "", "Runtime state name (e.g. Blood, Frost, Dust) driven by this mask."));
            } else if (pid == QLatin1String("foliage_sway") && !secondary && !tertiary) {
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("swayAmount", "Sway amount", 0.0, 0.0, 4.0, 0.01, "Whole-plant / canopy sway displacement amplitude."));
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("swaySpeed", "Sway speed", 1.0, 0.0, 10.0, 0.02, "Primary wind sway frequency multiplier."));
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("gustStrength", "Gust strength", 0.35, 0.0, 4.0, 0.01, "Low-frequency wind gust modulation strength."));
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("turbulence", "Turbulence", 0.25, 0.0, 4.0, 0.01, "Cross-wind directional turbulence."));
            } else if (pid == QLatin1String("foliage_branch") && !secondary && !tertiary) {
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("branchAmount", "Branch bend", 0.0, 0.0, 4.0, 0.01, "Secondary limb and frond bending amplitude."));
            } else if (pid == QLatin1String("foliage_flutter") && !secondary && !tertiary) {
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("flutterAmount", "Flutter amount", 0.0, 0.0, 4.0, 0.01, "High-frequency leaf-edge flutter displacement."));
                addSettingField(QStringLiteral("Vegetation/Motion"),
                    numberField("flutterSpeed", "Flutter speed", 2.0, 0.0, 20.0, 0.05, "Leaf-edge flutter frequency multiplier."));
            } else if (pid.startsWith(QLatin1String("custom_"))) {
                const QString slotKey = card->spec().slotKey;
                card->setRemovable(!isCompiledReadOnly());
                connect(card, &OpenPbrInputCard::removeRequested, this, [this, uvSet, slotKey, pid, pageTitle] {
                    applyDocumentChange(tr("Remove %1").arg(pid), [this, uvSet, slotKey] {
                        m_document.removeTextureSlot(uvSet, slotKey);
                    });
                    QTimer::singleShot(0, this, [this, pageTitle] { rebuildWorkspace(pageTitle); });
                });
            }

            if (form->rowCount() > 0) card->addExtraWidget(grid);
            else delete grid;
        };

        // Helper: right-click "Fill Out Matching Maps..." auto-discovers sibling textures in the same folder.
        const auto fillMatchingMaps = [this, allSpecs, uvSet](const QString& sourceParam, const QString& sourcePath) {
            const QString resolved = TextureImage::resolvePath(sourcePath, m_textureRoot);
            const QFileInfo fi(resolved.isEmpty() ? sourcePath : resolved);
            if (!fi.exists()) return;
            const QString dirPath = fi.absolutePath();
            const QString base = fi.completeBaseName();

            // Known suffix -> canonical OpenPBR paramName (longest suffixes first).
            struct SuffixRule { const char* suffix; const char* param; };
            static const SuffixRule kRules[] = {
                {"_subsurface_scatter_anisotropy", "subsurface_scatter_anisotropy"},
                {"_specular_roughness_anisotropy", "specular_roughness_anisotropy"},
                {"_transmission_scatter_anisotropy", "transmission_scatter_anisotropy"},
                {"_coat_roughness_anisotropy", "coat_roughness_anisotropy"},
                {"_retroreflection_roughness", "retroreflection_roughness"},
                {"_retroreflection_weight", "retroreflection_weight"},
                {"_base_diffuse_roughness", "base_diffuse_roughness"},
                {"_transmission_scatter", "transmission_scatter"},
                {"_transmission_weight", "transmission_weight"},
                {"_transmission_color", "transmission_color"},
                {"_transmission_depth", "transmission_depth"},
                {"_emission_luminance", "emission_luminance"},
                {"_detail_normal_mask", "detail_normal_mask"},
                {"_subsurface_scale", "subsurface_scale"},
                {"_coat_darkening", "coat_darkening"},
                {"_fuzz_roughness", "fuzz_roughness"},
                {"_thin_film_ior", "thin_film_ior"},
                {"_base_weight", "base_weight"},
                {"_coat_color", "coat_color"},
                {"_fuzz_color", "fuzz_color"},
                {"_coat_ior", "coat_ior"},
                {"_surface_state_mask_1", "surface_state_mask_1"},
                {"_surface_state_mask_2", "surface_state_mask_2"},
                {"_surface_state_mask_3", "surface_state_mask_3"},
                {"_surface_state_mask_4", "surface_state_mask_4"},
                {"_geometry_coat_normal", "geometry_coat_normal"},
                {"_geometry_tangent", "geometry_tangent"},
                {"_dynamic_normal", "dynamic_normal"},
                {"_detail_normal", "detail_normal"},
                {"_bent_normal", "bent_normal"},
                {"_tint_mask_1", "tint_mask_1"},
                {"_tint_mask_2", "tint_mask_2"},
                {"_tint_mask_3", "tint_mask_3"},
                {"_tint_mask_4", "tint_mask_4"},
                {"_anisotropy", "specular_roughness_anisotropy"},
                {"_ssm1", "surface_state_mask_1"},
                {"_ssm2", "surface_state_mask_2"},
                {"_ssm3", "surface_state_mask_3"},
                {"_ssm4", "surface_state_mask_4"},
                {"_tm1", "tint_mask_1"},
                {"_tm2", "tint_mask_2"},
                {"_tm3", "tint_mask_3"},
                {"_tm4", "tint_mask_4"},
                {"_an", "specular_roughness_anisotropy"},
                {"_gt", "geometry_tangent"},
                {"_bn", "bent_normal"},
                {"_dn", "detail_normal"},
                {"_distortion", "distortion"},
                {"_refract", "distortion"},
                {"_dist", "distortion"},
                {"_haze", "distortion"},
                {"_fresnel_rim_mask", "fresnel_rim_mask"},
                {"_fresnel", "fresnel_rim_mask"},
                {"_rim", "fresnel_rim_mask"},
                {"_foliage_sway", "foliage_sway"},
                {"_foliage_branch", "foliage_branch"},
                {"_foliage_flutter", "foliage_flutter"},
                {"_foliage_phase", "foliage_phase"},
                {"_sway", "foliage_sway"},
                {"_branch", "foliage_branch"},
                {"_flutter", "foliage_flutter"},
                {"_phase", "foliage_phase"},
                {"_subsurface_thickness", "subsurface_thickness"},
                {"_thin_film_thickness", "thin_film_thickness"},
                {"_specular_roughness", "specular_roughness"},
                {"_ambient_occlusion", "ambient_occlusion"},
                {"_subsurface_weight", "subsurface_weight"},
                {"_subsurface_radius", "subsurface_radius"},
                {"_subsurface_color", "subsurface_color"},
                {"_geometry_opacity", "geometry_opacity"},
                {"_thin_film_weight", "thin_film_weight"},
                {"_geometry_normal", "geometry_normal"},
                {"_geometry_height", "geometry_height"},
                {"_specular_weight", "specular_weight"},
                {"_specular_color", "specular_color"},
                {"_coat_roughness", "coat_roughness"},
                {"_emission_color", "emission_color"},
                {"_base_metalness", "base_metalness"},
                {"_emission_mask", "emission_mask"},
                {"_glints_weight", "glints_weight"},
                {"_specular_ior", "specular_ior"},
                {"_coat_weight", "coat_weight"},
                {"_fuzz_weight", "fuzz_weight"},
                {"_base_color", "base_color"},
                {"_roughness", "specular_roughness"},
                {"_metalness", "base_metalness"},
                {"_metallic", "base_metalness"},
                {"_emissive", "emission_color"},
                {"_curvature", "curvature"},
                {"_porosity", "porosity"},
                {"_opacity", "geometry_opacity"},
                {"_albedo", "base_color"},
                {"_normal", "geometry_normal"},
                {"_height", "geometry_height"},
                {"_alpha", "geometry_opacity"},
                {"_color", "base_color"},
                {"_gloss", "specular_roughness"},
                {"_diff", "base_color"},
                {"_spec", "specular_weight"},
                {"_emit", "emission_color"},
                {"_disp", "geometry_height"},
                {"_bump", "geometry_height"},
                {"_norm", "geometry_normal"},
                {"_nrm", "geometry_normal"},
                {"_met", "base_metalness"},
                {"_rgh", "specular_roughness"},
                {"_rrw", "retroreflection_weight"},
                {"_rrr", "retroreflection_roughness"},
                {"_dnm", "detail_normal_mask"},
                {"_sss", "subsurface_scale"},
                {"_tfi", "thin_film_ior"},
                {"_tsa", "transmission_scatter_anisotropy"},
                {"_tw", "transmission_weight"},
                {"_tc", "transmission_color"},
                {"_td", "transmission_depth"},
                {"_ts", "transmission_scatter"},
                {"_bw", "base_weight"},
                {"_dr", "base_diffuse_roughness"},
                {"_cc", "coat_color"},
                {"_ca", "coat_roughness_anisotropy"},
                {"_ci", "coat_ior"},
                {"_cd", "coat_darkening"},
                {"_fc", "fuzz_color"},
                {"_fr", "fuzz_roughness"},
                {"_el", "emission_luminance"},
                {"_ssc", "subsurface_color"},
                {"_ssw", "subsurface_weight"},
                {"_ssr", "subsurface_radius"},
                {"_sst", "subsurface_thickness"},
                {"_ssa", "subsurface_scatter_anisotropy"},
                {"_tft", "thin_film_thickness"},
                {"_tfw", "thin_film_weight"},
                {"_bc", "base_color"},
                {"_ao", "ambient_occlusion"},
                {"_op", "geometry_opacity"},
                {"_sw", "specular_weight"},
                {"_sc", "specular_color"},
                {"_si", "specular_ior"},
                {"_cv", "curvature"},
                {"_po", "porosity"},
                {"_cw", "coat_weight"},
                {"_cr", "coat_roughness"},
                {"_cn", "geometry_coat_normal"},
                {"_ec", "emission_color"},
                {"_em", "emission_mask"},
                {"_fw", "fuzz_weight"},
                {"_gw", "glints_weight"},
                {"_d", "base_color"},
                {"_n", "geometry_normal"},
                {"_r", "specular_roughness"},
                {"_m", "base_metalness"},
                {"_h", "geometry_height"},
            };

            QString stem = base;
            for (const auto& rule : kRules) {
                const QString suf = QString::fromLatin1(rule.suffix);
                if (base.endsWith(suf, Qt::CaseInsensitive)) {
                    stem = base.left(base.size() - suf.size());
                    break;
                }
            }
            if (stem.isEmpty()) return;

            QDir dir(dirPath);
            const QFileInfoList candidates = dir.entryInfoList(
                {QStringLiteral("*.png"), QStringLiteral("*.tga"), QStringLiteral("*.tif"), QStringLiteral("*.tiff"),
                 QStringLiteral("*.exr"), QStringLiteral("*.psd"), QStringLiteral("*.psb"), QStringLiteral("*.dds"),
                 QStringLiteral("*.jpg"), QStringLiteral("*.jpeg"), QStringLiteral("*.webp"), QStringLiteral("*.bmp")},
                QDir::Files | QDir::Readable, QDir::Name);

            QHash<QString, QString> matched;
            for (const QFileInfo& cand : candidates) {
                const QString cb = cand.completeBaseName();
                if (!cb.startsWith(stem, Qt::CaseInsensitive) || cb.size() <= stem.size()) continue;
                const QString tail = cb.mid(stem.size());
                for (const auto& rule : kRules) {
                    if (tail.compare(QString::fromLatin1(rule.suffix), Qt::CaseInsensitive) == 0) {
                        const QString param = QString::fromLatin1(rule.param);
                        if (param != sourceParam && !matched.contains(param))
                            matched.insert(param, QDir::fromNativeSeparators(cand.absoluteFilePath()));
                        break;
                    }
                }
            }
            if (matched.isEmpty()) {
                statusBar()->showMessage(tr("No matching sibling maps found for \"%1\" in %2").arg(stem, dirPath), 4000);
                return;
            }

            int appliedCount = 0;
            applyDocumentChange(tr("Fill Out Matching Maps (%1)").arg(stem), [&] {
                for (const OpenPbrInputSpec& sp : allSpecs) {
                    if (!matched.contains(sp.paramName)) continue;
                    const QString foundPath = matched.value(sp.paramName);
                    Pbr::TextureSlotState s = m_document.textureSlot(uvSet, sp.slotKey);
                    s.enabled = true;
                    if (!sp.overrideKey.isEmpty()) s.values.insert(sp.overrideKey, false);
                    if (sp.swapKey.isEmpty()) {
                        s.path = foundPath;
                    } else {
                        s.values.insert(sp.swapKey, QJsonObject{{QStringLiteral("path"), foundPath}, {QStringLiteral("channel"), QStringLiteral("R")}});
                        if (sp.paramName == QLatin1String("geometry_height"))
                            s.values.insert(QStringLiteral("geometry_height_in_blue"), true);
                        if (sp.paramName == QLatin1String("curvature"))
                            s.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
                        if (sp.paramName == QLatin1String("porosity"))
                            s.values.insert(QStringLiteral("rmaos_alpha_carries"), QStringLiteral("Porosity"));
                    }
                    m_document.setTextureSlot(uvSet, sp.slotKey, s);
                    ++appliedCount;
                }
            });
            statusBar()->showMessage(tr("Filled %1 matching map(s) for \"%2\"").arg(appliedCount).arg(stem), 4500);
            rebuildWorkspace(m_currentPage);
        };

        // Split specs by active state first (pure metadata, <0.1 ms) so ACTIVE INPUTS render immediately
        // and the ~40 collapsed INACTIVE INPUTS below the fold populate progressively without stalling launch.
        QVector<OpenPbrInputSpec> activeSpecs;
        QVector<OpenPbrInputSpec> inactiveSpecs;
        for (const OpenPbrInputSpec& spec : allSpecs) {
            const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, spec.slotKey);
            if (OpenPbrInputCard::isSpecActive(spec, st)) activeSpecs.append(spec);
            else inactiveSpecs.append(spec);
        }

        auto buildCard = [this, uvSet, sk, pageTitle, allSpecs, isSrcFile, pageWidget = page.page, attachCardExtras, fillMatchingMaps](const OpenPbrInputSpec& spec) -> OpenPbrInputCard* {
            const Pbr::TextureSlotState st = m_document.textureSlot(uvSet, spec.slotKey);
            auto* card = new OpenPbrInputCard(spec, st, m_textureRoot, isSrcFile, pageWidget);
            attachCardExtras(card);
            connect(card, &OpenPbrInputCard::inputEdited, this,
                [this, uvSet, allSpecs](const QString& slotKey, const QString& swapKey, const QString& overrideKey,
                       const QString& paramName, bool enabled, const QString& path, const QJsonValue& constantVal) {
                    QString effectivePath = path;
                    QString splitOpacityPath;
                    // When assigning a new Base Color texture that carries a non-opaque alpha mask,
                    // offer to separate it into clean RGB Base Color + standalone Gray8 Geometry Opacity
                    // and hook up both inputs automatically.
                    if (paramName == QLatin1String("base_color") && enabled && !path.trimmed().isEmpty()) {
                        const Pbr::TextureSlotState prev = m_document.textureSlot(uvSet, slotKey);
                        const QString prevNorm = QDir::fromNativeSeparators(prev.path.trimmed());
                        const QString nextNorm = QDir::fromNativeSeparators(path.trimmed());
                        if (prevNorm.compare(nextNorm, Qt::CaseInsensitive) != 0) {
                            const QString resolved = TextureImage::resolvePath(path, m_textureRoot);
                            const QFileInfo fi(resolved);
                            if (fi.exists() && fi.isFile()) {
                                const QImage loaded = TextureImage::load(resolved, m_textureRoot);
                                if (!loaded.isNull() && loaded.hasAlphaChannel()) {
                                    const QImage argb = (loaded.format() == QImage::Format_ARGB32)
                                        ? loaded : loaded.convertToFormat(QImage::Format_ARGB32);
                                    int minA = 255, maxA = 0;
                                    const int stepY = std::max(1, argb.height() / 256);
                                    const int stepX = std::max(1, argb.width() / 256);
                                    for (int y = 0; y < argb.height(); y += stepY) {
                                        const auto* row = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
                                        for (int x = 0; x < argb.width(); x += stepX) {
                                            const int a = qAlpha(row[x]);
                                            if (a < minA) minA = a;
                                            if (a > maxA) maxA = a;
                                        }
                                    }
                                    if (minA < 250 && maxA > minA) {
                                        QString baseStem = fi.completeBaseName();
                                        for (const QString& suf : {QStringLiteral("_base_color"), QStringLiteral("_bc"), QStringLiteral("_d")}) {
                                            if (baseStem.endsWith(suf, Qt::CaseInsensitive) && baseStem.size() > suf.size()) {
                                                baseStem.chop(suf.size());
                                                break;
                                            }
                                        }
                                        const QString opacityFile = QDir::fromNativeSeparators(
                                            fi.absoluteDir().filePath(baseStem + QStringLiteral("_geometry_opacity.png")));
                                        const bool isPng = fi.suffix().compare(QLatin1String("png"), Qt::CaseInsensitive) == 0;
                                        const QString rgbBaseFile = isPng
                                            ? QDir::fromNativeSeparators(fi.absoluteFilePath())
                                            : QDir::fromNativeSeparators(fi.absoluteDir().filePath(baseStem + QStringLiteral("_base_color.png")));

                                        QMessageBox box(this);
                                        box.setIcon(QMessageBox::Question);
                                        box.setWindowTitle(tr("Alpha Channel Detected in Base Color"));
                                        box.setText(tr("\"%1\" contains a transparency / opacity alpha channel.").arg(fi.fileName()));
                                        box.setInformativeText(tr("Separate it into a clean RGB Base Color and a standalone Geometry Opacity mask (%1), and hook up both inputs?")
                                                                   .arg(QFileInfo(opacityFile).fileName()));
                                        QPushButton* splitBtn = box.addButton(tr("Separate && Hook Up Both"), QMessageBox::AcceptRole);
                                        box.addButton(tr("Keep Base Color Only"), QMessageBox::RejectRole);
                                        box.setDefaultButton(splitBtn);
                                        box.exec();

                                        if (box.clickedButton() == splitBtn) {
                                            const int w = argb.width(), h = argb.height();
                                            QImage opImg(w, h, QImage::Format_Grayscale8);
                                            QImage rgbImg(w, h, QImage::Format_RGB888);
                                            for (int y = 0; y < h; ++y) {
                                                const auto* sRow = reinterpret_cast<const QRgb*>(argb.constScanLine(y));
                                                uchar* oRow = opImg.scanLine(y);
                                                uchar* rRow = rgbImg.scanLine(y);
                                                for (int x = 0; x < w; ++x) {
                                                    const QRgb px = sRow[x];
                                                    oRow[x] = static_cast<uchar>(qAlpha(px));
                                                    rRow[x * 3 + 0] = static_cast<uchar>(qRed(px));
                                                    rRow[x * 3 + 1] = static_cast<uchar>(qGreen(px));
                                                    rRow[x * 3 + 2] = static_cast<uchar>(qBlue(px));
                                                }
                                            }
                                            if (opImg.save(opacityFile, "PNG") && rgbImg.save(rgbBaseFile, "PNG")) {
                                                effectivePath = rgbBaseFile;
                                                splitOpacityPath = opacityFile;
                                            } else {
                                                QMessageBox::warning(this, tr("Split Alpha Failed"),
                                                    tr("Could not write separated PNG files next to \"%1\".").arg(fi.fileName()));
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    applyDocumentChange(splitOpacityPath.isEmpty() ? tr("Edit %1").arg(paramName) : tr("Split Base Color && Opacity"), [&] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.values.insert(paramName + QStringLiteral("_enabled"), enabled);
                        const bool hasTex = enabled && !effectivePath.isEmpty();
                        if (!overrideKey.isEmpty())
                            s.values.insert(overrideKey, !hasTex);
                        if (enabled) {
                            s.enabled = true;
                            s.values.insert(paramName, constantVal);
                            if (swapKey.isEmpty()) {
                                s.path = hasTex ? effectivePath : QString();
                            } else {
                                if (hasTex) {
                                    s.values.insert(swapKey, QJsonObject{{QStringLiteral("path"), effectivePath}, {QStringLiteral("channel"), QStringLiteral("R")}});
                                    if (paramName == QLatin1String("geometry_height"))
                                        s.values.insert(QStringLiteral("geometry_height_in_blue"), true);
                                    if (paramName == QLatin1String("curvature"))
                                        s.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
                                    if (paramName == QLatin1String("porosity"))
                                        s.values.insert(QStringLiteral("rmaos_alpha_carries"), QStringLiteral("Porosity"));
                                } else {
                                    s.values.remove(swapKey);
                                }
                            }
                            if (!splitOpacityPath.isEmpty()) {
                                s.values.insert(QStringLiteral("geometry_opacity_enabled"), true);
                                s.values.insert(QStringLiteral("geometry_opacity_override"), false);
                                s.values.insert(QStringLiteral("swapA"), QJsonObject{
                                    {QStringLiteral("path"), splitOpacityPath},
                                    {QStringLiteral("channel"), QStringLiteral("R")}
                                });
                                const QString curMode = m_document.setting(
                                    QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString();
                                if (curMode == QLatin1String("Opaque") || curMode.isEmpty()) {
                                    m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Alpha Test"));
                                    if (!m_document.settingGroup(QStringLiteral("Transparency/Composition")).contains(QStringLiteral("threshold")))
                                        m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), 0.5);
                                }
                            }
                        } else {
                            if (swapKey.isEmpty()) {
                                s.path.clear();
                            } else {
                                s.values.remove(swapKey);
                                if (paramName == QLatin1String("geometry_height"))
                                    s.values.insert(QStringLiteral("geometry_height_in_blue"), false);
                            }
                            // Only keep the backing slot enabled if at least one peer input on this slot is still enabled.
                            bool anyPeerActive = false;
                            for (const OpenPbrInputSpec& peer : allSpecs) {
                                if (peer.slotKey != slotKey || peer.paramName == paramName) continue;
                                const QString peerEk = peer.paramName + QStringLiteral("_enabled");
                                if (s.values.contains(peerEk)) {
                                    if (s.values.value(peerEk).toBool(false)) { anyPeerActive = true; break; }
                                } else {
                                    const bool peerHasTex = peer.swapKey.isEmpty()
                                        ? !s.path.trimmed().isEmpty()
                                        : !s.values.value(peer.swapKey).toObject().value(QStringLiteral("path")).toString().trimmed().isEmpty();
                                    const bool peerCore = peer.paramName == QLatin1String("base_color")
                                        || peer.paramName == QLatin1String("geometry_normal")
                                        || peer.paramName == QLatin1String("specular_roughness")
                                        || peer.paramName == QLatin1String("base_metalness")
                                        || peer.paramName == QLatin1String("ambient_occlusion");
                                    if (peerHasTex || s.values.contains(peer.paramName) || peerCore) {
                                        anyPeerActive = true;
                                        break;
                                    }
                                }
                            }
                            s.enabled = anyPeerActive;
                        }
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
            connect(card, &OpenPbrInputCard::previewRequested, this, [this, uvSet, spec](const QString& slotKey) {
                const Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                const QString path = !spec.swapKey.isEmpty()
                    ? s.values.value(spec.swapKey).toObject().value(QStringLiteral("path")).toString(s.path)
                    : s.path;
                const QStringList chs = spec.isColor ? QStringList{QStringLiteral("RGB")} : QStringList{QStringLiteral("R")};
                m_preview->inspectTexture(spec.title, path, chs, spec.badgeColor);
            });
            connect(card, &OpenPbrInputCard::fillMatchingRequested, this, fillMatchingMaps);
            connect(card, &OpenPbrInputCard::toolsRequested, this, [this, uvSet, sk, spec, pageTitle, allSpecs](const QString& slotKey, const QString& paramName, const QPoint& globalPos) {
                QVector<QPair<QString, QString>> allInputChoices;
                allInputChoices.reserve(allSpecs.size());
                for (const OpenPbrInputSpec& sp : allSpecs)
                    allInputChoices.append({sp.paramName, sp.title});
                QMenu menu(this);
                const Pbr::TextureSlotState curSlot = m_document.textureSlot(uvSet, slotKey);
                const QString curTexPath = !spec.swapKey.isEmpty()
                    ? curSlot.values.value(spec.swapKey).toObject().value(QStringLiteral("path")).toString().trimmed()
                    : curSlot.path.trimmed();
                const bool hasCurTex = !curTexPath.isEmpty();

                auto assignGeneratedFile = [this, uvSet, spec, slotKey, paramName, pageTitle](const QString& absOut, const QString& undoTitle) {
                    const QString authored = TextureImage::authoredPathForFile(absOut, m_textureRoot);
                    applyDocumentChange(undoTitle, [this, uvSet, spec, slotKey, paramName, authored] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        s.enabled = true;
                        s.values.insert(paramName + QStringLiteral("_enabled"), true);
                        if (!spec.overrideKey.isEmpty())
                            s.values.insert(spec.overrideKey, false);
                        if (spec.swapKey.isEmpty()) {
                            s.path = authored;
                        } else {
                            s.values.insert(spec.swapKey, QJsonObject{{QStringLiteral("path"), authored}, {QStringLiteral("channel"), QStringLiteral("R")}});
                            if (paramName == QLatin1String("geometry_height"))
                                s.values.insert(QStringLiteral("geometry_height_in_blue"), true);
                            if (paramName == QLatin1String("curvature"))
                                s.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
                        }
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                    statusBar()->showMessage(tr("%1 -> %2").arg(undoTitle, QFileInfo(absOut).fileName()), 5000);
                    QTimer::singleShot(0, this, [this, pageTitle] { rebuildWorkspace(pageTitle); });
                };

                auto loadNormalSource = [this, uvSet, sk](QString* outPath, bool* outFlipGreen) -> QImage {
                    const Pbr::TextureSlotState nrmSlot = m_document.textureSlot(uvSet, sk("Normal"));
                    QString nrmPath = nrmSlot.path.trimmed();
                    if (nrmPath.isEmpty()) {
                        nrmPath = QFileDialog::getOpenFileName(this, tr("Select Source Normal Map"), m_recentDirectory,
                            tr("Textures (*.png *.tga *.dds *.tif *.tiff *.jpg *.webp *.bmp);;All Files (*.*)"));
                        if (nrmPath.isEmpty()) return {};
                    }
                    const QString resolved = TextureImage::resolvePath(nrmPath, m_textureRoot);
                    if (outPath) *outPath = resolved.isEmpty() ? nrmPath : resolved;
                    if (outFlipGreen) *outFlipGreen = nrmSlot.values.value(QStringLiteral("texSettings_geometry_normal")).toObject().value(QStringLiteral("flipGreen")).toBool(false);
                    return TextureImage::load(resolved.isEmpty() ? nrmPath : resolved, m_textureRoot);
                };

                auto deriveOutPath = [](const QString& srcAbs, const QString& suffix) -> QString {
                    const QFileInfo fi(srcAbs);
                    QString stem = fi.completeBaseName();
                    for (const QString& suf : {QStringLiteral("_geometry_normal"), QStringLiteral("_normal"), QStringLiteral("_norm"), QStringLiteral("_nrm"), QStringLiteral("_n"), QStringLiteral("_base_color"), QStringLiteral("_height")}) {
                        if (stem.endsWith(suf, Qt::CaseInsensitive) && stem.size() > suf.size()) {
                            stem.chop(suf.size());
                            break;
                        }
                    }
                    return QDir::cleanPath(fi.absoluteDir().filePath(stem + suffix + QStringLiteral(".png")));
                };

                // 0. Per-input Regeneration from Linked Legacy Source (.bgsmsrc / .bgemsrc)
                const QString linkedLegacy = m_document.setting(QStringLiteral("LegacySource"), QStringLiteral("file"), QString()).toString().trimmed();
                if (!linkedLegacy.isEmpty() && uvSet == QLatin1String("UV0")) {
                    menu.addAction(tr("Regenerate %1 from Legacy Source").arg(spec.title), this, [this, slotKey, swapKey = spec.swapKey, overrideKey = spec.overrideKey, paramName] {
                        regenerateFromLegacySource(slotKey, swapKey, overrideKey, paramName);
                    });
                    menu.addSeparator();
                }

                // 1. Contextual Generators
                if (paramName == QLatin1String("ambient_occlusion")) {
                    menu.addAction(tr("Generate AO from Normal Map…"), this, [=] {
                        QString nrmAbs; bool flipG = false;
                        const QImage nrmImg = loadNormalSource(&nrmAbs, &flipG);
                        if (nrmImg.isNull()) return;
                        const PreviewMesh activeMesh = m_preview ? m_preview->activeMesh() : PreviewMesh();
                        NormalToAo::NormalToAoDialog dlg(nrmImg, deriveOutPath(nrmAbs, QStringLiteral("_ambient_occlusion")), flipG, activeMesh, this);
                        if (dlg.exec() == QDialog::Accepted && !dlg.savedPath().isEmpty())
                            assignGeneratedFile(dlg.savedPath(), tr("Generate Ambient Occlusion"));
                    });
                } else if (paramName == QLatin1String("geometry_height")) {
                    menu.addAction(tr("Generate Height from Normal Map…"), this, [=] {
                        QString nrmAbs; bool flipG = false;
                        const QImage nrmImg = loadNormalSource(&nrmAbs, &flipG);
                        if (nrmImg.isNull()) return;
                        const QString outPath = QFileDialog::getSaveFileName(this, tr("Save Generated Height Map"),
                            deriveOutPath(nrmAbs, QStringLiteral("_geometry_height")), tr("PNG Image (*.png);;All Files (*.*)"));
                        if (outPath.isEmpty()) return;
                        QApplication::setOverrideCursor(Qt::WaitCursor);
                        const QImage hImg = NormalToAo::generateHeightFromNormal(nrmImg, !flipG, true);
                        const bool ok = !hImg.isNull() && hImg.save(outPath, "PNG", 90);
                        QApplication::restoreOverrideCursor();
                        if (ok) assignGeneratedFile(QDir::cleanPath(outPath), tr("Generate Height from Normal"));
                    });
                } else if (paramName == QLatin1String("curvature")) {
                    menu.addAction(tr("Generate Curvature from Normal Map…"), this, [=] {
                        QString nrmAbs; bool flipG = false;
                        const QImage nrmImg = loadNormalSource(&nrmAbs, &flipG);
                        if (nrmImg.isNull()) return;
                        const QString outPath = QFileDialog::getSaveFileName(this, tr("Save Generated Curvature Map"),
                            deriveOutPath(nrmAbs, QStringLiteral("_curvature")), tr("PNG Image (*.png);;All Files (*.*)"));
                        if (outPath.isEmpty()) return;
                        QApplication::setOverrideCursor(Qt::WaitCursor);
                        const QImage cImg = NormalToAo::generateCurvatureFromNormal(nrmImg, !flipG, true, 1.5f);
                        const bool ok = !cImg.isNull() && cImg.save(outPath, "PNG", 90);
                        QApplication::restoreOverrideCursor();
                        if (ok) assignGeneratedFile(QDir::cleanPath(outPath), tr("Generate Curvature from Normal"));
                    });
                } else if (paramName == QLatin1String("base_metalness")) {
                    menu.addAction(tr("Generate Smart Metalness Mask Starter…"), this, [=, this] {
                        const Pbr::TextureSlotState bcSlot = m_document.textureSlot(uvSet, sk("BaseColor"));
                        const Pbr::TextureSlotState rmaosSlot = m_document.textureSlot(uvSet, sk("Rmaos"));
                        const QString bcPath = bcSlot.path.trimmed();
                        const QString specPath = rmaosSlot.values.value(QStringLiteral("swapA")).toObject().value(QStringLiteral("path")).toString().trimmed();
                        const QString bcRes = bcPath.isEmpty() ? QString() : TextureImage::resolvePath(bcPath, m_textureRoot);
                        const QString spRes = specPath.isEmpty() ? QString() : TextureImage::resolvePath(specPath, m_textureRoot);
                        QImage bcImg = bcPath.isEmpty() ? QImage() : TextureImage::load(bcRes.isEmpty() ? bcPath : bcRes, m_textureRoot);
                        QImage spImg = specPath.isEmpty() ? QImage() : TextureImage::load(spRes.isEmpty() ? specPath : spRes, m_textureRoot);
                        QString refPath = !bcRes.isEmpty() ? bcRes : (!spRes.isEmpty() ? spRes : (!bcPath.isEmpty() ? bcPath : specPath));
                        if (bcImg.isNull() && spImg.isNull()) {
                            const QString picked = QFileDialog::getOpenFileName(this, tr("Select Base Color or Specular Mask"), m_recentDirectory,
                                tr("Textures (*.png *.tga *.dds *.tif *.tiff *.jpg *.webp *.bmp);;All Files (*.*)"));
                            if (picked.isEmpty()) return;
                            bcImg = TextureImage::load(picked, m_textureRoot);
                            refPath = picked;
                        }
                        if (bcImg.isNull() && spImg.isNull()) return;
                        NormalToAo::MetalnessStarterDialog dlg(bcImg, spImg, deriveOutPath(refPath, QStringLiteral("_base_metalness")), this);
                        if (dlg.exec() == QDialog::Accepted && !dlg.savedPath().isEmpty())
                            assignGeneratedFile(dlg.savedPath(), tr("Generate Metalness Mask Starter"));
                    });
                } else if (paramName == QLatin1String("geometry_normal")) {
                    menu.addAction(tr("Generate Normal from Height / Base Color…"), this, [=] {
                        const Pbr::TextureSlotState bcSlot = m_document.textureSlot(uvSet, sk("BaseColor"));
                        QString srcPath = bcSlot.path.trimmed();
                        if (srcPath.isEmpty()) {
                            srcPath = QFileDialog::getOpenFileName(this, tr("Select Source Height or Color Map"), m_recentDirectory,
                                tr("Textures (*.png *.tga *.dds *.tif *.tiff *.jpg *.webp *.bmp);;All Files (*.*)"));
                            if (srcPath.isEmpty()) return;
                        }
                        const QString resolved = TextureImage::resolvePath(srcPath, m_textureRoot);
                        const QImage srcImg = TextureImage::load(resolved.isEmpty() ? srcPath : resolved, m_textureRoot);
                        if (srcImg.isNull()) return;
                        const QString outPath = QFileDialog::getSaveFileName(this, tr("Save Generated Normal Map"),
                            deriveOutPath(resolved.isEmpty() ? srcPath : resolved, QStringLiteral("_geometry_normal")), tr("PNG Image (*.png);;All Files (*.*)"));
                        if (outPath.isEmpty()) return;
                        QApplication::setOverrideCursor(Qt::WaitCursor);
                        const QImage nImg = NormalToAo::generateNormalFromHeight(srcImg, 2.5f, true, true);
                        const bool ok = !nImg.isNull() && nImg.save(outPath, "PNG", 90);
                        QApplication::restoreOverrideCursor();
                        if (ok) assignGeneratedFile(QDir::cleanPath(outPath), tr("Generate Normal Map"));
                    });
                }

                // 2. Upscale & Quick Edits (when a texture is assigned)
                if (!menu.isEmpty()) menu.addSeparator();

                auto runQuickEdit = [this, curTexPath, assignGeneratedFile](const QString& title, const QString& suffix,
                                                                            std::function<QImage(const QImage&)> fn) {
                    const QString resolved = TextureImage::resolvePath(curTexPath, m_textureRoot);
                    const QString absSrc = resolved.isEmpty() ? curTexPath : resolved;
                    const QImage srcImg = TextureImage::load(absSrc, m_textureRoot);
                    if (srcImg.isNull()) {
                        QMessageBox::warning(this, tr("Texture Unavailable"), tr("Could not load:\n%1").arg(QDir::toNativeSeparators(absSrc)));
                        return;
                    }
                    const QFileInfo fi(absSrc);
                    const QString defOut = QDir::cleanPath(fi.absoluteDir().filePath(fi.completeBaseName() + suffix + QStringLiteral(".png")));
                    const QString outPath = QFileDialog::getSaveFileName(this, title, defOut, tr("PNG Image (*.png);;All Files (*.*)"));
                    if (outPath.isEmpty()) return;
                    QApplication::setOverrideCursor(Qt::WaitCursor);
                    const QImage edited = fn(srcImg);
                    const bool ok = !edited.isNull() && edited.save(outPath, "PNG", 90);
                    QApplication::restoreOverrideCursor();
                    if (ok) assignGeneratedFile(QDir::cleanPath(outPath), title);
                };

                QAction* actAiUp = menu.addAction(spec.isNormal
                    ? tr("AI Upscale Normal (4x-Normal-RG0 / BC7 / BC1)…")
                    : tr("AI Upscale (%1 Model)…").arg(spec.title), this, [=, this] {
                    const QString resolved = TextureImage::resolvePath(curTexPath, m_textureRoot);
                    const QString absSrc = resolved.isEmpty() ? curTexPath : resolved;
                    const TextureImage::Diagnostics diag = TextureImage::inspect(absSrc, m_textureRoot);
                    QSettings st;
                    QString cmd = st.value(QStringLiteral("Upscaler/command")).toString().trimmed();
                    QString model = NormalToAo::resolveUpscaleModel(st, paramName, diag.format);
                    if (cmd.isEmpty() || model.isEmpty()) {
                        const QString fmtHint = spec.isNormal
                            ? NormalToAo::classifySourceFormat(diag.format)
                            : QStringLiteral("Any");
                        if (!showSettingsDialog(3, paramName, fmtHint, allInputChoices)) return;
                        cmd = st.value(QStringLiteral("Upscaler/command")).toString().trimmed();
                        model = NormalToAo::resolveUpscaleModel(st, paramName, diag.format);
                        if (cmd.isEmpty() || model.isEmpty()) return;
                    }
                    const QFileInfo fi(absSrc);
                    const QString defOut = QDir::cleanPath(fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral("_4x.png")));
                    const QString outPath = QFileDialog::getSaveFileName(this, tr("Save AI-Upscaled Texture"), defOut, tr("PNG Image (*.png);;All Files (*.*)"));
                    if (outPath.isEmpty()) return;

                    QString fullCmd = cmd;
                    fullCmd.replace(QStringLiteral("{input}"), QDir::toNativeSeparators(absSrc));
                    fullCmd.replace(QStringLiteral("{output}"), QDir::toNativeSeparators(outPath));
                    fullCmd.replace(QStringLiteral("{model}"), QDir::toNativeSeparators(model));

                    QApplication::setOverrideCursor(Qt::WaitCursor);
                    QProcess proc;
                    proc.startCommand(fullCmd);
                    const bool finished = proc.waitForFinished(300000);
                    QApplication::restoreOverrideCursor();
                    if (!finished || proc.exitCode() != 0 || !QFileInfo::exists(outPath)) {
                        const QString errOut = QString::fromLocal8Bit(proc.readAllStandardError()).trimmed();
                        QMessageBox::critical(this, tr("AI Upscale Failed"),
                            tr("Command failed:\n%1\n\n%2").arg(fullCmd, errOut.left(600)));
                        return;
                    }
                    if (spec.isNormal && st.value(QStringLiteral("Upscaler/reconstructNormalZ"), true).toBool()) {
                        QImage up(outPath);
                        if (!up.isNull()) NormalToAo::reconstructNormalBlue(up).save(outPath, "PNG", 90);
                    }
                    assignGeneratedFile(QDir::cleanPath(outPath), tr("AI Upscale Texture"));
                });
                actAiUp->setEnabled(hasCurTex);

                QAction* actDown = menu.addAction(tr("Downscale 1/2x…"), this, [=, this] {
                    runQuickEdit(tr("Downscale 1/2x"), QStringLiteral("_half"),
                                 [isN = spec.isNormal](const QImage& img) { return NormalToAo::resizeTexture(img, 0.5, isN); });
                });
                actDown->setEnabled(hasCurTex);

                menu.addSeparator();

                QAction* actTile = menu.addAction(tr("Make Tileable (Seamless Blend)…"), this, [=] {
                    runQuickEdit(tr("Make Tileable"), QStringLiteral("_tile"),
                                 [isC = spec.isColor](const QImage& img) { return NormalToAo::makeTileableImage(img, isC); });
                });
                actTile->setEnabled(hasCurTex);

                if (!spec.isNormal) {
                    QAction* actAutoLvl = menu.addAction(tr("Auto-Levels / Normalize…"), this, [=] {
                        runQuickEdit(tr("Auto-Levels"), QStringLiteral("_norm"),
                                     [isC = spec.isColor](const QImage& img) { return NormalToAo::autoLevelsImage(img, isC); });
                    });
                    actAutoLvl->setEnabled(hasCurTex);

                    QAction* actInv = menu.addAction(tr("Invert Image…"), this, [=] {
                        runQuickEdit(tr("Invert Texture"), QStringLiteral("_inv"),
                                     [isC = spec.isColor](const QImage& img) { return NormalToAo::invertImage(img, isC); });
                    });
                    actInv->setEnabled(hasCurTex);
                } else {
                    QAction* actFlipG = menu.addAction(tr("Flip Green Channel (DX <-> GL)…"), this, [=] {
                        runQuickEdit(tr("Flip Normal Green"), QStringLiteral("_flipg"),
                                     [](const QImage& img) { return NormalToAo::flipGreenChannel(img); });
                    });
                    actFlipG->setEnabled(hasCurTex);

                    QAction* actReconZ = menu.addAction(tr("Reconstruct Normal Blue (Z) Channel…"), this, [=] {
                        runQuickEdit(tr("Reconstruct Normal Z"), QStringLiteral("_rgz"),
                                     [](const QImage& img) { return NormalToAo::reconstructNormalBlue(img); });
                    });
                    actReconZ->setEnabled(hasCurTex);
                }

                menu.addSeparator();
                menu.addAction(tr("Configure AI Upscaler Models…"), this, [this, allInputChoices] {
                    showSettingsDialog(3, {}, {}, allInputChoices);
                });

                menu.exec(globalPos);
            });
            connect(card, &OpenPbrInputCard::textureSettingsChanged, this, [this, uvSet](const QString& slotKey, const QString& paramName, const QJsonObject& settings) {
                applyDocumentChange(tr("Edit %1 Texture Settings").arg(paramName), [this, uvSet, slotKey, paramName, settings] {
                    Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                    const QString key = QStringLiteral("texSettings_") + paramName;
                    if (settings.isEmpty()) s.values.remove(key);
                    else s.values.insert(key, settings);
                    m_document.setTextureSlot(uvSet, slotKey, s);
                });
            });
            connect(card, &OpenPbrInputCard::linkChanged, this,
                [this, uvSet](const QString& slotKey, const QString& swapKey, const QString& overrideKey,
                              const QString& paramName, const QJsonObject& linkObj) {
                    applyDocumentChange(linkObj.isEmpty() ? tr("Unlink %1").arg(paramName) : tr("Link %1").arg(paramName), [&] {
                        Pbr::TextureSlotState s = m_document.textureSlot(uvSet, slotKey);
                        const QString linkKey = QStringLiteral("link_") + paramName;
                        if (linkObj.isEmpty()) {
                            s.values.remove(linkKey);
                            if (swapKey.isEmpty()) s.path.clear();
                            else s.values.remove(swapKey);
                            if (!overrideKey.isEmpty()) s.values.insert(overrideKey, true);
                        } else {
                            s.enabled = true;
                            s.values.insert(paramName + QStringLiteral("_enabled"), true);
                            s.values.insert(linkKey, linkObj);
                            if (!overrideKey.isEmpty()) s.values.insert(overrideKey, false);
                            const QString absPath = linkObj.value(QStringLiteral("path")).toString();
                            const QString swz = linkObj.value(QStringLiteral("swizzle")).toString(QStringLiteral("r")).toUpper();
                            if (swapKey.isEmpty()) {
                                s.path = absPath;
                            } else {
                                s.values.insert(swapKey, QJsonObject{{QStringLiteral("path"), absPath}, {QStringLiteral("channel"), swz.left(1)}});
                                if (paramName == QLatin1String("geometry_height"))
                                    s.values.insert(QStringLiteral("geometry_height_in_blue"), true);
                                if (paramName == QLatin1String("curvature"))
                                    s.values.insert(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("Curvature"));
                                if (paramName == QLatin1String("porosity"))
                                    s.values.insert(QStringLiteral("rmaos_alpha_carries"), QStringLiteral("Porosity"));
                            }
                        }
                        m_document.setTextureSlot(uvSet, slotKey, s);
                    });
                });
            return card;
        };

        auto cards = std::make_shared<QVector<OpenPbrInputCard*>>();
        if (!activeSpecs.isEmpty()) {
            addGroupTitle(page.content, tr("ACTIVE INPUTS"));
            for (const OpenPbrInputSpec& spec : activeSpecs) {
                OpenPbrInputCard* c = buildCard(spec);
                page.content->addWidget(c);
                cards->append(c);
            }
        }
        if (!inactiveSpecs.isEmpty()) {
            addGroupTitle(page.content, tr("INACTIVE INPUTS"));
            auto* inactiveHost = new QWidget(page.page);
            auto* inactiveLay = new QVBoxLayout(inactiveHost);
            inactiveLay->setContentsMargins(0, 0, 0, 0);
            inactiveLay->setSpacing(6);
            page.content->addWidget(inactiveHost);

            auto nextIdx = std::make_shared<int>(0);
            auto pumpPtr = std::make_shared<std::function<void()>>();
            QPointer<QWidget> hostPtr(inactiveHost);
            QPointer<QCheckBox> enabledOnlyPtr(enabledOnly);
            *pumpPtr = [hostPtr, inactiveLay, inactiveSpecs, nextIdx, buildCard, cards, enabledOnlyPtr, pumpPtr]() {
                if (!hostPtr) { *pumpPtr = nullptr; return; }
                constexpr int kBatch = 6;
                const int end = std::min(int(inactiveSpecs.size()), *nextIdx + kBatch);
                for (int i = *nextIdx; i < end; ++i) {
                    OpenPbrInputCard* c = buildCard(inactiveSpecs[i]);
                    if (enabledOnlyPtr && enabledOnlyPtr->isChecked() && !c->isInputActive())
                        c->setVisible(false);
                    inactiveLay->addWidget(c);
                    cards->append(c);
                }
                *nextIdx = end;
                if (*nextIdx < inactiveSpecs.size())
                    QTimer::singleShot(16, hostPtr, *pumpPtr);
                else
                    *pumpPtr = nullptr;
            };
            QTimer::singleShot(16, inactiveHost, *pumpPtr);
        }
        auto* addCustomBtn = new QPushButton(tr("+ Add Custom Texture…"), page.page);
        addCustomBtn->setToolTip(tr("Add a custom texture input (custom_<name>) with your chosen channel layout and DDS compression."));
        connect(addCustomBtn, &QPushButton::clicked, this, [this, uvSet, prefix, pageTitle] {
            QDialog dlg(this);
            dlg.setWindowTitle(tr("Add Custom Texture Input"));
            dlg.resize(420, 150);
            auto* lay = new QVBoxLayout(&dlg);
            auto* form = new QFormLayout();
            auto* nameEdit = new QLineEdit(&dlg);
            nameEdit->setPlaceholderText(tr("e.g. burn_mask, camo_pattern, flow_map"));
            auto* typeCombo = new QComboBox(&dlg);
            typeCombo->addItems({
                tr("Scalar / Mask (1ch Linear — BC4)"),
                tr("Color (3ch sRGB — BC7 sRGB)"),
                tr("Color + Alpha (4ch sRGB — BC7 sRGB)"),
                tr("Normal / Vector (2ch Linear RG — BC5)"),
                tr("Data (3ch Linear RGB — BC7)"),
                tr("Data (4ch Linear RGBA — BC7)")
            });
            form->addRow(tr("Name (custom_…)"), nameEdit);
            form->addRow(tr("Format / Channels"), typeCombo);
            lay->addLayout(form);
            auto* btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
            connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
            connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
            lay->addWidget(btns);
            nameEdit->setFocus();
            if (dlg.exec() != QDialog::Accepted) return;

            QString clean;
            for (QChar ch : nameEdit->text().trimmed().toLower()) {
                if (ch.isLetterOrNumber() || ch == QLatin1Char('_')) clean.append(ch);
                else if (ch == QLatin1Char(' ') || ch == QLatin1Char('-')) clean.append(QLatin1Char('_'));
            }
            if (clean.startsWith(QStringLiteral("custom_"))) clean = clean.mid(7);
            while (clean.startsWith(QLatin1Char('_'))) clean.remove(0, 1);
            if (clean.isEmpty()) return;

            const QString slotKey = prefix + QStringLiteral("Custom_") + clean;
            const QString typeStr = typeCombo->currentText();
            applyDocumentChange(tr("Add Custom Texture %1").arg(clean), [this, uvSet, slotKey, clean, typeStr] {
                Pbr::TextureSlotState st = m_document.textureSlot(uvSet, slotKey);
                st.enabled = true;
                st.values.insert(QStringLiteral("custom_name"), clean);
                st.values.insert(QStringLiteral("custom_type"), typeStr);
                m_document.setTextureSlot(uvSet, slotKey, st);
            });
            QTimer::singleShot(0, this, [this, pageTitle] { rebuildWorkspace(pageTitle); });
        });
        page.content->addWidget(addCustomBtn);
        const auto updateFilter = [enabledOnly, cards] {
            for (OpenPbrInputCard* c : *cards) c->setVisible(!enabledOnly->isChecked() || c->isInputActive());
        };
        connect(enabledOnly, &QCheckBox::toggled, this, [updateFilter](bool) { updateFilter(); });
        connect(expandAll, &QAction::triggered, this, [cards] { for (auto* c : *cards) c->setExpanded(true); });
        connect(collapseAll, &QAction::triggered, this, [cards] { for (auto* c : *cards) c->setExpanded(false); });
        useTextureChannels->setVisible(false);
        useConstantChannels->setVisible(false);
        page.content->addStretch();
        return page.page;
    }

    QVector<TextureSlotWidget*> inputs;
    for (const TextureSlotSpec& spec : textureSlotsFor(m_document.shaderMode(), uvSet))
        inputs.append(addTextureSlot(page.content, uvSet, spec));
    const auto updateFilter = [enabledOnly, inputs] {
        for (TextureSlotWidget* input : inputs) input->setVisible(!enabledOnly->isChecked() || input->isSlotEnabled());
    };
    connect(enabledOnly, &QCheckBox::toggled, this, [updateFilter](bool) { updateFilter(); });
    for (TextureSlotWidget* input : inputs)
        connect(input, &TextureSlotWidget::stateChanged, this, [updateFilter](const QString&, const QString&, const Pbr::TextureSlotState&) { updateFilter(); });
    const auto applyOverrideMode = [this, inputs, uvSet](bool overrideChannels) {
        applyDocumentChange(overrideChannels ? tr("Enable constant overrides in %1").arg(uvSet) : tr("Use available texture channels in %1").arg(uvSet),
            [this, inputs, overrideChannels] {
                for (TextureSlotWidget* input : inputs)
                    if (input->hasChannelSources())
                        m_document.setTextureSlot(input->uvSet(), input->key(), input->stateWithAllChannelSources(overrideChannels));
            });
        rebuildWorkspace(m_currentPage);
    };
    connect(useTextureChannels, &QAction::triggered, this, [applyOverrideMode] { applyOverrideMode(false); });
    connect(useConstantChannels, &QAction::triggered, this, [applyOverrideMode] { applyOverrideMode(true); });
    const auto applyExpanded = [this, inputs](bool expanded) {
        applyDocumentChange(expanded ? tr("Expand all texture inputs") : tr("Collapse all texture inputs"),
            [this, inputs, expanded] {
                for (TextureSlotWidget* input : inputs) {
                    Pbr::TextureSlotState state = input->state();
                    state.expanded = expanded;
                    m_document.setTextureSlot(input->uvSet(), input->key(), state);
                }
            });
        rebuildWorkspace(m_currentPage);
    };
    connect(expandAll, &QAction::triggered, this, [applyExpanded] { applyExpanded(true); });
    connect(collapseAll, &QAction::triggered, this, [applyExpanded] { applyExpanded(false); });
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createUvMappingPage()
{
    auto page = createPage(tr("UV Mapping"), tr("Coordinate sources, transforms, address modes, animation, and NIF controller bindings for every texture layer."));
    {
        auto* hsCard = new QFrame(page.page);
        hsCard->setObjectName(QStringLiteral("Card"));
        hsCard->setProperty("searchText", tr("hotspot layout trim sheet atlas rect .hotspot"));
        auto* hsLay = new QHBoxLayout(hsCard);
        hsLay->setContentsMargins(10, 7, 10, 7);
        hsLay->setSpacing(6);
        auto* hsTitle = new QLabel(tr("Hotspot layout"), hsCard);
        hsTitle->setObjectName(QStringLiteral("SectionTitle"));
        hsLay->addWidget(hsTitle);
        const QString hsPath = m_document.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString();
        auto* hsField = new QLineEdit(hsPath, hsCard);
        hsField->setReadOnly(true);
        hsField->setPlaceholderText(tr("No .hotspot file linked"));
        hsLay->addWidget(hsField, 1);
        auto* hsBtn = new QPushButton(tr("Edit Hotspots…"), hsCard);
        hsBtn->setProperty("inspectOnly", true);
        connect(hsBtn, &QPushButton::clicked, this, [this] { showHotspotsDialog(); });
        hsLay->addWidget(hsBtn);
        if (!hsPath.isEmpty() && !isCompiledReadOnly()) {
            auto* clearBtn = new QPushButton(tr("Clear"), hsCard);
            connect(clearBtn, &QPushButton::clicked, this, [this] {
                applyDocumentChange(tr("Clear Hotspot Layout"), [this] {
                    m_document.clearSettingGroup(QStringLiteral("Hotspots"));
                });
                rebuildWorkspace(m_currentPage);
            });
            hsLay->addWidget(clearBtn);
        }
        page.content->addWidget(hsCard);
    }
    const auto addLayer = [this, &page](const QString& uvSet, const QString& title, int layer) {
        addGroupTitle(page.content, title);
        addSettingsCard(page.content, uvSet, tr("Coordinate transform"), coordinateFields(layer));
        addSettingsCard(page.content, uvSet + QStringLiteral("/Animation"), tr("UV animation and controller binding"), {
            numberField("scrollU", "Scroll speed U", 0.0, -1000.0, 1000.0, 0.001, "Horizontal coordinate motion per second."),
            numberField("scrollV", "Scroll speed V", 0.0, -1000.0, 1000.0, 0.001, "Vertical coordinate motion per second."),
            numberField("rotationSpeed", "Rotation speed", 0.0, -1000.0, 1000.0, 0.01, "Coordinate rotation per second.", 2, "°/s"),
            numberField("phase", "Animation phase", 0.0, -1000.0, 1000.0, 0.001, "Initial time or phase offset."),
            textField("controller", "NIF controller binding", "", "Optional controller or animation-parameter binding for this coordinate set.")
        });
        addSettingsCard(page.content, uvSet + QStringLiteral("/Oscillation"), tr("Oscillation (breathing)"), {
            choiceField("waveform", "Waveform", "Sine", {"Sine", "Triangle", "Pulse", "Breathing"}, "Periodic waveform driving every oscillation target on this layer. Breathing is an eased sine with organic, fuller crests."),
            numberField("frequency", "Frequency", 0.0, 0.0, 20.0, 0.01, "Oscillation cycles per second; zero disables the oscillator.", 4, " Hz"),
            numberField("phase", "Phase", 0.0, 0.0, 1.0, 0.005, "Cycle offset so layers can breathe out of sync."),
            numberField("duty", "Pulse duty", 0.5, 0.05, 0.95, 0.005, "Pulse waveform only: fraction of the cycle spent high."),
            numberField("scaleAmplitude", "Scale amplitude", 0.0, 0.0, 1.0, 0.005, "UV scale swell around the authored scale — the classic breathing effect."),
            numberField("offsetAmplitudeU", "Offset amplitude U", 0.0, 0.0, 4.0, 0.005, "Horizontal sway distance in UV units."),
            numberField("offsetAmplitudeV", "Offset amplitude V", 0.0, 0.0, 4.0, 0.005, "Vertical sway distance in UV units."),
            numberField("rotationAmplitude", "Rotation amplitude", 0.0, 0.0, 180.0, 0.1, "Rotational wobble around the authored rotation.", 2, "°"),
            numberField("emissiveAmplitude", "Emissive amplitude", 0.0, 0.0, 4.0, 0.005, "Pulses this layer's emissive intensity (glow breathing)."),
            numberField("coverageAmplitude", "Coverage amplitude", 0.0, 0.0, 1.0, 0.005, "Pulses layer coverage; on the primary layer this pulses opacity."),
            numberField("normalAmplitude", "Normal amplitude", 0.0, 0.0, 1.0, 0.005, "Pulses normal-map strength so surface detail swells and relaxes.")
        });
    };
    const auto addCompositionCard = [this, &page](const QString& uvSet, const QString& layerName, const QString& baseAlphaSource) {
        addSettingsCard(page.content, uvSet + QStringLiteral("/Composition"), tr("%1 layer composition & culling").arg(layerName), {
            choiceField("coverageMode", "Coverage mode", "Multiply", {"Vertex Only", "Multiply", "Pattern Reveal", "Height Blend"}, "Combines broad vertex-painted coverage with texture-authored breakup. Height Blend compares the layers' Normal+Height blue channels so the overlay settles into recesses first; enable \"B contains height\" on the participating Normal inputs. Without height data it behaves like Multiply."),
            choiceField("vertexChannel", "Vertex paint channel", "Red", {"Red", "Green", "Blue", "Alpha", "None"}, QStringLiteral("Vertex-color channel carrying broad %1 UV coverage.").arg(layerName)),
            choiceField("pattern", "Pattern source", "Constant", {"Layer Coverage R", baseAlphaSource, "Constant"}, "High-frequency pattern used to reveal or break up the layer. Height Blend coverage is the physically-motivated default breakup; use a dedicated Layer Coverage texture for art-directed patterns height cannot express."),
            numberField("constantCoverage", "Constant pattern", 1.0, 0.0, 1.0, 0.005, "Pattern coverage used when Pattern source is Constant."),
            numberField("bias", "Pattern bias", 0.0, -1.0, 1.0, 0.002, "Moves the reveal threshold."),
            numberField("contrast", "Pattern contrast", 1.0, 0.0, 16.0, 0.01, "Sharpens or softens the pattern."),
            numberField("edgeSoftness", "Edge softness", 0.1, 0.0, 1.0, 0.005, "Controls the transition width between layers."),
            toggleField("sparseSampling", "Skip empty regions", true, QStringLiteral("Allows coherent zero-coverage areas to avoid %1 UV texture samples.").arg(layerName))
        });
        const QString patternSource = m_document.setting(uvSet + QStringLiteral("/Composition"), QStringLiteral("pattern"), QStringLiteral("Constant")).toString();
        setSettingEditorsEnabled(page.page, uvSet + QStringLiteral("/Composition"),
            {QStringLiteral("constantCoverage")}, patternSource == QStringLiteral("Constant"));
    };
    addLayer(QStringLiteral("UV0"), tr("PRIMARY UV TEXTURES"), 0);
    addLayer(QStringLiteral("UV1"), tr("SECONDARY UV TEXTURES"), 1);
    addCompositionCard(QStringLiteral("UV1"), tr("Secondary"), QStringLiteral("Secondary Base Alpha"));
    addLayer(QStringLiteral("UV2"), tr("TERTIARY UV TEXTURES"), 2);
    addCompositionCard(QStringLiteral("UV2"), tr("Tertiary"), QStringLiteral("Tertiary Base Alpha"));
    for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
        const QString source = m_document.setting(set, QStringLiteral("source"),
            set == QStringLiteral("UV0") ? QStringLiteral("Mesh UV0") : QStringLiteral("Mesh UV1")).toString();
        const bool planar = source.contains(QStringLiteral("Planar"));
        setSettingEditorsEnabled(page.page, set, {QStringLiteral("projectionAxis"), QStringLiteral("triplanarBlend")}, planar);
    }
    page.content->addStretch();
    return page.page;
}

TextureSlotWidget* MainWindow::addTextureSlot(QVBoxLayout* layout, const QString& uvSet, const TextureSlotSpec& spec)
{
    auto state = m_document.textureSlot(uvSet, spec.key);
    if (uvSet == QLatin1String("UV0") && spec.key == QLatin1String("primarySubsurface") && m_document.thinWalled())
        state.values.insert(QStringLiteral("geometry_thin_walled"), true);
    auto* widget = new TextureSlotWidget(uvSet, spec, state, m_textureRoot, layout->parentWidget());
    if (m_document.textureSet(uvSet).contains(spec.key) && widget->state().toJson() != state.toJson()) {
        const bool wasModified = m_document.modified();
        m_document.setTextureSlot(uvSet, spec.key, widget->state());
        m_document.setModified(wasModified);
    }
    widget->setAdvancedVisible(m_advancedInterface);
    widget->setProperty("searchText", spec.name + QStringLiteral(" ") + spec.format);
    connect(widget, &TextureSlotWidget::stateChanged, this, [this](const QString& set, const QString& key, const Pbr::TextureSlotState& value) {
        // Per-slot description: better undo labels, and drag merging never
        // collapses edits from different inputs.
        const bool thinBefore = m_document.thinWalled();
        applyDocumentChange(tr("Edit %1/%2").arg(set, key), [this, set, key, value] { m_document.setTextureSlot(set, key, value); });
        if (set == QLatin1String("UV0") && key == QLatin1String("primarySubsurface") && m_document.thinWalled() != thinBefore)
            QTimer::singleShot(0, this, [this] { rebuildWorkspace(m_currentPage); });
    });
    connect(widget, &TextureSlotWidget::inspectRequested, m_preview, &MaterialPreviewWidget::inspectTexture);
    connect(widget, &TextureSlotWidget::resetRequested, this, [this](const QString& set, const QString& key) {
        applyDocumentChange(tr("Reset texture input"), [this, set, key] { m_document.removeTextureSlot(set, key); });
        rebuildWorkspace(m_currentPage);
    });
    connect(widget, &TextureSlotWidget::pasteRequested, this, [this](const QString& set, const QString& key, const Pbr::TextureSlotState& state) {
        applyDocumentChange(tr("Paste texture input"), [this, set, key, state] { m_document.setTextureSlot(set, key, state); });
        rebuildWorkspace(m_currentPage);
    });
    connect(widget, &TextureSlotWidget::companionTexturesRequested, this,
        &MainWindow::assignCompanionTextures);
    layout->addWidget(widget);
    return widget;
}

void MainWindow::assignCompanionTextures(const QString& uvSet, const QString& sourceKey, const QString& absolutePath)
{
    if (uvSet != QStringLiteral("UV0") && uvSet != QStringLiteral("UV1") && uvSet != QStringLiteral("UV2")) return;
    const QFileInfo sourceInfo(absolutePath);
    const QString base = companionBaseName(sourceInfo.fileName());
    if (base.isEmpty()) return;
    const QDir directory = sourceInfo.absoluteDir();
    const QFileInfoList files = directory.entryInfoList(
        {QStringLiteral("*.dds"), QStringLiteral("*.tga"), QStringLiteral("*.png"), QStringLiteral("*.jpg"),
         QStringLiteral("*.jpeg"), QStringLiteral("*.bmp")}, QDir::Files | QDir::Readable);

    QMap<QString, QString> candidates;
    for (const TextureSlotSpec& spec : textureSlotsFor(m_document.shaderMode(), uvSet)) {
        if (spec.key == sourceKey) continue;
        const QStringList suffixes = companionSuffixes(spec.key);
        if (suffixes.isEmpty()) continue;
        const Pbr::TextureSlotState existing = m_document.textureSlot(uvSet, spec.key);
        if (!existing.path.trimmed().isEmpty()) continue;
        for (const QString& suffix : suffixes) {
            const QString wanted = base + suffix;
            for (const QFileInfo& file : files) {
                if (file.completeBaseName().compare(wanted, Qt::CaseInsensitive) == 0) {
                    candidates.insert(spec.key, file.absoluteFilePath());
                    break;
                }
            }
            if (candidates.contains(spec.key)) break;
        }
    }
    if (candidates.isEmpty()) {
        statusBar()->showMessage(tr("No unfilled companion textures were found in %1.").arg(directory.dirName()), 5000);
        return;
    }

    QStringList found;
    for (auto it = candidates.cbegin(); it != candidates.cend(); ++it)
        found.append(QStringLiteral("%1 → %2").arg(it.key(), QFileInfo(it.value()).fileName()));
    applyDocumentChange(tr("Assign companion textures"), [this, uvSet, candidates] {
        for (auto it = candidates.cbegin(); it != candidates.cend(); ++it) {
            const QString authoredPath = TextureImage::authoredPathForFile(it.value(), m_textureRoot);
            Pbr::TextureSlotState state = m_document.textureSlot(uvSet, it.key());
            state.enabled = true;
            state.expanded = true;
            state.path = authoredPath;
            m_document.setTextureSlot(uvSet, it.key(), state);
        }
    });
    rebuildWorkspace(m_currentPage);
    statusBar()->showMessage(tr("Assigned %1 companion texture(s): %2")
        .arg(candidates.size()).arg(found.join(QStringLiteral(", "))), 7000);
}

void MainWindow::addGroupTitle(QVBoxLayout* layout, const QString& title)
{
    auto* label = new QLabel(title, layout->parentWidget());
    label->setObjectName(QStringLiteral("GroupTitle"));
    layout->addWidget(label);
}

QFrame* MainWindow::addSettingsCard(QVBoxLayout* layout, const QString& section, const QString& title, const QVector<FieldSpec>& fields)
{
    auto* card = new QFrame(layout->parentWidget());
    card->setObjectName(QStringLiteral("Card"));
    card->setProperty("settingSection", section);
    QString searchText = title;
    auto* outer = new QVBoxLayout(card);
    outer->setContentsMargins(8, 5, 8, 5);
    outer->setSpacing(6);
    auto* header = new QHBoxLayout();
    auto* heading = new QLabel(title, card);
    heading->setObjectName(QStringLiteral("SectionTitle"));
    header->addWidget(heading, 1);
    auto* reset = new QToolButton(card);
    reset->setText(tr("Reset"));
    reset->setToolTip(tr("Restore every setting in this group to its default."));
    header->addWidget(reset);
    outer->addLayout(header);
    auto* form = new QFormLayout();
    form->setHorizontalSpacing(6);
    form->setVerticalSpacing(6);
    for (const FieldSpec& field : fields) {
        auto* label = new QLabel(field.label, card);
        label->setObjectName(QStringLiteral("Muted"));
        label->setToolTip(field.tooltip);
        QWidget* editor = createSettingEditor(section, field);
        editor->setToolTip(field.tooltip + tr("\nCtrl+Backspace resets this value to its default."));
        form->addRow(label, editor);
        searchText += QStringLiteral(" ") + field.label + QStringLiteral(" ") + field.tooltip;
    }
    outer->addLayout(form);
    connect(reset, &QToolButton::clicked, this, [this, section] {
        applyDocumentChange(tr("Reset %1").arg(section), [this, section] {
            m_document.clearSettingGroup(section);
        });
        rebuildWorkspace(m_currentPage);
    });
    card->setProperty("searchText", searchText);
    layout->addWidget(card);
    return card;
}

QWidget* MainWindow::createSettingEditor(const QString& section, const FieldSpec& field)
{
    const QJsonValue value = m_document.setting(section, field.key, field.defaultValue);
    const auto identify = [&section, &field](QWidget* editor) {
        editor->setProperty("settingSection", section);
        editor->setProperty("settingKey", field.key);
        return editor;
    };
    // Rebuild requests are queued so the editor emitting the signal is never
    // destroyed mid-emit; rebuildWorkspace preserves page and scroll position.
    const auto queueRebuild = [this] {
        QTimer::singleShot(0, this, [this] { rebuildWorkspace(m_currentPage); });
    };
    if (field.type == FieldType::Number) {
        auto* editor = new DragNumericEdit(this);
        editor->setRange(field.minimum, field.maximum);
        editor->setSingleStep(field.step);
        editor->setDragSensitivity(field.step);
        editor->setDecimals(field.decimals);
        editor->setSuffix(field.suffix);
        editor->setValue(value.toDouble(field.defaultValue.toDouble()));
        installDefaultReset(editor, field.defaultValue);
        connect(editor, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, section, key = field.key, rebuild = field.rebuildOnChange, queueRebuild](double number) {
            applyDocumentChange(tr("Edit %1/%2").arg(section, key), [this, section, key, number] { m_document.setSetting(section, key, number); });
            if (rebuild) queueRebuild();
        });
        return identify(editor);
    }
    if (field.type == FieldType::Toggle) {
        auto* editor = new QCheckBox(this);
        editor->setChecked(value.toBool(field.defaultValue.toBool()));
        installDefaultReset(editor, field.defaultValue);
        connect(editor, &QCheckBox::toggled, this, [this, section, key = field.key, rebuild = field.rebuildOnChange, queueRebuild](bool checked) {
            applyDocumentChange(tr("Toggle %1/%2").arg(section, key), [this, section, key, checked] { m_document.setSetting(section, key, checked); });
            if (rebuild || key == QStringLiteral("expertMode") || key == QStringLiteral("specularAa")
                || (section == QStringLiteral("Landscape/AntiTiling") && key == QStringLiteral("enabled"))) queueRebuild();
        });
        return identify(editor);
    }
    if (field.type == FieldType::Choice) {
        auto* editor = new QComboBox(this);
        WheelFocusGuard::install(editor);
        editor->addItems(field.choices);
        editor->setCurrentText(value.toString(field.defaultValue.toString()));
        installDefaultReset(editor, field.defaultValue);
        connect(editor, &QComboBox::currentTextChanged, this, [this, section, key = field.key, rebuild = field.rebuildOnChange, queueRebuild](const QString& text) {
            applyDocumentChange(tr("Change %1/%2").arg(section, key), [this, section, key, text] { m_document.setSetting(section, key, text); });
            if (rebuild
                || (section == QStringLiteral("Geometry/Source") && key == QStringLiteral("source"))
                || section == QStringLiteral("Transparency/Composition")
                || (section == QStringLiteral("Transparency/Depth") && key == QStringLiteral("sort"))
                || section.startsWith(QStringLiteral("DynamicNormals/"))
                || section == QStringLiteral("Vegetation/Profile")
                || section == QStringLiteral("UV1/Composition")
                || section == QStringLiteral("UV2/Composition")
                || ((section == QStringLiteral("UV0") || section == QStringLiteral("UV1") || section == QStringLiteral("UV2")) && key == QStringLiteral("source")))
                queueRebuild();
        });
        return identify(editor);
    }
    if (field.type == FieldType::Color) {
        auto* editor = new ColorEdit(QColor(value.toString(field.defaultValue.toString())), field.colorAlpha, this);
        installDefaultReset(editor, field.defaultValue);
        connect(editor, &ColorEdit::colorChanged, this, [this, section, key = field.key, alpha = field.colorAlpha, rebuild = field.rebuildOnChange, queueRebuild](const QColor& color) {
            const QString text = color.name(alpha ? QColor::HexArgb : QColor::HexRgb).toUpper();
            applyDocumentChange(tr("Change %1/%2 color").arg(section, key), [this, section, key, text] { m_document.setSetting(section, key, text); });
            if (rebuild) queueRebuild();
        });
        return identify(editor);
    }
    // Text commits on editing-finished (matching the texture path field), not
    // per keystroke: one document change and one undo entry per edit.
    auto* editor = new QLineEdit(value.toString(field.defaultValue.toString()), this);
    installDefaultReset(editor, field.defaultValue);
    connect(editor, &QLineEdit::editingFinished, this, [this, editor, section, key = field.key, fallback = field.defaultValue, rebuild = field.rebuildOnChange, queueRebuild] {
        const QString text = editor->text();
        if (m_document.setting(section, key, fallback).toString(fallback.toString()) == text) return;
        applyDocumentChange(tr("Edit %1/%2").arg(section, key), [this, section, key, text] { m_document.setSetting(section, key, text); });
        if (rebuild) queueRebuild();
    });
    return identify(editor);
}


QWidget* MainWindow::createShadingPage()
{
    const auto mode = m_document.shaderMode();
    auto page = createPage(tr("%1 Shading").arg(Pbr::shaderModeName(mode)), Pbr::shaderModeDescription(mode));
    if (mode == Pbr::ShaderMode::UnlitEffect) {
        addSettingsCard(page.content, QStringLiteral("Shading/Unlit"), tr("Unlit output"), {
            numberField("intensity", "Output intensity", 1.0, 0.0, 1000.0, 0.01, "Scales the final unlit color."),
            toggleField("vertexColor", "Multiply vertex color", true, "Multiplies the output by particle or mesh vertex color."),
            toggleField("exposure", "Apply scene exposure", true, "Passes the unlit result through scene exposure and tone mapping.")
        });
    } else {
        addSettingsCard(page.content, QStringLiteral("Shading/Core"), tr("Core shading"), {
            choiceField("normalSpace", "Normal space", "Tangent", {"Tangent", "Model", "World"}, "Space used to decode the primary normal."),
            numberField("normalStrength", "Final normal multiplier", 1.0, 0.0, 8.0, 0.01, "Final multiplier applied after every texture-specific normal strength."),
            toggleField("twoSided", "Two sided", m_document.thinWalled() || mode == Pbr::ShaderMode::HairSurface, "Renders both sides of thin geometry."),
            toggleField("energyConservation", "Energy conservation", true, "Prevents diffuse and specular lobes from producing more reflected energy than they receive."),
            toggleField("specularAa", "Specular anti-aliasing", true, "Folds normal-map variance into roughness at distance so dense detail stops sparkling and crawling."),
            numberField("specularAaStrength", "Specular AA strength", 1.0, 0.0, 4.0, 0.01, "Scales how much screen-space normal variance widens the specular lobe.")
        });
        setSettingEditorsEnabled(page.page, QStringLiteral("Shading/Core"), {QStringLiteral("specularAaStrength")},
            m_document.setting(QStringLiteral("Shading/Core"), QStringLiteral("specularAa"), true).toBool());
    }

    if (mode == Pbr::ShaderMode::GlassSurface || mode == Pbr::ShaderMode::AllFeatures) {
        addSettingsCard(page.content, QStringLiteral("Shading/BottleLiquid"), tr("Bottle liquid"), {
            toggleField("enabled", "Liquid in the container", false, "Fakes liquid with a clipped fill plane, sloshing spring, meniscus, and depth absorption — no fluid simulation. The runtime drives the slosh from object motion; the preview reacts to the Object Transform controls."),
            numberField("fillLevel", "Fill level", 0.6, 0.0, 1.0, 0.005, "Liquid height as a fraction of the mesh bounds."),
            colorField("color", "Liquid color", "#7A3B12", "Liquid tint (Nuka-Cola amber by default)."),
            numberField("absorption", "Depth darkening", 0.6, 0.0, 1.0, 0.005, "How quickly the liquid darkens with depth below the surface."),
            colorField("meniscusColor", "Meniscus color", "#D9945A", "Bright line where the liquid surface meets the glass."),
            numberField("meniscusWidth", "Meniscus width", 0.02, 0.001, 0.25, 0.001, "Height of the meniscus band."),
            numberField("surfaceBrightness", "Surface brightness", 1.15, 0.0, 4.0, 0.01, "Shading boost of the flat liquid surface cap."),
            numberField("wobbleFrequency", "Wobble frequency", 4.0, 0.5, 20.0, 0.05, "Spring frequency of the slosh oscillation."),
            numberField("wobbleDamping", "Wobble damping", 0.25, 0.01, 2.0, 0.005, "How quickly sloshing settles."),
            numberField("maxTilt", "Max tilt", 25.0, 0.0, 60.0, 0.5, "Clamp on the liquid surface tilt.", 1, "°")
        });
    }
    if (mode == Pbr::ShaderMode::WaterSurface || mode == Pbr::ShaderMode::AllFeatures) {
        addSettingsCard(page.content, QStringLiteral("Shading/Water"), tr("Water optics"), {
            numberField("ior", "Index of refraction", 1.333, 1.0, 2.0, 0.001, "Physical water IOR."),
            numberField("absorptionDistance", "Absorption distance", 300.0, 0.01, 100000.0, 1.0, "Depth over which water reaches its absorption color."),
            numberField("scattering", "Scattering", 0.25, 0.0, 10.0, 0.01, "Light redirected through suspended material."),
            numberField("reflectionStrength", "Reflection strength", 1.0, 0.0, 4.0, 0.01, "Scales environment and screen-space reflection."),
            toggleField("shoreFoam", "Shore foam", true, "Generates foam from water/scene depth intersections.")
        });
    }
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createGeometryPage()
{
    const bool landscape = m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface;
    auto page = createPage(tr("Height & Geometry"), tr("The Separate Height texture is authored in Primary or Secondary UV. This page selects the source and controls the algorithms that consume it."));
    const QStringList sources = landscape
        ? QStringList{"None", "Landscape Normal Blue", "Landscape Separate Height"}
        : QStringList{"None", "Primary Normal Blue", "Primary Separate Height", "Secondary Normal Blue", "Secondary Separate Height"};
    addSettingsCard(page.content, QStringLiteral("Geometry/Source"), tr("Shared height source"), {
        choiceField("source", "Source", "None", sources, "Selects valid height data used by parallax and displacement."),
        toggleField("invert", "Invert", false, "Reverses high and low height values."),
        numberField("center", "Center", 0.5, 0.0, 1.0, 0.005, "Texture value treated as the undisplaced surface."),
        numberField("bias", "Bias", 0.0, -1.0, 1.0, 0.002, "Adds a constant to decoded height.")
    });
    addSettingsCard(page.content, QStringLiteral("Geometry/Parallax"), tr("Parallax mapping"), {
        toggleField("enabled", "Enabled", false, "Offsets texture sampling according to view direction. Existing materials migrate to Offset mode."),
        choiceField("mode", "Algorithm", "Offset", {"Offset", "Parallax Occlusion Mapping", "Self-Shadowed POM"}, "Offset is one sample; POM ray-marches the height field; Self-Shadowed POM also traces the key light."),
        choiceField("quality", "Quality", "High", {"Low", "Medium", "High", "Ultra"}, "Controls the adaptive view and light ray step counts unless Custom quality is enabled."),
        numberField("depth", "Depth scale", 0.05, 0.0, 1.0, 0.001, "Apparent parallax depth in tangent space."),
        numberField("fadeStart", "Fade start", 512.0, 0.0, 1000000.0, 1.0, "Distance where parallax begins fading."),
        numberField("fadeEnd", "Fade end", 2048.0, 0.0, 1000000.0, 1.0, "Distance where parallax is disabled.")
    });
    addSettingsCard(page.content, QStringLiteral("Geometry/Parallax"), tr("POM quality overrides"), {
        toggleField("customQuality", "Custom quality", false, "Uses the expert step counts below instead of the selected quality preset."),
        numberField("minSteps", "Minimum view steps", 12.0, 1.0, 64.0, 1.0, "Ray steps used when looking straight at the surface.", 0),
        numberField("maxSteps", "Maximum view steps", 40.0, 2.0, 128.0, 1.0, "Ray steps used at grazing view angles.", 0),
        numberField("refinementSteps", "Refinement steps", 3.0, 0.0, 8.0, 1.0, "Binary-search steps that refine the POM intersection.", 0),
        numberField("grazingFade", "Grazing-angle fade", 0.08, 0.0, 1.0, 0.005, "Fades extreme offsets near a tangent view to reduce stretching."),
    });
    addSettingsCard(page.content, QStringLiteral("Geometry/Parallax"), tr("Self-shadowing and integration"), {
        numberField("shadowSteps", "Light trace steps", 20.0, 1.0, 64.0, 1.0, "Height-field samples used by Self-Shadowed POM.", 0),
        numberField("shadowStrength", "Self-shadow strength", 1.0, 0.0, 1.0, 0.01, "Darkening applied to key-light visibility in Self-Shadowed POM."),
        numberField("shadowBias", "Self-shadow bias", 0.015, 0.0, 0.25, 0.001, "Separates the light ray from the sampled surface to reduce self-intersection."),
        numberField("shadowSoftness", "Self-shadow softness", 0.08, 0.0, 1.0, 0.005, "Softens height-field shadow transitions."),
        toggleField("silhouetteClipping", "Clip UV silhouette", false, "Discards fragments whose displaced UV leaves the 0-1 tile; useful for isolated cards, not repeating surfaces."),
        toggleField("depthOutput", "Write parallax depth", false, "Requests runtime parallax depth output for contact effects. Preview lighting does not require it.")
    });
    addSettingsCard(page.content, QStringLiteral("Geometry/Displacement"), tr("Displacement"), {
        toggleField("enabled", "Enabled", false, "Moves geometry vertices and can change the silhouette."),
        numberField("strength", "Strength", 0.0, -1000.0, 1000.0, 0.001, "World-space displacement magnitude."),
        choiceField("subdivision", "Subdivision", "Renderer Controlled", {"Renderer Controlled", "Mesh Vertices", "Tessellation", "Mesh Shader"}, "Geometry density used for displacement."),
        numberField("fadeEnd", "Fade end", 1024.0, 0.0, 1000000.0, 1.0, "Distance where true displacement is disabled.")
    });
    const QString heightSource = m_document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("source"), QStringLiteral("None")).toString();
    bool validHeightSource = false;
    if (heightSource != QStringLiteral("None")) {
        const bool landscapeSource = heightSource.startsWith(QStringLiteral("Landscape"));
        const bool secondary = heightSource.startsWith(QStringLiteral("Secondary"));
        const bool normalBlue = heightSource.endsWith(QStringLiteral("Normal Blue"));
        const QString set = landscapeSource ? QStringLiteral("Landscape") : (secondary ? QStringLiteral("UV1") : QStringLiteral("UV0"));
        const QString prefix = secondary ? QStringLiteral("secondary") : QStringLiteral("primary");
        const QString key = landscapeSource
            ? (normalBlue ? QStringLiteral("normalHeightArray") : QStringLiteral("heightArray"))
            : prefix + (normalBlue ? QStringLiteral("Normal") : QStringLiteral("SeparateHeight"));
        const Pbr::TextureSlotState state = m_document.textureSlot(set, key);
        const bool featureEnabled = !normalBlue || state.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false);
        const bool constantOverride = state.values.value(QStringLiteral("geometry_height_override")).toBool(true);
        validHeightSource = state.enabled && featureEnabled
            && (constantOverride || !TextureImage::resolvePath(state.path, m_textureRoot).isEmpty());
    }
    for (QFrame* card : page.page->findChildren<QFrame*>(QStringLiteral("Card"), Qt::FindChildrenRecursively)) {
        const QString section = card->property("settingSection").toString();
        if (section.startsWith(QStringLiteral("Geometry/")) && section != QStringLiteral("Geometry/Source")) {
            card->setEnabled(validHeightSource);
            if (!validHeightSource) card->setToolTip(tr("Choose a valid height source first. Normal Blue also requires 'B contains height' on that Normal input."));
        }
    }
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createDynamicNormalsPage()
{
    auto page = createPage(tr("Dynamic Normals"), tr("Dynamic Normal texture sockets live in the UV pages. This page defines what drives them and how they blend."));
    const QVector<FieldSpec> driverFields{
        choiceField("source", "Source", "Facial Expression", {"Facial Expression", "Animation Parameter", "Vertex Value", "Constant"}, "Runtime value controlling the dynamic normal contribution."),
        numberField("constantValue", "Constant value", 1.0, -1000.0, 1000.0, 0.01, "Driver input used when Source is Constant."),
        textField("parameter", "Parameter", "ExpressionWeight", "Animation or runtime parameter name."),
        numberField("minimum", "Input minimum", 0.0, -1000.0, 1000.0, 0.01, "Driver value mapped to zero response."),
        numberField("maximum", "Input maximum", 1.0, -1000.0, 1000.0, 0.01, "Driver value mapped to full response."),
        toggleField("invert", "Invert", false, "Reverses driver response."),
        choiceField("blend", "Blend", "Reoriented", {"Reoriented", "Whiteout", "Linear"}, "Normal-combination method.")
    };
    addSettingsCard(page.content, QStringLiteral("DynamicNormals/Primary"), tr("Primary UV driver"), driverFields);
    if (m_document.secondaryUvEnabled())
        addSettingsCard(page.content, QStringLiteral("DynamicNormals/Secondary"), tr("Secondary UV driver"), driverFields);
    if (m_document.tertiaryUvEnabled())
        addSettingsCard(page.content, QStringLiteral("DynamicNormals/Tertiary"), tr("Tertiary UV driver"), driverFields);
    for (const QString& section : {QStringLiteral("DynamicNormals/Primary"), QStringLiteral("DynamicNormals/Secondary"), QStringLiteral("DynamicNormals/Tertiary")}) {
        const QString source = m_document.setting(section, QStringLiteral("source"), QStringLiteral("Facial Expression")).toString();
        setSettingEditorsEnabled(page.page, section, {QStringLiteral("constantValue")}, source == QStringLiteral("Constant"));
        setSettingEditorsEnabled(page.page, section, {QStringLiteral("parameter")}, source == QStringLiteral("Animation Parameter"));
    }
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createVegetationPage()
{
    auto page = createPage(tr("Vegetation Animation"), tr("Scene-coherent wind deformation driven by vertex-color weights and shared world wind."));
    addSettingsCard(page.content, QStringLiteral("Vegetation/Profile"), tr("Profile and wind source"), {
        choiceField("profile", "Profile", "Leaves", {"Grass", "Leaves", "Branches", "Custom"}, "Selects tuned defaults for the vegetation type."),
        choiceField("source", "Wind source", "Scene Wind", {"Scene Wind", "Material Override"}, "Scene Wind keeps nearby assets moving coherently."),
        numberField("direction", "Override direction", 0.0, -180.0, 180.0, 1.0, "World-space wind heading used by Material Override.", 2, "°"),
        numberField("strength", "Strength multiplier", 1.0, 0.0, 10.0, 0.01, "Scales the shared wind strength."),
        numberField("timeScale", "Time scale", 1.0, 0.0, 10.0, 0.01, "Scales all vegetation animation speed."),
        numberField("gustFrequency", "Override gust frequency", 0.2, 0.0, 100.0, 0.01, "Gust cycles per second used by Material Override."),
        numberField("gustPhase", "Override gust phase", 0.0, -1000.0, 1000.0, 0.01, "Per-material phase offset for overridden gust timing.")
    });
    const bool overrideWind = m_document.setting(QStringLiteral("Vegetation/Profile"), QStringLiteral("source"), QStringLiteral("Scene Wind")).toString() == QStringLiteral("Material Override");
    setSettingEditorsEnabled(page.page, QStringLiteral("Vegetation/Profile"),
        {QStringLiteral("direction"), QStringLiteral("gustFrequency"), QStringLiteral("gustPhase")}, overrideWind);
    addSettingsCard(page.content, QStringLiteral("Vegetation/Weights"), tr("Vertex-color weights"), {
        textField("red", "Red", "Primary sway", "Broad low-frequency movement."),
        textField("green", "Green", "Branch bending", "Secondary branch or stem motion."),
        textField("blue", "Blue", "Leaf / edge flutter", "High-frequency edge movement."),
        textField("alpha", "Alpha", "Anchor / stiffness", "Zero moves freely; one remains anchored.")
    });
    addSettingsCard(page.content, QStringLiteral("Vegetation/Motion"), tr("Motion"), {
        numberField("swayAmount", "Sway amount", 1.0, 0.0, 10.0, 0.01, "Primary displacement amplitude."),
        numberField("swaySpeed", "Sway speed", 1.0, 0.0, 20.0, 0.01, "Primary oscillation speed."),
        numberField("branchAmount", "Branch amount", 0.35, 0.0, 10.0, 0.01, "Branch-bending amplitude."),
        numberField("flutterAmount", "Flutter amount", 0.2, 0.0, 10.0, 0.01, "High-frequency leaf/edge movement."),
        numberField("flutterSpeed", "Flutter speed", 4.0, 0.0, 100.0, 0.05, "Flutter frequency."),
        numberField("gustStrength", "Gust strength", 0.4, 0.0, 10.0, 0.01, "Intermittent wind amplification."),
        numberField("turbulence", "Turbulence", 0.5, 0.0, 10.0, 0.01, "World-space wind noise contribution.")
    });
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createDecalsPage()
{
    auto page = createPage(tr("Projected Decal"), tr("Projects active OpenPBR inputs from Primary UV Textures onto receiving geometry."));
    addSettingsCard(page.content, QStringLiteral("Decal"), tr("Projection"), {
        toggleField("enabled", "Enabled", false, "Renders the material through the projected-decal path."),
        choiceField("blend", "Blend", "Normal", {"Normal", "Modulate", "Additive"}, "How the decal combines with the receiving surface."),
        numberField("angleFade", "Angle fade", 0.25, 0.0, 1.0, 0.005, "Fades projection at grazing angles."),
        numberField("distanceFade", "Distance fade", 0.0, 0.0, 1000000.0, 1.0, "Optional far-distance fade.")
    });
    const bool decalOn = m_document.setting(QStringLiteral("Decal"), QStringLiteral("enabled"), false).toBool();
    setSettingEditorsEnabled(page.page, QStringLiteral("Decal"),
        {QStringLiteral("blend"), QStringLiteral("angleFade"), QStringLiteral("distanceFade")}, decalOn);
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createParticlesPage()
{
    auto page = createPage(tr("Particles"), tr("Composites simple through advanced particles from the UV layer stack: per-layer flipbooks and polar coordinates, modifier layers that distort and erode the primary layer, palette remapping, per-particle variation, and view fades. The runtime drives particle age and seed; the preview simulates them from the viewport's Particle Simulation controls."));
    addInfoCard(page.content, tr("Layer stack"),
        tr("The Primary layer is the particle's color. Secondary and Tertiary layers either composite color with their Layer blend mode, or act as modifiers whose RG field distorts and whose alpha erodes the Primary layer."));
    const auto flipbookFields = [] {
        return QVector<FieldSpec>{
            toggleField("flipbookEnabled", "Flipbook", false, "Treats this layer's textures as an atlas of animation frames."),
            numberField("flipbookColumns", "Columns", 4.0, 1.0, 64.0, 1.0, "Frames across the atlas horizontally.", 0),
            numberField("flipbookRows", "Rows", 4.0, 1.0, 64.0, 1.0, "Frames across the atlas vertically.", 0),
            choiceField("flipbookDriver", "Playback driver", "Particle Age", {"Particle Age", "Global Time", "Constant"}, "What advances the frame: particle age plays once across the lifetime, global time free-runs, constant picks one frame."),
            numberField("flipbookFps", "Frames per second", 0.0, 0.0, 240.0, 0.5, "Playback rate for Global Time. Zero with Particle Age spreads all frames over the particle lifetime.", 1),
            choiceField("flipbookLoop", "Loop mode", "Loop", {"Loop", "Clamp", "Ping-Pong"}, "Behavior when playback passes the last frame."),
            toggleField("flipbookBlend", "Blend between frames", true, "Cross-fades the layer's color between adjacent frames for smooth playback."),
            numberField("flipbookConstantFrame", "Constant frame", 0.0, 0.0, 4095.0, 1.0, "Frame used when the driver is Constant.", 0),
            toggleField("polarUv", "Polar coordinates", false, "Remaps this layer's UVs to polar space: scroll U becomes rotation around the center, scroll V becomes expanding rings — shockwaves, muzzle rings, portals.")
        };
    };
    const auto modifierFields = [] {
        return QVector<FieldSpec>{
            choiceField("role", "Layer role", "Color", {"Color", "Modifier"}, "Color layers composite with their Layer blend mode. Modifier layers do not draw; their RG field distorts and their alpha erodes the Primary layer."),
            numberField("distortStrength", "Distortion strength", 0.0, 0.0, 2.0, 0.005, "How far this modifier's RG field (0.5/0.5 neutral) pushes the Primary layer's sample coordinates."),
            numberField("advectSpeed", "Flow advection speed", 0.0, 0.0, 10.0, 0.01, "Advects the Primary layer along the modifier's RG flow field with two-phase crossfade sampling — rolling smoke, licking flames. Zero keeps the distortion static."),
            toggleField("erodeEnabled", "Erode Primary over age", false, "Dissolves the Primary layer as the particle ages, using this modifier's alpha as the erosion pattern."),
            numberField("erodeSoftness", "Erosion softness", 0.15, 0.005, 1.0, 0.005, "Width of the dissolve edge."),
            colorField("erodeEdgeTint", "Erosion edge tint", "#FF7A26", "Glow color at the erosion front (burning paper edges)."),
            numberField("erodeEdgeGlow", "Erosion edge glow", 0.0, 0.0, 32.0, 0.05, "Emissive strength of the erosion front.")
        };
    };
    addGroupTitle(page.content, tr("PRIMARY LAYER (UV0)"));
    addSettingsCard(page.content, QStringLiteral("Particles/Layer0"), tr("Primary flipbook & coordinates"), flipbookFields());
    addGroupTitle(page.content, tr("SECONDARY LAYER (UV1)"));
    addSettingsCard(page.content, QStringLiteral("Particles/Layer1"), tr("Secondary role"), modifierFields());
    addSettingsCard(page.content, QStringLiteral("Particles/Layer1"), tr("Secondary flipbook & coordinates"), flipbookFields());
    addGroupTitle(page.content, tr("TERTIARY LAYER (UV2)"));
    addSettingsCard(page.content, QStringLiteral("Particles/Layer2"), tr("Tertiary role"), modifierFields());
    addSettingsCard(page.content, QStringLiteral("Particles/Layer2"), tr("Tertiary flipbook & coordinates"), flipbookFields());
    addGroupTitle(page.content, tr("PARTICLE APPEARANCE"));
    addSettingsCard(page.content, QStringLiteral("Particles/Global"), tr("Palette, variation, and fades"), {
        choiceField("paletteMode", "Palette remap", "Off", {"Off", "Gradient Ramp", "Blackbody Ramp"}, "Remaps the composited color's luminance through a palette: the Particle Gradient texture, or a procedural blackbody ramp (grayscale fire becomes recolorable)."),
        numberField("paletteIntensity", "Palette intensity", 1.0, 0.0, 32.0, 0.01, "Scales the remapped color."),
        toggleField("randomFlipbookStart", "Random start frame", false, "Offsets flipbook playback by a per-particle random frame so emitters do not show synchronized clones."),
        numberField("randomPhase", "Random phase", 0.0, 0.0, 1.0, 0.005, "Per-particle offset applied to UV animation and advection phases."),
        numberField("randomHueJitter", "Hue jitter", 0.0, 0.0, 1.0, 0.005, "Per-particle hue variation of the composited color."),
        numberField("fresnelFade", "Edge-on fade", 0.0, 0.0, 1.0, 0.005, "Fades the particle as its surface turns edge-on to the camera, hiding flat cards seen from the side."),
        numberField("fresnelFadePower", "Edge-on fade power", 2.0, 0.25, 16.0, 0.05, "Sharpness of the edge-on fade."),
        numberField("nearFade", "Camera near fade", 0.0, 0.0, 10.0, 0.01, "Distance below which the particle dissolves instead of clipping through the camera.")
    });
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createSurfaceResponsePage()
{
    auto page = createPage(tr("Surface Response"), tr("How this surface responds to runtime states (rain, dust, frost, heat, blood). Individual state masks are authored on Surface State Mask 1–4 in Primary UV Textures."));
    addSettingsCard(page.content, QStringLiteral("SurfaceResponse"), tr("Response bindings"), {
        numberField("adhesion", "Adhesion", 1.0, 0.0, 1.0, 0.005, "Where states can settle at all: 1 = ordinary surface, 0 = treated surface that sheds everything (oiled machinery, force fields)."),
        choiceField("shelterChannel", "Shelter vertex channel", "None", {"None", "Red", "Green", "Blue", "Alpha"}, "Vertex-color channel painted 1 where geometry shelters the surface (under awnings, inside collars).")
    });
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createLandscapePage()
{
    auto page = createPage(tr("Landscape"), tr("LAND supplies runtime weights while LTEX/TXST selects slices from specialized landscape texture arrays. This workflow does not use the ordinary Primary or Secondary UV pages."));
    addInfoCard(page.content, tr("Runtime ownership"), tr("LAND weight data is supplied by the game and is not an authored texture path. The sockets below define the arrays sampled by the landscape shader."));
    addGroupTitle(page.content, tr("LANDSCAPE TEXTURE RESOURCES"));
    for (const TextureSlotSpec& spec : landscapeSlots()) addTextureSlot(page.content, QStringLiteral("Landscape"), spec);
    addSettingsCard(page.content, QStringLiteral("Landscape/Layers"), tr("Layer model"), {
        choiceField("blend", "Blend", "Weight", {"Weight", "Height Aware"}, "Weight blend is cheapest; height-aware blending improves material transitions."),
        choiceField("storage", "Storage", "Texture Arrays", {"Texture Arrays"}, "Array-backed layers permit dynamic material selection."),
        choiceField("weightSource", "Weight source", "Runtime LAND", {"Runtime LAND"}, "Landscape weights are generated by the engine from LAND data."),
        numberField("budget", "Visible-layer budget", 4.0, 1.0, 16.0, 1.0, "Maximum layers evaluated for a terrain draw.", 0),
        toggleField("sharedSamplers", "Shared samplers", true, "Reuses sampler state across all layer arrays."),
        numberField("heightContrast", "Height-blend contrast", 1.0, 0.0, 16.0, 0.01, "Controls the sharpness of height-aware transitions."),
        numberField("transitionWidth", "Transition width", 0.1, 0.0, 1.0, 0.005, "Softens boundaries between active terrain layers.")
    });
    addSettingsCard(page.content, QStringLiteral("Landscape/AntiTiling"), tr("Anti-tiling"), {
        toggleField("enabled", "Stochastic anti-tiling", false, "Hex-tiled stochastic sampling breaks visible texture repetition on terrain. Costs roughly three texture fetches per sample."),
        numberField("patchScale", "Patch scale", 4.0, 0.25, 64.0, 0.05, "Density of the randomized hex patches in UV space."),
        numberField("blendContrast", "Blend contrast", 4.0, 1.0, 16.0, 0.05, "Sharpens the transition between neighboring randomized patches.")
    });
    setSettingEditorsEnabled(page.page, QStringLiteral("Landscape/AntiTiling"),
        {QStringLiteral("patchScale"), QStringLiteral("blendContrast")},
        m_document.setting(QStringLiteral("Landscape/AntiTiling"), QStringLiteral("enabled"), false).toBool());
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createTransparencyPage()
{
    const auto mode = m_document.shaderMode();
    auto page = createPage(tr("Transparency & Composition"), tr("Coverage, blending, depth, physical transmission, and screen distortion are grouped because they control scene composition."));
    QString defaultMode = QStringLiteral("Opaque");
    if (mode == Pbr::ShaderMode::HairSurface) defaultMode = QStringLiteral("Alpha Test");
    else if (mode == Pbr::ShaderMode::GlassSurface) defaultMode = QStringLiteral("Physical Transmission");
    else if (mode == Pbr::ShaderMode::WaterSurface) defaultMode = QStringLiteral("Dedicated Water Pass");
    else if (mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect || mode == Pbr::ShaderMode::PhysicallyLitEffect) defaultMode = QStringLiteral("Alpha Blend");
    QStringList compositionModes{"Opaque", "Alpha Test", "Alpha Blend", "Premultiplied", "Additive", "Multiply"};
    if (mode == Pbr::ShaderMode::GlassSurface) compositionModes = {"Physical Transmission", "Alpha Blend", "Opaque"};
    else if (mode == Pbr::ShaderMode::WaterSurface) compositionModes = {"Dedicated Water Pass"};
    else if (mode == Pbr::ShaderMode::HairSurface) compositionModes = {"Alpha Test", "Alpha Blend", "Opaque"};
    else if (mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect || mode == Pbr::ShaderMode::PhysicallyLitEffect)
        compositionModes = {"Alpha Blend", "Premultiplied", "Additive", "Multiply"};
    else if (mode == Pbr::ShaderMode::LandscapeSurface) compositionModes = {"Opaque"};
    else if (mode == Pbr::ShaderMode::AllFeatures) compositionModes.append({"Physical Transmission", "Dedicated Water Pass"});
    QStringList alphaSources{"Base Color A", "Constant"};
    const bool effect = mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect
        || mode == Pbr::ShaderMode::PhysicallyLitEffect;
    if (effect || mode == Pbr::ShaderMode::AllFeatures)
        alphaSources = {"Base Color A", "Particle Gradient A", "Base Color A × Particle Gradient A", "Constant"};
    else if (mode == Pbr::ShaderMode::LandscapeSurface)
        alphaSources = {"Constant"};
    addSettingsCard(page.content, QStringLiteral("Transparency/Composition"), tr("Composition"), {
        choiceField("mode", "Mode", defaultMode, compositionModes, "Selects a composition path supported by the current shader."),
        choiceField("alphaSource", "Alpha source", alphaSources.first(), alphaSources, "Data controlling opacity or alpha testing."),
        numberField("alpha", "Opacity", 1.0, 0.0, 1.0, 0.005, "Global opacity multiplier."),
        numberField("threshold", "Alpha-test threshold", 0.5, 0.0, 1.0, 0.005, "Pixels below this value are discarded."),
        toggleField("dither", "Dithered transition", mode == Pbr::ShaderMode::HairSurface, "Uses stable dithering for smooth cutout transitions.")
    });
    addSettingsCard(page.content, QStringLiteral("Transparency/Depth"), tr("Depth and sorting"), {
        toggleField("depthTest", "Depth test", true, "Rejects fragments hidden by existing scene depth."),
        toggleField("depthWrite", "Depth write", defaultMode == QStringLiteral("Opaque") || defaultMode == QStringLiteral("Alpha Test"), "Writes accepted pixels to the depth buffer."),
        numberField("softIntersection", "Soft intersection", 0.0, 0.0, 1000.0, 0.01, "Fades translucent effects near scene intersections."),
        choiceField("sort", "Sort mode", "Automatic", {"Automatic", "Object", "Per Triangle", "Priority"}, "Transparency sorting strategy."),
        numberField("priority", "Sort priority", 0.0, -1000.0, 1000.0, 1.0, "Manual ordering override.", 0)
    });
    if (mode == Pbr::ShaderMode::GlassSurface || mode == Pbr::ShaderMode::WaterSurface || mode == Pbr::ShaderMode::AllFeatures || mode == Pbr::ShaderMode::UnlitEffect || mode == Pbr::ShaderMode::SimpleLitEffect || mode == Pbr::ShaderMode::PhysicallyLitEffect) {
        addSettingsCard(page.content, QStringLiteral("Transparency/Distortion"), tr("Screen Distortion"), {
            choiceField("combine", "Enabled input combination", "Add", {"Add", "Maximum", "Primary Overrides Secondary"}, "Combines enabled Primary and Secondary UV distortion sockets."),
            toggleField("depthAware", "Depth-aware edges", true, "Prevents foreground/background color bleeding."),
            numberField("edgeGuard", "Depth edge guard", 1.0, 0.0, 1000.0, 0.01, "Depth discontinuity threshold used to reject unrelated scene samples."),
            toggleField("writeDepth", "Write distortion depth", false, "Allows later distortion layers to respect this surface.")
        });
    }
    const QString authoredMode = m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), defaultMode).toString();
    const bool alphaTest = authoredMode == QStringLiteral("Alpha Test");
    const bool translucent = authoredMode == QStringLiteral("Alpha Blend") || authoredMode == QStringLiteral("Premultiplied")
        || authoredMode == QStringLiteral("Additive") || authoredMode == QStringLiteral("Multiply")
        || authoredMode == QStringLiteral("Physical Transmission");
    setSettingEditorsEnabled(page.page, QStringLiteral("Transparency/Composition"),
        {QStringLiteral("alphaSource"), QStringLiteral("alpha")}, alphaTest || translucent);
    setSettingEditorsEnabled(page.page, QStringLiteral("Transparency/Composition"),
        {QStringLiteral("threshold"), QStringLiteral("dither")}, alphaTest);
    setSettingEditorsEnabled(page.page, QStringLiteral("Transparency/Depth"),
        {QStringLiteral("softIntersection"), QStringLiteral("sort")}, translucent);
    const QString sortMode = m_document.setting(QStringLiteral("Transparency/Depth"), QStringLiteral("sort"), QStringLiteral("Automatic")).toString();
    setSettingEditorsEnabled(page.page, QStringLiteral("Transparency/Depth"), {QStringLiteral("priority")}, translucent && sortMode == QStringLiteral("Priority"));
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createEnvironmentPage()
{
    auto page = createPage(tr("Environment & Image-Based Lighting"), tr("The Community Shaders PBR component supplies runtime cubemaps. Preview cubemaps are editor-only preferences and are never written to PBRM."));
    addSettingsCard(page.content, QStringLiteral("Environment"), tr("Environment lighting"), {
        numberField("intensity", "IBL intensity", 1.0, 0.0, 100.0, 0.01, "Scales diffuse and specular image-based lighting."),
        numberField("diffuse", "Diffuse scale", 1.0, 0.0, 100.0, 0.01, "Scales diffuse irradiance."),
        numberField("specular", "Specular scale", 1.0, 0.0, 100.0, 0.01, "Scales reflected radiance."),
        numberField("rotation", "Rotation", 0.0, -360.0, 360.0, 1.0, "Rotates the runtime environment lighting around the world vertical axis.", 2, "°")
    });
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createAdvancedPage()
{
    auto page = createPage(tr("Advanced Rendering"), tr("Renderer-facing controls and optimization hints. Automatic variants are preferred unless a material requires an explicit override."));
    const bool unlit = m_document.shaderMode() == Pbr::ShaderMode::UnlitEffect;
    const bool effect = unlit || m_document.shaderMode() == Pbr::ShaderMode::SimpleLitEffect || m_document.shaderMode() == Pbr::ShaderMode::PhysicallyLitEffect;
    QVector<FieldSpec> rendering;
    if (!unlit) rendering.append(toggleField("receiveShadows", "Receive shadows", true, "Allows scene shadows to attenuate direct lighting."));
    if (!effect) rendering.append(toggleField("castShadows", "Cast shadows", true, "Includes this material in shadow passes."));
    rendering += QVector<FieldSpec>{
        toggleField("motionVectors", "Motion vectors", true, "Writes previous/current deformation for temporal effects."),
        toggleField("fog", "Fog", true, "Composes the material with scene fog."),
        choiceField("queue", "Render queue", "Automatic", {"Automatic", "Opaque", "Alpha Test", "Transparent", "Overlay"}, "Render-order category.")
    };
    addSettingsCard(page.content, QStringLiteral("Advanced/Rendering"), tr("Rendering"), rendering);
    addSettingsCard(page.content, QStringLiteral("Advanced/Optimization"), tr("Optimization"), {
        toggleField("sharedSamplers", "Shared samplers", true, "Reuses compatible texture samplers."),
        numberField("fadeStart", "Feature fade start", 4096.0, 0.0, 1000000.0, 1.0, "Distance where expensive optional features begin fading."),
        numberField("fadeEnd", "Feature fade end", 8192.0, 0.0, 1000000.0, 1.0, "Distance where optional features are fully disabled."),
        toggleField("gpuInstancing", "GPU instancing", true, "Allows compatible material instances to share draw submission.")
    });
    addSettingsCard(page.content, QStringLiteral("Advanced/Expert"), tr("Expert controls"), {
        toggleField("expertMode", "Expert Mode", false, "Shows renderer-facing permutation overrides that ordinary materials should leave automatic.")
    });
    if (m_document.setting(QStringLiteral("Advanced/Expert"), QStringLiteral("expertMode"), false).toBool()) {
        addSettingsCard(page.content, QStringLiteral("Advanced/Variant"), tr("Manual shader override"), {
            choiceField("variant", "Shader variant", "Automatic", {"Automatic", "Core", "Secondary Layer", "Surface Lobes", "Displacement", "Full"}, "Forces a feature family; Automatic avoids unnecessary shader work.")
        });
    }
    page.content->addStretch();
    return page.page;
}

QWidget* MainWindow::createValidationPage()
{
    auto page = createPage(tr("Material Validation"), tr("Checks authoring consistency, texture resolution, shader scope, and inactive resources before export. Findings with a safe automatic remedy carry a Fix button; each fix is a single undo step."));
    QStringList errors;
    QStringList warnings;
    // Findings with a safe one-click remedy. The fix runs through
    // applyDocumentChange (one undo step) and the workspace re-validates
    // immediately after. Texture-file findings stay manual by design.
    struct FixableIssue {
        bool error = false;
        QString text;
        QString fixLabel;
        QString undoText;
        std::function<void()> fix;
    };
    QVector<FixableIssue> fixables;
    const auto addFix = [&fixables](bool error, const QString& text, const QString& fixLabel,
                            const QString& undoText, std::function<void()> fix) {
        fixables.append({error, text, fixLabel, undoText, std::move(fix)});
    };
    int enabledTextures = 0;

    const auto validate = [this, &errors, &warnings, &addFix, &enabledTextures](const QString& setName, const TextureSlotSpec& spec, bool required = false) {
        Pbr::TextureSlotState state = m_document.textureSlot(setName, spec.key);
        if (state.path.isNull()) {
            state.enabled = spec.defaultEnabled;
            state.path = spec.defaultPath;
        }
        if (!state.enabled) {
            if (required) errors << tr("%1/%2 is required by this shader.").arg(setName, spec.name);
            return;
        }
        ++enabledTextures;
        const bool isSourceMaterial = !isCompiledReadOnly();
        if (!isSourceMaterial && TextureCache::hasChannelSwaps(state.values))
            warnings << tr("%1/%2 has unbaked channel sources; recompile to pack into runtime DDS.").arg(setName, spec.name);
        if (state.path.trimmed().isEmpty()) {
            if (required)
                errors << tr("%1/%2 requires a texture array.").arg(setName, spec.name);
            else if (!TextureCache::hasChannelSwaps(state.values))
                warnings << tr("%1/%2 is enabled without a texture; constants will be used.").arg(setName, spec.name);
        } else if (TextureImage::resolvePath(state.path, m_textureRoot).isEmpty()) {
            errors << tr("%1/%2 cannot be resolved: %3").arg(setName, spec.name, state.path);
        } else {
            const TextureImage::Diagnostics info = TextureImage::inspect(state.path, m_textureRoot);
            if (!info.valid) {
                errors << tr("%1/%2 cannot be inspected: %3").arg(setName, spec.name, info.error);
                return;
            }
            if (!isSourceMaterial) {
                if (QFileInfo(state.path).isAbsolute())
                    warnings << tr("%1/%2 uses a nonportable absolute path.").arg(setName, spec.name);
                if (qMax(info.width, info.height) > 1 && info.mipLevels == 1)
                    warnings << tr("%1/%2 has no mip chain.").arg(setName, spec.name);
                const bool expectsSrgb = spec.format.startsWith(QStringLiteral("sRGB"), Qt::CaseInsensitive);
                const bool expectsLinear = spec.format.startsWith(QStringLiteral("Linear"), Qt::CaseInsensitive);
                if (expectsSrgb && info.colorSpace != QStringLiteral("sRGB"))
                    warnings << tr("%1/%2 should be authored as sRGB.").arg(setName, spec.name);
                if (expectsLinear && info.colorSpace == QStringLiteral("sRGB"))
                    warnings << tr("%1/%2 should be authored in linear color space.").arg(setName, spec.name);
            }
            // Channels the texture does not provide automatically fall back to
            // their constant overrides (the slot widget forces this), so a
            // BC5 RG-only normal map is valid as-is. Channels whose sampling
            // genuinely matters get targeted checks below instead of a
            // blanket missing-channel error.
            const auto setSlotValue = [this, setName, key = spec.key](const QString& valueKey, const QJsonValue& value) {
                Pbr::TextureSlotState slotState = m_document.textureSlot(setName, key);
                slotState.values.insert(valueKey, value);
                m_document.setTextureSlot(setName, key, slotState);
            };
            if (spec.key.contains(QStringLiteral("Normal"), Qt::CaseInsensitive)) {
                const bool height = state.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false);
                if (height && !info.channels.contains(QStringLiteral("B")))
                    addFix(true, tr("%1/%2 enables \"B contains height\" but the texture has no blue channel.").arg(setName, spec.name),
                        tr("Disable height flag"), tr("Disable B contains height on %1").arg(spec.name),
                        [setSlotValue] { setSlotValue(QStringLiteral("geometry_height_in_blue"), false); });
                else if (!isSourceMaterial && height && info.format != QStringLiteral("BC7"))
                    warnings << tr("%1/%2 packs height and should use BC7.").arg(setName, spec.name);
                else if (!isSourceMaterial && !height && info.format != QStringLiteral("BC5") && info.format != QStringLiteral("BC7"))
                    warnings << tr("%1/%2 should use BC5 or BC7.").arg(setName, spec.name);
            }
            if (spec.key.contains(QStringLiteral("Rmaos"), Qt::CaseInsensitive)) {
                const bool alphaPorosity = state.values.value(QStringLiteral("rmaos_alpha_carries")).toString(QStringLiteral("Specular Weight")) == QLatin1String("Porosity");
                if (!alphaPorosity && !state.values.value(QStringLiteral("specular_weight_override")).toBool(true)
                    && !info.channels.contains(QStringLiteral("A")))
                    addFix(true, tr("%1/%2 samples specular weight but the texture has no alpha channel.").arg(setName, spec.name),
                        tr("Use weight constant"), tr("Use the weight constant on %1").arg(spec.name),
                        [setSlotValue] { setSlotValue(QStringLiteral("specular_weight_override"), true); });
                if (alphaPorosity && !state.values.value(QStringLiteral("porosity_override")).toBool(false)
                    && !info.channels.contains(QStringLiteral("A")))
                    addFix(true, tr("%1/%2 declares alpha as porosity but the texture has no alpha channel.").arg(setName, spec.name),
                        tr("Use porosity constant"), tr("Use the porosity constant on %1").arg(spec.name),
                        [setSlotValue] { setSlotValue(QStringLiteral("porosity_override"), true); });
                if (alphaPorosity && state.values.value(QStringLiteral("base_metalness_override")).toBool(true)
                    && state.values.value(QStringLiteral("base_metalness")).toDouble(0.0) > .5)
                    warnings << tr("%1/%2 dedicates alpha to porosity on a strongly metallic material; sealed metal has no meaningful porosity and specular weight authoring is sacrificed.").arg(setName, spec.name);
            }
            if (!isSourceMaterial && spec.channels.size() == 1 && info.channels.size() > 1 && info.format != QStringLiteral("BC4"))
                warnings << tr("%1/%2 only samples one channel but the texture carries %3; a single-channel BC4 bake would save memory.")
                    .arg(setName, spec.name).arg(info.channels.join(QString()));
            // Unused-channel advisories (compiled .pbrm only; .pbrmsrc auto-packs on compile).
            if (!isSourceMaterial && spec.key.endsWith(QStringLiteral("BaseColor")) && info.channels.contains(QStringLiteral("A"))
                && info.format != QStringLiteral("BC1")
                && m_document.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QStringLiteral("Opaque"))
                warnings << tr("%1/%2 carries an alpha channel that Opaque composition never samples; BC1 would halve the memory.").arg(setName, spec.name);
            if (spec.key.contains(QStringLiteral("Normal"), Qt::CaseInsensitive) && !spec.key.contains(QStringLiteral("Dynamic"), Qt::CaseInsensitive)) {
                const QString normalAlpha = state.values.value(QStringLiteral("geometry_normal_alpha_carries")).toString(QStringLiteral("None"));
                if (normalAlpha != QLatin1String("None") && !info.channels.contains(QStringLiteral("A")))
                    addFix(true, tr("%1/%2 declares alpha as %3 but the texture has no alpha channel.").arg(setName, spec.name, normalAlpha),
                        tr("Clear alpha selector"), tr("Clear the alpha selector on %1").arg(spec.name),
                        [setSlotValue] { setSlotValue(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("None")); });
                if (normalAlpha == QLatin1String("Cone Map") && !state.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false))
                    addFix(true, tr("%1/%2 declares alpha as a cone map but B does not carry height; a cone map is baked from the height beside it.").arg(setName, spec.name),
                        tr("Clear alpha selector"), tr("Clear the alpha selector on %1").arg(spec.name),
                        [setSlotValue] { setSlotValue(QStringLiteral("geometry_normal_alpha_carries"), QStringLiteral("None")); });
                if (state.values.value(QStringLiteral("layerMaskInAlpha")).toBool(false))
                    addFix(false, tr("%1/%2 carries the retired layer-modulation-in-alpha flag; Normal alpha now carries signed curvature. Repack the old mask into a Layer Coverage texture or switch the layer to Height Blend coverage first if the mask mattered.").arg(setName, spec.name),
                        tr("Remove retired keys"), tr("Remove retired layer-mask keys from %1").arg(spec.name),
                        [this, setName, key = spec.key] {
                            Pbr::TextureSlotState slotState = m_document.textureSlot(setName, key);
                            for (const QString& retired : {QStringLiteral("layerMaskInAlpha"), QStringLiteral("overrideLayerMask"), QStringLiteral("layerMask")})
                                slotState.values.remove(retired);
                            m_document.setTextureSlot(setName, key, slotState);
                        });
                if (!isSourceMaterial
                    && !state.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false)
                    && normalAlpha == QLatin1String("None")
                    && (info.channels.contains(QStringLiteral("B")) || info.channels.contains(QStringLiteral("A")))
                    && info.format != QStringLiteral("BC5"))
                    warnings << tr("%1/%2 only samples RG (height and curvature are off) but the texture carries %3; BC5 would halve the memory.")
                        .arg(setName, spec.name).arg(info.channels.join(QString()));
            }
            QStringList overrideToggles;
            QStringList providedOverrides;
            bool allOverridden = true;
            for (const FieldSpec& field : spec.fields) {
                if (field.type != FieldType::Toggle || !field.key.endsWith(QStringLiteral("_override"))) continue;
                overrideToggles << field.key;
                allOverridden = allOverridden && state.values.value(field.key).toBool(field.defaultValue.toBool());
                // Channel letters before the bullet in the label (the slot
                // widget's convention); the fix flips only overrides whose
                // channels the texture actually provides.
                const QString channels = field.label.section(QChar(0x2022), 0, 0).trimmed();
                bool provided = !channels.isEmpty();
                for (const QChar channel : channels)
                    if (QStringLiteral("RGBA").contains(channel)) provided = provided && info.channels.contains(channel);
                if (provided) providedOverrides << field.key;
            }
            if (overrideToggles.size() >= 2 && allOverridden) {
                if (providedOverrides.isEmpty())
                    warnings << tr("%1/%2 has a texture assigned but every channel is overridden by constants; the texture is never sampled.").arg(setName, spec.name);
                else
                    addFix(false, tr("%1/%2 has a texture assigned but every channel is overridden by constants; the texture is never sampled.").arg(setName, spec.name),
                        tr("Use texture channels"), tr("Use texture channels on %1").arg(spec.name),
                        [this, setName, key = spec.key, providedOverrides] {
                            Pbr::TextureSlotState slotState = m_document.textureSlot(setName, key);
                            for (const QString& overrideKey : providedOverrides)
                                slotState.values.insert(overrideKey, false);
                            m_document.setTextureSlot(setName, key, slotState);
                        });
            }
        }
    };

    if (m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface) {
        const QSet<QString> requiredArrays{
            QStringLiteral("baseColorArray"), QStringLiteral("normalHeightArray"), QStringLiteral("rmaosArray")
        };
        for (const auto& spec : landscapeSlots())
            validate(QStringLiteral("Landscape"), spec, requiredArrays.contains(spec.key));
    } else {
        for (const auto& spec : textureSlotsFor(m_document.shaderMode(), QStringLiteral("UV0"))) validate(QStringLiteral("UV0"), spec);
        const auto validateOverlay = [this, &validate, &addFix](const QString& uvSet, bool layerEnabled, const QString& layerName) {
            if (layerEnabled) {
                for (const auto& spec : textureSlotsFor(m_document.shaderMode(), uvSet)) validate(uvSet, spec);
                return;
            }
            for (const QJsonValue& value : m_document.textureSet(uvSet)) {
                if (Pbr::TextureSlotState::fromJson(value.toObject()).enabled) {
                    const bool tertiary = uvSet == QStringLiteral("UV2");
                    addFix(false, tr("%1 UV contains enabled inputs but the layer itself is disabled.").arg(layerName),
                        tr("Enable layer"), tr("Enable the %1 UV layer").arg(layerName),
                        [this, tertiary] {
                            if (tertiary) m_document.setTertiaryUvEnabled(true);
                            else m_document.setSecondaryUvEnabled(true);
                        });
                    break;
                }
            }
        };
        validateOverlay(QStringLiteral("UV1"), m_document.secondaryUvEnabled(), tr("Secondary"));
        validateOverlay(QStringLiteral("UV2"), m_document.tertiaryUvEnabled(), tr("Tertiary"));
    }
    const QJsonObject parallax = m_document.settingGroup(QStringLiteral("Geometry/Parallax"));
    const QString hsFile = m_document.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString().trimmed();
    if (!hsFile.isEmpty()) {
        QString resolvedHs = hsFile;
        if (!QFileInfo(resolvedHs).isAbsolute() && !m_document.fileName().isEmpty())
            resolvedHs = QFileInfo(m_document.fileName()).absoluteDir().filePath(hsFile);
        if (!QFileInfo::exists(resolvedHs))
            errors << tr("Hotspot layout cannot be resolved: %1").arg(hsFile);
    }
    const QString heightSource = m_document.setting(QStringLiteral("Geometry/Source"), QStringLiteral("source"), QStringLiteral("None")).toString();
    if (parallax.value(QStringLiteral("enabled")).toBool(false)) {
        if (heightSource == QStringLiteral("None"))
            addFix(true, tr("Parallax is enabled without a height source."),
                tr("Disable parallax"), tr("Disable parallax"),
                [this] { m_document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("enabled"), false); });
        if (heightSource.startsWith(QStringLiteral("Secondary")) && !m_document.secondaryUvEnabled())
            addFix(true, tr("Parallax uses a Secondary height source while Secondary UV is disabled."),
                tr("Enable Secondary UV"), tr("Enable the Secondary UV layer"),
                [this] { m_document.setSecondaryUvEnabled(true); });
        if (heightSource != QStringLiteral("None")) {
            const bool landscapeSource = heightSource.startsWith(QStringLiteral("Landscape"));
            const bool secondarySource = heightSource.startsWith(QStringLiteral("Secondary"));
            const bool normalBlue = heightSource.endsWith(QStringLiteral("Normal Blue"));
            const QString set = landscapeSource ? QStringLiteral("Landscape") : (secondarySource ? QStringLiteral("UV1") : QStringLiteral("UV0"));
            const QString prefix = secondarySource ? QStringLiteral("secondary") : QStringLiteral("primary");
            const QString key = landscapeSource
                ? (normalBlue ? QStringLiteral("normalHeightArray") : QStringLiteral("heightArray"))
                : prefix + (normalBlue ? QStringLiteral("Normal") : QStringLiteral("SeparateHeight"));
            const Pbr::TextureSlotState sourceState = m_document.textureSlot(set, key);
            const auto setSourceValue = [this, set, key](const QString& valueKey, const QJsonValue& value) {
                Pbr::TextureSlotState slotState = m_document.textureSlot(set, key);
                slotState.values.insert(valueKey, value);
                m_document.setTextureSlot(set, key, slotState);
            };
            if (!sourceState.enabled)
                addFix(true, tr("The selected parallax height texture input is disabled."),
                    tr("Enable input"), tr("Enable the parallax height input"),
                    [this, set, key] {
                        Pbr::TextureSlotState slotState = m_document.textureSlot(set, key);
                        slotState.enabled = true;
                        m_document.setTextureSlot(set, key, slotState);
                    });
            if (normalBlue && !sourceState.values.value(QStringLiteral("geometry_height_in_blue")).toBool(false))
                addFix(true, tr("The selected Normal Blue source does not have 'B contains height' enabled."),
                    tr("Enable height flag"), tr("Enable B contains height on the parallax source"),
                    [setSourceValue] { setSourceValue(QStringLiteral("geometry_height_in_blue"), true); });
            const bool overridden = sourceState.values.value(QStringLiteral("geometry_height_override")).toBool(true);
            if (sourceState.path.trimmed().isEmpty() && overridden)
                warnings << tr("Parallax uses a constant height override; without texture variation it cannot produce surface detail.");
        }
        const int minSteps = parallax.value(QStringLiteral("minSteps")).toInt(12);
        const int maxSteps = parallax.value(QStringLiteral("maxSteps")).toInt(40);
        if (parallax.value(QStringLiteral("customQuality")).toBool(false) && minSteps > maxSteps)
            addFix(true, tr("Parallax minimum view steps exceed maximum view steps."),
                tr("Swap values"), tr("Swap parallax view-step bounds"),
                [this, minSteps, maxSteps] {
                    m_document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("minSteps"), maxSteps);
                    m_document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("maxSteps"), minSteps);
                });
        const double parallaxFadeStart = parallax.value(QStringLiteral("fadeStart")).toDouble(512.0);
        const double parallaxFadeEnd = parallax.value(QStringLiteral("fadeEnd")).toDouble(2048.0);
        if (parallaxFadeStart > parallaxFadeEnd)
            addFix(true, tr("Parallax fade start exceeds fade end."),
                tr("Swap values"), tr("Swap parallax fade distances"),
                [this, parallaxFadeStart, parallaxFadeEnd] {
                    m_document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("fadeStart"), parallaxFadeEnd);
                    m_document.setSetting(QStringLiteral("Geometry/Parallax"), QStringLiteral("fadeEnd"), parallaxFadeStart);
                });
    }
    const QJsonObject optimization = m_document.settingGroup(QStringLiteral("Advanced/Optimization"));
    const double advancedFadeStart = optimization.value(QStringLiteral("fadeStart")).toDouble(4096.0);
    const double advancedFadeEnd = optimization.value(QStringLiteral("fadeEnd")).toDouble(8192.0);
    if (advancedFadeStart > advancedFadeEnd)
        addFix(true, tr("Advanced feature fade start exceeds fade end."),
            tr("Swap values"), tr("Swap Advanced fade distances"),
            [this, advancedFadeStart, advancedFadeEnd] {
                m_document.setSetting(QStringLiteral("Advanced/Optimization"), QStringLiteral("fadeStart"), advancedFadeEnd);
                m_document.setSetting(QStringLiteral("Advanced/Optimization"), QStringLiteral("fadeEnd"), advancedFadeStart);
            });
    const QJsonObject transparency = m_document.settingGroup(QStringLiteral("Transparency/Composition"));
    const QString composition = transparency.value(QStringLiteral("mode")).toString(QStringLiteral("Opaque"));
    const QString alphaSource = transparency.value(QStringLiteral("alphaSource")).toString(QStringLiteral("Base Color A"));
    const bool effectShader = m_document.shaderMode() == Pbr::ShaderMode::UnlitEffect
        || m_document.shaderMode() == Pbr::ShaderMode::SimpleLitEffect
        || m_document.shaderMode() == Pbr::ShaderMode::PhysicallyLitEffect
        || m_document.shaderMode() == Pbr::ShaderMode::AllFeatures;
    if (alphaSource.contains(QStringLiteral("Gradient")) && !effectShader)
        errors << tr("The selected alpha source requires a Particle Gradient texture input that this shader does not expose.");
    if (m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface && composition != QStringLiteral("Opaque"))
        addFix(true, tr("Landscape supports only Opaque composition."),
            tr("Set Opaque"), tr("Set composition to Opaque"),
            [this] { m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")); });
    if (composition == QStringLiteral("Alpha Test")
        && (transparency.value(QStringLiteral("threshold")).toDouble(0.5) <= 0.0
            || transparency.value(QStringLiteral("threshold")).toDouble(0.5) >= 1.0))
        addFix(false, tr("Alpha-test threshold is at an extreme and will keep or discard nearly every pixel."),
            tr("Reset to 0.5"), tr("Reset the alpha-test threshold"),
            [this] { m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("threshold"), 0.5); });
    const QStringList looseSources = TextureImage::searchRoots(m_textureRoot);
    const QStringList archives = TextureImage::archivePaths();
    if (looseSources.isEmpty() && archives.isEmpty())
        warnings << tr("No texture source is configured. Relative texture paths cannot be previewed or validated.");
    if (m_document.shaderMode() == Pbr::ShaderMode::AllFeatures)
        warnings << tr("Advanced is a validation superset; choose a narrower shader for a final asset.");
    if (m_document.setting(QStringLiteral("Advanced/Expert"), QStringLiteral("expertMode"), false).toBool())
        warnings << tr("Expert Mode is enabled. Verify any manual shader variant override before export.");
    {
        // v5: surface state behavior is runtime-owned. Per-material state
        // groups and the response slot are legacy data; the SurfaceResponse
        // bindings are checked against the previewed definitions.
        if (Pbr::hasLegacySurfaceStateGroups(m_document)) {
            if (m_document.fileName().trimmed().isEmpty())
                errors << tr("Legacy per-material surface state groups are authored; state behavior is runtime-owned as of PBRM v5. Save the material to enable the one-click extract & strip.");
            else
                addFix(true, tr("Legacy per-material surface state groups are authored; state behavior is runtime-owned as of PBRM v5."),
                    tr("Extract && strip"), tr("Extract legacy states and strip them"),
                    [this] {
                        const QFileInfo info(m_document.fileName());
                        const QString target = info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".SurfaceStates.json");
                        QString extractError;
                        if (!Pbr::extractLegacyStates(m_document, target, &extractError)) {
                            QMessageBox::warning(this, tr("Extract legacy states"),
                                tr("The definitions JSON could not be written, so nothing was stripped: %1").arg(extractError));
                            return;
                        }
                        // Groups only: a retired response slot keeps its own
                        // finding (and repack breadcrumb) until handled.
                        Pbr::stripLegacySurfaceStateGroups(m_document);
                        statusBar()->showMessage(tr("Extracted legacy states to %1 and stripped the groups").arg(target), 6000);
                    });
        }
        for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
            const QJsonObject set = m_document.textureSet(setName);
            for (auto it = set.constBegin(); it != set.constEnd(); ++it)
                if (it.key().endsWith(QStringLiteral("SurfaceStateResponse")))
                    errors << tr("%1 carries the retired Surface State Response input. Repack R into RMAOS alpha (porosity) and B into Normal alpha (curvature) with the channel packer, then strip legacy surface data via Batch Operations.").arg(setName);
        }
        const Pbr::TextureSlotState stateMasks = m_document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryStateMasks"));
        const QJsonObject response = m_document.settingGroup(QStringLiteral("SurfaceResponse"));
        const QVector<Pbr::SurfaceStateSpec> definitions = Pbr::activeSurfaceStateDefinitions();
        QStringList boundNames;
        for (const QString& key : {QStringLiteral("maskR"), QStringLiteral("maskG"), QStringLiteral("maskB"), QStringLiteral("maskA")}) {
            const QString name = response.value(key).toString().trimmed();
            if (name.isEmpty()) continue;
            boundNames << name;
            bool known = false;
            for (const auto& state : definitions) known = known || state.name.compare(name, Qt::CaseInsensitive) == 0;
            if (!known)
                warnings << tr("Surface response binding %1 names state '%2', which is not in the previewed definitions; it may still exist in the shipped runtime set — verify the spelling.").arg(key, name);
        }
        if (!boundNames.isEmpty() && (!stateMasks.enabled || stateMasks.path.trimmed().isEmpty()))
            warnings << tr("Surface state mask bindings are authored but no Surface State Masks texture is assigned.");
    }

    int errorCount = errors.size(), warningCount = warnings.size();
    for (const auto& fixable : fixables) (fixable.error ? errorCount : warningCount)++;
    if (errorCount + warningCount == 0) {
        addInfoCard(page.content, tr("No findings"), tr("The material structure is internally consistent."));
    } else {
        // Structured findings: severity-ordered rows; rows with a safe
        // automatic remedy carry a Fix button (one undo step, immediate
        // re-validation).
        auto* card = new QFrame(page.content->parentWidget());
        card->setObjectName(QStringLiteral("Card"));
        card->setStyleSheet(errorCount > 0
            ? QStringLiteral("QFrame#Card { border-color:#8a4034; background:#362823; }")
            : QStringLiteral("QFrame#Card { border-color:#9a6d2c; background:#392f24; }"));
        auto* rows = new QVBoxLayout(card);
        rows->setContentsMargins(8, 5, 8, 5);
        rows->setSpacing(6);
        auto* heading = new QLabel(errorCount > 0
            ? tr("Findings — %1 error(s), %2 warning(s)").arg(errorCount).arg(warningCount)
            : tr("Findings — %1 warning(s)").arg(warningCount), card);
        heading->setObjectName(QStringLiteral("SectionTitle"));
        rows->addWidget(heading);
        QStringList searchText;
        const auto addRow = [this, card, rows, &searchText](bool error, const QString& text, const FixableIssue* fixable) {
            searchText << text;
            auto* row = new QWidget(card);
            auto* rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(6);
            auto* dot = new QLabel(QStringLiteral("●"), row);
            dot->setStyleSheet(error ? QStringLiteral("color:#e06c5a;") : QStringLiteral("color:#d9a13c;"));
            auto* label = new QLabel(text, row);
            label->setObjectName(QStringLiteral("Muted"));
            label->setWordWrap(true);
            rowLayout->addWidget(dot, 0, Qt::AlignTop);
            rowLayout->addWidget(label, 1);
            if (fixable && fixable->fix) {
                auto* fixButton = new QPushButton(fixable->fixLabel, row);
                const QString undoText = fixable->undoText;
                const std::function<void()> fix = fixable->fix;
                connect(fixButton, &QPushButton::clicked, this, [this, undoText, fix] {
                    applyDocumentChange(undoText, fix);
                    // Refresh after the click finishes so the button is not
                    // destroyed mid-signal (the settings-editor rebuild rule).
                    QTimer::singleShot(0, this, [this] { rebuildWorkspace(m_currentPage); });
                });
                rowLayout->addWidget(fixButton, 0, Qt::AlignTop);
            }
            rows->addWidget(row);
        };
        for (const QString& text : errors) addRow(true, text, nullptr);
        for (const auto& fixable : fixables) if (fixable.error) addRow(true, fixable.text, &fixable);
        for (const QString& text : warnings) addRow(false, text, nullptr);
        for (const auto& fixable : fixables) if (!fixable.error) addRow(false, fixable.text, &fixable);
        card->setProperty("searchText", tr("Findings") + QStringLiteral(" ") + searchText.join(QStringLiteral(" ")));
        page.content->addWidget(card);
    }
    addInfoCard(page.content, tr("Resource summary"), tr("Shader: %1\nActive texture inputs: %2\nTexture sources: %3 loose, %4 archive(s)")
        .arg(Pbr::shaderModeName(m_document.shaderMode())).arg(enabledTextures)
        .arg(looseSources.size()).arg(archives.size()));
    page.content->addStretch();
    return page.page;
}

void MainWindow::applyMaterialTemplate(const QString& templateName)
{
    if (!maybeSave()) return;
    m_document.reset();
    const auto setSlot = [this](const QString& set, const QString& key, bool enabled, const QJsonObject& values = {}) {
        Pbr::TextureSlotState state;
        state.enabled = enabled;
        state.expanded = enabled;
        state.path = QStringLiteral("");
        state.values = values;
        m_document.setTextureSlot(set, key, state);
    };

    if (templateName == QStringLiteral("Standard Metal")) {
        m_document.setShaderMode(Pbr::ShaderMode::StandardSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), true,
            {{"specular_roughness", 0.22}, {"base_metalness", 1.0}, {"ambient_occlusion", 1.0}, {"specular_weight", 1.0}});
    } else if (templateName == QStringLiteral("Painted Metal")) {
        m_document.setShaderMode(Pbr::ShaderMode::StandardSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), true,
            {{"specular_roughness", 0.32}, {"base_metalness", 0.15}, {"ambient_occlusion", 1.0}, {"specular_weight", 1.0}});
        m_document.setSecondaryUvEnabled(true);
        setSlot(QStringLiteral("UV1"), QStringLiteral("secondaryBaseColor"), true,
            {{"base_color_tint", QStringLiteral("#FFFFFF")}, {"base_layer_blend", QStringLiteral("Masked Replace")}});
        setSlot(QStringLiteral("UV1"), QStringLiteral("secondaryLayerCoverage"), true);
    } else if (templateName == QStringLiteral("Plastic")) {
        m_document.setShaderMode(Pbr::ShaderMode::StandardSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryRmaos"), true,
            {{"specular_roughness", 0.42}, {"base_metalness", 0.0}, {"ambient_occlusion", 1.0}, {"specular_weight", 1.0}});
    } else if (templateName == QStringLiteral("Glass")) {
        m_document.setShaderMode(Pbr::ShaderMode::GlassSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryTransmissionAbsorption"), true,
            {{"transmission_color", QStringLiteral("#EAF7FF")}, {"transmission_thickness", 1.0}, {"transmission_ior", 1.5}});
        m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Physical Transmission"));
    } else if (templateName == QStringLiteral("Skin")) {
        m_document.setShaderMode(Pbr::ShaderMode::StandardSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), true,
            {{"subsurface_color", QStringLiteral("#F2A38F")}, {"subsurface_weight", 0.8}, {"subsurface_thickness_scale", 1.0},
                {"subsurface_mode", QStringLiteral("Combined")}, {"subsurface_profile", QStringLiteral("Skin")}});
    } else if (templateName == QStringLiteral("Leaves") || templateName == QStringLiteral("Vegetation")) {
        m_document.setShaderMode(Pbr::ShaderMode::StandardSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primarySubsurface"), true,
            {{"subsurface_color", QStringLiteral("#A9C779")}, {"subsurface_weight", 0.45}});
        m_document.setThinWalled(true);
        m_document.setSetting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Alpha Test"));
    } else if (templateName == QStringLiteral("Hair")) {
        m_document.setShaderMode(Pbr::ShaderMode::HairSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryHairDirection"), true);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryHairScatter"), true,
            {{"hair_scatter_color", QStringLiteral("#8B5A3C")}});
    } else if (templateName == QStringLiteral("Water")) {
        m_document.setShaderMode(Pbr::ShaderMode::WaterSurface);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryWaterFlow"), true,
            {{"water_flow_speed", 0.05}, {"water_flow_strength", 1.0}});
        m_document.setSetting(QStringLiteral("Shading/Water"), QStringLiteral("ior"), 1.333);
    } else if (templateName == QStringLiteral("Physically Lit Effect")) {
        m_document.setShaderMode(Pbr::ShaderMode::PhysicallyLitEffect);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryParticleGradient"), true);
        setSlot(QStringLiteral("UV0"), QStringLiteral("primaryEmissive"), true,
            {{"emission_color", QStringLiteral("#FFFFFF")}, {"emission_luminance", 100.0}});
    } else if (templateName == QStringLiteral("Landscape")) {
        m_document.setShaderMode(Pbr::ShaderMode::LandscapeSurface);
        setSlot(QStringLiteral("Landscape"), QStringLiteral("baseColorArray"), true);
        setSlot(QStringLiteral("Landscape"), QStringLiteral("normalHeightArray"), true);
        setSlot(QStringLiteral("Landscape"), QStringLiteral("rmaosArray"), true,
            {{"specular_weight", 1.0}});
    }
    m_undoStack->clear();
    m_undoStack->resetClean();
    m_document.setModified(true);
    rebuildWorkspace(m_document.shaderMode() == Pbr::ShaderMode::LandscapeSurface
        ? QStringLiteral("Landscape") : QStringLiteral("Primary UV Textures"));
    updateWindowTitle();
    statusBar()->showMessage(tr("Created %1 template").arg(templateName), 3000);
}

QWidget* MainWindow::createCompiledMapsPage()
{
    auto page = createPage(tr("Compiled Maps"),
        tr("Final packed runtime textures referenced by this compiled .pbrm."));
    page.content->removeWidget(page.header);
    delete page.header;

    struct CompiledEntry {
        QString authoredPath;
        QStringList channelBindings;
        bool hasSrgb = false;
    };

    QVector<CompiledEntry> entries;
    QStringList foldedConstants;
    bool isV7 = false;

    // 1. Inspect raw .pbrm JSON first so v7 { textures[], inputs{} } exact swizzles are shown.
    if (!m_document.fileName().isEmpty() && QFileInfo::exists(m_document.fileName())) {
        QFile f(m_document.fileName());
        if (f.open(QIODevice::ReadOnly)) {
            QByteArray raw = f.readAll();
            if (raw.size() >= 12 && raw.left(4) == "PBRM") {
                quint32 sz = 0;
                memcpy(&sz, raw.constData() + 8, 4);
                if (qint64(12) + qint64(sz) <= raw.size())
                    raw = raw.mid(12, int(sz));
            }
            const QJsonObject root = QJsonDocument::fromJson(raw).object();
            if (root.value(QStringLiteral("textures")).isArray()) {
                isV7 = true;
                const QJsonArray texArr = root.value(QStringLiteral("textures")).toArray();
                entries.resize(texArr.size());
                for (int i = 0; i < texArr.size(); ++i)
                    entries[i].authoredPath = texArr.at(i).toString().trimmed();

                const QJsonObject inputs = root.value(QStringLiteral("inputs")).toObject();
                for (auto it = inputs.constBegin(); it != inputs.constEnd(); ++it) {
                    if (it.value().isObject()) {
                        const QJsonObject b = it.value().toObject();
                        const int idx = b.value(QStringLiteral("tex")).toInt(-1);
                        const QString swz = b.value(QStringLiteral("swizzle")).toString().toUpper();
                        const bool srgb = b.value(QStringLiteral("srgb")).toBool(false);
                        if (idx >= 0 && idx < entries.size()) {
                            entries[idx].channelBindings.append(
                                QStringLiteral("%1 → %2%3").arg(swz, it.key(), srgb ? QStringLiteral(" (sRGB)") : QString()));
                            if (srgb) entries[idx].hasSrgb = true;
                        }
                    } else if (it.value().isDouble()) {
                        foldedConstants.append(QStringLiteral("%1 = %2").arg(it.key(), QString::number(it.value().toDouble(), 'g', 4)));
                    } else if (it.value().isArray()) {
                        QStringList nums;
                        for (const QJsonValue& v : it.value().toArray())
                            nums.append(QString::number(v.toDouble(), 'g', 3));
                        foldedConstants.append(QStringLiteral("%1 = [%2]").arg(it.key(), nums.join(QStringLiteral(", "))));
                    }
                }
            }
        }
    }

    // 2. Fallback for v6 / slot-based .pbrm: deduplicate enabled slot textures across UV0/UV1/UV2.
    if (entries.isEmpty()) {
        QHash<QString, int> byPath;
        auto slotSummary = [](const QString& slotName) -> QString {
            const QString lower = slotName.toLower();
            if (lower.contains(QLatin1String("basecolor"))) return QStringLiteral("RGB → base_color (sRGB)  •  A → geometry_opacity");
            if (lower.contains(QLatin1String("rmaos"))) return QStringLiteral("R → specular_roughness  •  G → base_metalness  •  B → ambient_occlusion  •  A → specular_weight");
            if (lower.contains(QLatin1String("detailnormal"))) return QStringLiteral("RG → detail_normal");
            if (lower.contains(QLatin1String("dynamicnormal"))) return QStringLiteral("RG → dynamic_normal");
            if (lower.contains(QLatin1String("bentnormal"))) return QStringLiteral("RG → bent_normal");
            if (lower.contains(QLatin1String("normal"))) return QStringLiteral("RG → geometry_normal  •  B → height");
            if (lower.contains(QLatin1String("emissive"))) return QStringLiteral("RGB → emission_color (sRGB)  •  A → emission_mask");
            if (lower.contains(QLatin1String("specularcolor"))) return QStringLiteral("RGB → specular_color  •  A → specular_ior");
            if (lower.contains(QLatin1String("tintmask"))) return QStringLiteral("RGBA → tint_mask_1..4");
            if (lower.contains(QLatin1String("surfacestate"))) return QStringLiteral("RGBA → surface_state_mask_1..4");
            if (lower.contains(QLatin1String("distortion"))) return QStringLiteral("RG → distortion");
            if (lower.contains(QLatin1String("fresnelrim"))) return QStringLiteral("R → fresnel_rim_mask");
            return slotName;
        };
        const QStringList sets = {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")};
        for (const QString& set : sets) {
            if (set == QLatin1String("UV1") && !m_document.secondaryUvEnabled()) continue;
            if (set == QLatin1String("UV2") && !m_document.tertiaryUvEnabled()) continue;
            const QJsonObject setObj = m_document.textureSet(set);
            for (auto it = setObj.constBegin(); it != setObj.constEnd(); ++it) {
                const QJsonObject slot = it.value().toObject();
                if (!slot.value(QStringLiteral("enabled")).toBool(false)) continue;
                const QString path = slot.value(QStringLiteral("path")).toString().trimmed();
                if (path.isEmpty()) continue;
                const QString key = path.toLower();
                const QString label = (set == QLatin1String("UV0") ? QString() : (set + QStringLiteral(" "))) + slotSummary(it.key());
                auto found = byPath.constFind(key);
                if (found != byPath.cend()) {
                    if (!entries[found.value()].channelBindings.contains(label))
                        entries[found.value()].channelBindings.append(label);
                } else {
                    byPath.insert(key, entries.size());
                    CompiledEntry e;
                    e.authoredPath = path;
                    e.channelBindings.append(label);
                    e.hasSrgb = it.key().contains(QLatin1String("BaseColor"), Qt::CaseInsensitive)
                             || it.key().contains(QLatin1String("Emissive"), Qt::CaseInsensitive);
                    entries.append(std::move(e));
                }
            }
        }
    }

    // Header summary bar
    qint64 totalBytes = 0;
    QVector<TextureImage::Diagnostics> diags;
    diags.reserve(entries.size());
    for (const CompiledEntry& e : entries) {
        const auto d = TextureImage::inspect(e.authoredPath, m_textureRoot);
        if (d.valid && d.fileSize > 0) totalBytes += d.fileSize;
        diags.append(d);
    }

    auto* headerCard = new QFrame(page.page);
    headerCard->setObjectName(QStringLiteral("Card"));
    auto* headerRow = new QHBoxLayout(headerCard);
    headerRow->setContentsMargins(10, 7, 10, 7);
    headerRow->setSpacing(6);
    auto* titleLbl = new QLabel(tr("Compiled Maps"), headerCard);
    titleLbl->setObjectName(QStringLiteral("SectionTitle"));
    auto* verBadge = new QLabel(isV7 ? tr("PBRM v7") : tr("PBRM v6"), headerCard);
    verBadge->setObjectName(QStringLiteral("PathBadge"));
    const QString sizeStr = totalBytes >= (1024 * 1024)
        ? tr("%1 MiB").arg(double(totalBytes) / (1024.0 * 1024.0), 0, 'f', 1)
        : (totalBytes > 0 ? tr("%1 KiB").arg(double(totalBytes) / 1024.0, 0, 'f', 0) : tr("0 B"));
    auto* statsLbl = new QLabel(tr("%1 compiled texture(s)  •  %2 total").arg(entries.size()).arg(sizeStr), headerCard);
    statsLbl->setObjectName(QStringLiteral("Muted"));
    headerRow->addWidget(titleLbl);
    headerRow->addWidget(verBadge);
    headerRow->addStretch(1);
    headerRow->addWidget(statsLbl);
    page.content->addWidget(headerCard);

    if (entries.isEmpty()) {
        addInfoCard(page.content, tr("No compiled texture maps"),
            tr("This material uses constant values only and references no compiled texture files."), false);
    }

    for (int i = 0; i < entries.size(); ++i) {
        const CompiledEntry& e = entries[i];
        const TextureImage::Diagnostics& d = diags[i];
        const QString fileName = QFileInfo(e.authoredPath).fileName();
        const QString resolved = d.resolvedPath.isEmpty()
            ? TextureImage::resolvePath(e.authoredPath, m_textureRoot) : d.resolvedPath;

        auto* card = new QFrame(page.page);
        card->setObjectName(QStringLiteral("Card"));
        card->setProperty("searchText", fileName + QLatin1Char(' ') + e.authoredPath + QLatin1Char(' ') + e.channelBindings.join(QLatin1Char(' ')));
        auto* row = new QHBoxLayout(card);
        row->setContentsMargins(8, 7, 8, 7);
        row->setSpacing(10);

        // 64x64 clickable async thumbnail (single-click: preview in viewport; double-click: open in default app)
        class CompiledThumbButton final : public QToolButton {
        public:
            explicit CompiledThumbButton(QWidget* parent = nullptr) : QToolButton(parent) {
                m_clickTimer.setSingleShot(true);
                connect(&m_clickTimer, &QTimer::timeout, this, [this] {
                    if (onSingleClick) onSingleClick();
                });
            }
            std::function<void()> onSingleClick;
            std::function<void()> onDoubleClick;
        protected:
            void mousePressEvent(QMouseEvent* event) override {
                if (event->button() == Qt::LeftButton && m_clickTimer.isActive())
                    m_clickTimer.stop();
                QToolButton::mousePressEvent(event);
            }
            void mouseReleaseEvent(QMouseEvent* event) override {
                if (event->button() == Qt::LeftButton && rect().contains(event->pos())) {
                    if (m_ignoreNextRelease) {
                        m_ignoreNextRelease = false;
                        QToolButton::mouseReleaseEvent(event);
                        return;
                    }
                    m_clickTimer.start(std::min(240, QApplication::doubleClickInterval()));
                }
                QToolButton::mouseReleaseEvent(event);
            }
            void mouseDoubleClickEvent(QMouseEvent* event) override {
                if (event->button() == Qt::LeftButton) {
                    m_clickTimer.stop();
                    m_ignoreNextRelease = true;
                    if (onDoubleClick) onDoubleClick();
                    event->accept();
                    return;
                }
                QToolButton::mouseDoubleClickEvent(event);
            }
        private:
            QTimer m_clickTimer;
            bool m_ignoreNextRelease = false;
        };

        auto* thumb = new CompiledThumbButton(card);
        thumb->setFixedSize(64, 64);
        thumb->setIconSize(QSize(60, 60));
        thumb->setCursor(Qt::PointingHandCursor);
        thumb->setText(QStringLiteral("DDS"));
        thumb->setToolTip(tr("Click: preview %1 in viewport. Double-click: open in default app. Right-click: menu.").arg(fileName));
        thumb->setStyleSheet(QStringLiteral(
            "QToolButton { background: #1e2024; color: #8c939f; border: 1px solid #444850; border-radius: 4px; padding: 0px; font-weight: 600; }"
            "QToolButton:hover { border: 1px solid #9aa4b4; }"
            "QToolButton:pressed { border: 1px solid #cbd3e0; }"));
        const QSize thumbSize(60, 60);
        auto applyThumb = [thumb](const QImage& img) {
            if (!thumb || img.isNull()) return;
            thumb->setText(QString());
            thumb->setIcon(QIcon(QPixmap::fromImage(img)));
        };
        const QImage cachedThumb = TextureCache::cachedThumbnail(e.authoredPath, m_textureRoot, thumbSize);
        if (!cachedThumb.isNull()) applyThumb(cachedThumb);
        else TextureCache::requestThumbnail(e.authoredPath, m_textureRoot, thumbSize, thumb, applyThumb);

        auto openDefault = [resolved] {
            if (!resolved.isEmpty() && QFileInfo::exists(resolved))
                QDesktopServices::openUrl(QUrl::fromLocalFile(resolved));
        };
        auto showExplorer = [resolved] {
            if (!resolved.isEmpty() && QFileInfo::exists(resolved))
                QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,") + QDir::toNativeSeparators(resolved)});
        };
        auto inspectIn2D = [this, fileName, e] {
            if (m_preview)
                m_preview->inspectTexture(fileName, e.authoredPath,
                    {QStringLiteral("RGB"), QStringLiteral("R"), QStringLiteral("G"), QStringLiteral("B"), QStringLiteral("A")},
                    e.hasSrgb ? QColor(0x52, 0x80, 0xb8) : QColor(0x6c, 0x76, 0x88));
        };
        thumb->onSingleClick = inspectIn2D;
        thumb->onDoubleClick = openDefault;
        auto showCompiledMenu = [card, e, openDefault, showExplorer, inspectIn2D](const QPoint& globalPos) {
            QMenu menu(card);
            menu.addAction(tr("Open in Default App"), openDefault);
            menu.addAction(tr("Show in Explorer"), showExplorer);
            menu.addAction(tr("Preview in Viewport"), inspectIn2D);
            menu.addSeparator();
            menu.addAction(tr("Copy Path"), [e] {
                if (QClipboard* cb = QApplication::clipboard()) cb->setText(e.authoredPath);
            });
            menu.exec(globalPos);
        };
        thumb->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(thumb, &QWidget::customContextMenuRequested, thumb, [thumb, showCompiledMenu](const QPoint& pos) {
            showCompiledMenu(thumb->mapToGlobal(pos));
        });
        card->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(card, &QWidget::customContextMenuRequested, card, [card, showCompiledMenu](const QPoint& pos) {
            showCompiledMenu(card->mapToGlobal(pos));
        });
        row->addWidget(thumb, 0, Qt::AlignTop);

        // Info column
        auto* info = new QVBoxLayout();
        info->setContentsMargins(0, 0, 0, 0);
        info->setSpacing(3);

        auto* topLine = new QHBoxLayout();
        topLine->setContentsMargins(0, 0, 0, 0);
        topLine->setSpacing(6);
        auto* nameLbl = new QLabel(fileName.isEmpty() ? e.authoredPath : fileName, card);
        nameLbl->setObjectName(QStringLiteral("SectionTitle"));
        topLine->addWidget(nameLbl);
        const QString comp = d.valid ? d.compressionLabel() : QString();
        if (!comp.isEmpty()) {
            auto* fmtBadge = new QLabel(comp, card);
            fmtBadge->setStyleSheet(QStringLiteral(
                "background: %1; color: %2; font-size: 8pt; font-weight: 600; padding: 1px 6px; border-radius: 3px;")
                .arg(e.hasSrgb ? QStringLiteral("#2a425e") : QStringLiteral("#2c3c36"),
                     e.hasSrgb ? QStringLiteral("#b8d7f7") : QStringLiteral("#a9dfc7")));
            topLine->addWidget(fmtBadge);
        }
        topLine->addStretch(1);
        info->addLayout(topLine);

        auto* pathLbl = new QLabel(QDir::toNativeSeparators(e.authoredPath), card);
        pathLbl->setObjectName(QStringLiteral("Muted"));
        pathLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        info->addWidget(pathLbl);

        if (!e.channelBindings.isEmpty()) {
            auto* chLbl = new QLabel(e.channelBindings.join(QStringLiteral(" - ")), card);
            chLbl->setWordWrap(true);
            chLbl->setStyleSheet(QStringLiteral("color: #d6dbe3; font-size: 8.5pt;"));
            info->addWidget(chLbl);
        }

        const QString metaText = d.valid ? d.summary() : (d.error.isEmpty() ? tr("File not found on disk") : d.error);
        auto* metaLbl = new QLabel(metaText, card);
        const bool isPow2 = d.valid && d.width > 0 && d.height > 0
            && ((d.width & (d.width - 1)) == 0) && ((d.height & (d.height - 1)) == 0);
        const QString metaColor = !d.valid ? QStringLiteral("#d96b6b")
            : (!isPow2 ? QStringLiteral("#d4a259") : QStringLiteral("#8f96a3"));
        metaLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(metaColor));
        info->addWidget(metaLbl);

        row->addLayout(info, 1);

        // Action buttons
        auto* actions = new QVBoxLayout();
        actions->setContentsMargins(0, 0, 0, 0);
        actions->setSpacing(6);
        auto* inspectBtn = new QPushButton(tr("Inspect"), card);
        inspectBtn->setToolTip(tr("Preview this compiled texture and its R/G/B/A channels in the 2D viewer."));
        connect(inspectBtn, &QPushButton::clicked, this, inspectIn2D);
        auto* openBtn = new QPushButton(tr("Open"), card);
        openBtn->setEnabled(!resolved.isEmpty() && QFileInfo::exists(resolved));
        connect(openBtn, &QPushButton::clicked, this, openDefault);
        auto* expBtn = new QPushButton(tr("Explorer"), card);
        expBtn->setEnabled(!resolved.isEmpty() && QFileInfo::exists(resolved));
        connect(expBtn, &QPushButton::clicked, this, showExplorer);
        actions->addWidget(inspectBtn);
        actions->addWidget(openBtn);
        actions->addWidget(expBtn);
        actions->addStretch(1);
        row->addLayout(actions, 0);

        page.content->addWidget(card);
    }

    if (!foldedConstants.isEmpty()) {
        foldedConstants.sort(Qt::CaseInsensitive);
        auto* foldCard = new QFrame(page.page);
        foldCard->setObjectName(QStringLiteral("Card"));
        auto* foldLay = new QVBoxLayout(foldCard);
        foldLay->setContentsMargins(10, 7, 10, 7);
        foldLay->setSpacing(6);
        auto* foldTitle = new QLabel(tr("Scalar & Folded Constants (%1)").arg(foldedConstants.size()), foldCard);
        foldTitle->setObjectName(QStringLiteral("SectionTitle"));
        auto* foldBody = new QLabel(foldedConstants.join(QStringLiteral(" - ")), foldCard);
        foldBody->setObjectName(QStringLiteral("Muted"));
        foldBody->setWordWrap(true);
        foldLay->addWidget(foldTitle);
        foldLay->addWidget(foldBody);
        page.content->addWidget(foldCard);
    }

    page.content->addStretch(1);
    return page.page;
}

void MainWindow::showHotspotsDialog()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Hotspot Layout Editor (.hotspot)"));
    dialog.resize(1080, 700);
    dialog.setMinimumSize(780, 520);

    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(10);

    auto* editor = new HotspotEditorWidget(&dialog);
    const Pbr::TextureSlotState baseColorSlot = m_document.textureSlot(QStringLiteral("UV0"), QStringLiteral("primaryBaseColor"));
    const QString hotspotSetting = m_document.setting(QStringLiteral("Hotspots"), QStringLiteral("file"), QString()).toString();
    editor->setMaterialContext(m_document.fileName(), m_textureRoot, baseColorSlot, hotspotSetting, isCompiledReadOnly());
    connect(editor, &HotspotEditorWidget::hotspotFileChanged, this, [this](const QString& authoredPath) {
        applyDocumentChange(tr("Link Hotspot Layout"), [this, authoredPath] {
            m_document.setSetting(QStringLiteral("Hotspots"), QStringLiteral("file"), authoredPath);
        });
    });
    connect(editor, &HotspotEditorWidget::statusMessageRequested, this, [this](const QString& msg) {
        statusBar()->showMessage(msg, 5000);
    });
    layout->addWidget(editor, 1);

    auto* footer = new QHBoxLayout();
    footer->addStretch(1);
    auto* closeBtn = new QPushButton(tr("Close"), &dialog);
    connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    footer->addWidget(closeBtn);
    layout->addLayout(footer);

    dialog.exec();
    rebuildWorkspace(m_currentPage);
}

