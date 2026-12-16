#pragma once

#include "materialdocument.h"
#include "textureslotwidget.h"

#include <QMainWindow>
#include <QMap>
#include <QSet>

#include <functional>
#include <memory>

namespace Bgsm { struct Material; }

class QAction;
class QCloseEvent;
class QComboBox;
class QDragEnterEvent;
class QDropEvent;
class QCompleter;
class QFileSystemWatcher;
class QFrame;
class QHBoxLayout;
class QLineEdit;
class QTimer;
class QListWidget;
class QListWidgetItem;
class QLocalServer;
class QMenu;
class QStackedWidget;
class QSplitter;
class QTabBar;
class QToolButton;
class QTreeWidget;
class QUndoStack;
class QVBoxLayout;
class MaterialPreviewWidget;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr, bool deferInitialWorkspace = false);
    void ensureWorkspaceBuilt();
    bool openFile(const QString& fileName);
    void restoreLastSession();
    // Opens straight into the converter. Used by --converter so UI changes
    // there can be captured without driving the workspace combo by hand.
    // Force-enables the experimental gate for this session only, so the
    // verification harnesses keep working without touching the user's option.
    // One trained model per map role, chosen once instead of guessed per node.
    // Picks the first queued material, so a capture shows the graph rather
    // than the "pick a material" placeholder.
    const Pbr::MaterialDocument& document() const { return m_document; }

protected:
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    struct PageLayout {
        QWidget* page = nullptr;
        QVBoxLayout* content = nullptr;
        QFrame* header = nullptr;
        QVBoxLayout* headerLayout = nullptr;
    };

    void buildWindow();
    void buildTitleBar();
    void updateTitleBarIcons();
    void buildMenus();
    void startLiveIpcServer();
    QJsonObject handleLiveIpcCommand(const QString& cmd, const QJsonObject& args);
    // The converter is experimental and opt-in. When it is off the mode
    // dropdown must not merely disable it — it must not offer it at all.
    void rebuildWorkspace(const QString& preferredPage = QStringLiteral("Primary UV Textures"));
    void rebuildNavigation();
    void addNavigationSection(const QString& title);
    void addNavigationPage(const QString& title);
    void addUvLayerToggleItem(const QString& layerName, bool layerEnabled, const std::function<void(bool)>& setLayerEnabled);
    void toggleNavigationSection(QListWidgetItem* item);
    int validationSeverity() const;
    void setAdvancedInterface(bool enabled);
    void setCurrentTextureCardsExpanded(bool expanded);
    QWidget* ensurePageMaterialized(const QString& title);
    void ensureAllPagesMaterialized();
    void applyReadOnlyToPage(const QString& name, QWidget* page);
    void showPage(const QString& title);
    void filterCurrentPage(const QString& text);
    void refreshSearchIndex();
    void openSearchResult(const QString& displayText);

    PageLayout createPage(const QString& title, const QString& description);
    QWidget* createOverviewPage();
    QWidget* createHeaderPage();
    QWidget* createMaterialInfoPage();
    QWidget* createOverridesPage();
    QWidget* createUvPage(const QString& uvSet);
    void showHotspotsDialog();
    QWidget* createCompiledMapsPage();
    QWidget* createUvMappingPage();
    QWidget* createMaterialPage();
    QWidget* createGeometryGroupPage();
    QWidget* createShadingPage();
    QWidget* createGeometryPage();
    QWidget* createDynamicNormalsPage();
    QWidget* createVegetationPage();
    QWidget* createParticlesPage();
    QWidget* createSurfaceResponsePage();
    QWidget* createDecalsPage();
    QWidget* createLandscapePage();
    QWidget* createTransparencyPage();
    QWidget* createEnvironmentPage();
    QWidget* createAdvancedPage();
    QWidget* createValidationPage();
    bool showSettingsDialog(int initialPage = 0, const QString& ensureUpscaleParam = {},
                            const QString& ensureUpscaleFormat = {},
                            const QVector<QPair<QString, QString>>& extraUpscaleInputs = {});
    void showTextureSourceSettings();
    void showEditorSettings();
    void showPathRepairTool();
    void showBatchOperations();
    void showCompileDialog();
    void quickRecompile();
    void decompileToSourceDialog();

    TextureSlotWidget* addTextureSlot(QVBoxLayout* layout, const QString& uvSet, const TextureSlotSpec& spec);
    void addGroupTitle(QVBoxLayout* layout, const QString& title);
    void addInfoCard(QVBoxLayout* layout, const QString& title, const QString& text, bool warning = false);
    QFrame* addSettingsCard(QVBoxLayout* layout, const QString& section, const QString& title, const QVector<FieldSpec>& fields);
    QWidget* createSettingEditor(const QString& section, const FieldSpec& field);
    QVector<TextureSlotSpec> textureSlotsFor(Pbr::ShaderMode mode, const QString& uvSet) const;
    QVector<TextureSlotSpec> landscapeSlots() const;
    void applyDocumentChange(const QString& description, const std::function<void()>& mutation);
    void restoreDocument(const Pbr::MaterialDocument& document);
    void copyUvLayer(const QString& uvSet);
    void pasteUvLayer(const QString& uvSet);
    void resetUvLayer(const QString& uvSet);
    void applyMaterialTemplate(const QString& templateName);

    void newDocument();
    void openDocument();
    bool saveDocument();
    bool saveDocumentAs();
    bool maybeSave();
    bool maybeSaveTab(int index);
    bool isCompiledReadOnly() const;
    void syncActiveTabToList();
    void switchToTab(int index);
    void closeTab(int index);
    void refreshTabBar();
    void rebuildMaterialBrowser();
    void updateBrowserWatcher();
    void saveOpenTabsSession() const;
    int findOpenTab(const QString& fileName) const;
    void updateWindowTitle();
    void updateTextureWatcher();
    void handleWatchedTextureChanged(const QString& absolutePath);
    void applyAutosaveSettings();
    void performAutosave();
    void updateRecentDirectory(const QString& fileName);
    void addRecentFile(const QString& fileName);
    void rebuildRecentMenu();
    void rebuildTemplateMenu();
    void saveCurrentAsTemplate();
    void assignCompanionTextures(const QString& uvSet, const QString& sourceKey, const QString& absolutePath);

    struct OpenTab {
        Pbr::MaterialDocument document;
        QString currentPage = QStringLiteral("Primary UV Textures");
        bool isLegacyBgsm = false;
        QString legacyPath;
        QMap<QString, QWidget*> cachedPageByName;
        QMap<QString, std::function<QWidget*()>> cachedPageFactories;
    };
    void stashActiveTabPages();
    bool restoreCachedTabPages();
    void disposeTabPages(OpenTab& tab);
    bool openLegacyBgsmTab(const QString& pathSpec);
    void showLegacyBgsmView(const QString& pathSpec);
    void hideLegacyBgsmView();
    void compileLegacyMaterial(bool askOutputPath);
    void decompileLegacyMaterial();
    void convertLegacySourceToPbr();
    void regenerateFromLegacySource(const QString& singleSlotKey = {}, const QString& singleSwapKey = {},
                                    const QString& singleOverrideKey = {}, const QString& singleParam = {});
    std::shared_ptr<Bgsm::Material> m_activeLegacyMat;
    QString m_activeLegacyPath;
    QString m_activeLegacyTexRoot;
    QVector<OpenTab> m_tabs;
    int m_activeTab = 0;
    Pbr::MaterialDocument m_document;
    QWidget* m_titleBar = nullptr;
    QMenuBar* m_menuBar = nullptr;
    QLabel* m_titleLabel = nullptr;
    QToolButton* m_minButton = nullptr;
    QToolButton* m_maxButton = nullptr;
    QToolButton* m_closeButton = nullptr;
    bool m_winFrameInitialized = false;
    QTabBar* m_documentTabs = nullptr;
    QToolButton* m_newTabButton = nullptr;
    QPushButton* m_compileButton = nullptr;
    QPushButton* m_compileDropButton = nullptr;
    QFrame* m_compiledBanner = nullptr;
    QLineEdit* m_search = nullptr;
    QWidget* m_pbrSearchHost = nullptr;
    QCompleter* m_searchCompleter = nullptr;
    QListWidget* m_navigation = nullptr;
    QFrame* m_navBar = nullptr;
    QHBoxLayout* m_navBarLayout = nullptr;
    QMap<QString, QToolButton*> m_navButtons;
    QStackedWidget* m_pages = nullptr;
    QWidget* m_pbrTabbedHost = nullptr;
    QWidget* m_legacyBgsmView = nullptr;
    QTreeWidget* m_materialBrowser = nullptr;
    QLineEdit* m_browserFilter = nullptr;
    QToolButton* m_browserTypeFilterBtn = nullptr;
    bool m_filterPbrmSrc = true;
    bool m_filterPbrm = true;
    bool m_filterBgsmSrc = true;
    bool m_filterBgsm = true;
    bool m_filterNif = true;
    QLabel* m_browserRootLabel = nullptr;
    QString m_browserRoot;
    QStringList m_browserRoots;
    QFileSystemWatcher* m_browserWatcher = nullptr;
    QTimer* m_browserReloadTimer = nullptr;
    int m_browserScanGen = 0;
    MaterialPreviewWidget* m_preview = nullptr;
    QSplitter* m_splitter = nullptr;
    QMap<QString, QWidget*> m_pageByName;
    QMap<QString, std::function<QWidget*()>> m_pageFactories;
    bool m_searchIndexDirty = true;
    QMap<QString, QPair<QString, QString>> m_searchTargets;
    QString m_currentPage;
    QString m_recentDirectory;
    QString m_textureRoot;
    QUndoStack* m_undoStack = nullptr;
    QFileSystemWatcher* m_textureWatcher = nullptr;
    QTimer* m_textureReloadTimer = nullptr;
    QTimer* m_autosaveTimer = nullptr;
    QSet<QString> m_pendingTextureReloads;
    QMenu* m_recentMenu = nullptr;
    QMenu* m_templateMenu = nullptr;
    QAction* m_previewAction = nullptr;
    QLocalServer* m_ipcServer = nullptr;
    bool m_advancedInterface = false;
    QString m_navigationSection;
};
