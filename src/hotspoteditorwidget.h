#pragma once

#include "hotspotdocument.h"
#include "materialdocument.h"

#include <QImage>
#include <QWidget>

class DragNumericEdit;
class QCheckBox;
class QComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;

class HotspotCanvas;

class HotspotEditorWidget final : public QWidget {
    Q_OBJECT

public:
    explicit HotspotEditorWidget(QWidget* parent = nullptr);

    void setMaterialContext(const QString& materialFilePath,
        const QString& textureRoot,
        const Pbr::TextureSlotState& baseColorSlot,
        const QString& hotspotFileSetting,
        bool readOnly);

    void setReadOnly(bool readOnly);
    QString resolvedHotspotPath() const;
    bool isDirty() const { return m_dirty; }
    bool confirmDiscardUnsavedChanges();

signals:
    void hotspotFileChanged(const QString& authoredPath);
    void statusMessageRequested(const QString& message);

private:
    void refreshTexturePreview();
    void loadFromPath(const QString& filePath);
    void createNewFile();
    void openExistingFile();
    void saveCurrentFile();

    void syncFromDocument();
    void syncRectList();
    void syncInspectorFromSelection();
    void applyInspectorToSelection();
    void setDirty(bool dirty);
    QString toAuthoredPath(const QString& absolutePath) const;
    QString resolveHotspotSetting(const QString& setting) const;

    HotspotDocument m_doc;
    QString m_materialFilePath;
    QString m_textureRoot;
    Pbr::TextureSlotState m_baseColorSlot;
    QString m_currentFilePath;
    bool m_readOnly = false;
    bool m_dirty = false;
    bool m_updatingUi = false;
    int m_selectedIndex = -1;

    QLineEdit* m_pathEdit = nullptr;
    QPushButton* m_newButton = nullptr;
    QPushButton* m_openButton = nullptr;
    QPushButton* m_saveButton = nullptr;
    QComboBox* m_gridCombo = nullptr;
    QCheckBox* m_showGridCheck = nullptr;

    HotspotCanvas* m_canvas = nullptr;
    QListWidget* m_rectList = nullptr;
    QPushButton* m_addButton = nullptr;
    QPushButton* m_duplicateButton = nullptr;
    QPushButton* m_deleteButton = nullptr;

    QWidget* m_inspectorForm = nullptr;
    QLineEdit* m_nameEdit = nullptr;
    QLineEdit* m_tagEdit = nullptr;
    DragNumericEdit* m_xSpin = nullptr;
    DragNumericEdit* m_ySpin = nullptr;
    DragNumericEdit* m_wSpin = nullptr;
    DragNumericEdit* m_hSpin = nullptr;
    QCheckBox* m_tileUCheck = nullptr;
    QCheckBox* m_tileVCheck = nullptr;
    QCheckBox* m_allowRotateCheck = nullptr;
    QCheckBox* m_allowMirrorCheck = nullptr;
};
