#pragma once

#include "materialdocument.h"

#include <QColor>
#include <QFrame>
#include <QJsonValue>
#include <QString>

class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;
class QVBoxLayout;
class QWidget;
class DragNumericEdit;
class ColorEdit;

// Single-input Valve Source 2 / OpenPBR authoring card.
//
// Each card represents ONE OpenPBR input (e.g. Base Color, Specular Roughness,
// Base Metalness, Ambient Occlusion, Geometry Normal, etc.): either a single
// loose texture path (PNG/TGA/DDS) OR a scalar/color constant. Under the hood
// it reads/writes the corresponding MaterialDocument slot + channel binding so
// the live Vulkan preview, .pbrmsrc save, and v7 Compile/Auto-Pack stay 100% in sync.
struct OpenPbrInputSpec {
    QString paramName;       // Canonical OpenPBR name ("specular_roughness", "base_color", ...)
    QString title;           // Display title ("Specular Roughness", "Base Color", ...)
    QString subtitle;        // Short hint ("Linear scalar [0..1]", "sRGB color", "Tangent-space RG normal")
    QString badge;           // Short token ("BC", "R", "M", "AO", "N", ...)
    QColor badgeColor;
    QString slotKey;         // Backing UV0 slot ("primaryBaseColor", "primaryRmaos", ...)
    QString swapKey;         // "swapR", "swapG", "swapB", "swapA", or empty for primary slot path (RGB/RG)
    QString overrideKey;     // Backing override toggle ("specular_roughness_override", ...)
    bool isColor = false;
    bool isNormal = false;
    double defaultNumber = 0.0;
    double minNumber = 0.0;
    double maxNumber = 1.0;
    double stepNumber = 0.005;
    QString defaultColor = QStringLiteral("#FFFFFF");
    bool defaultExpanded = false;
};

class OpenPbrInputCard : public QFrame {
    Q_OBJECT
public:
    OpenPbrInputCard(const OpenPbrInputSpec& spec,
                     const Pbr::TextureSlotState& slotState,
                     const QString& textureRoot,
                     bool isSourceFile,
                     QWidget* parent = nullptr);

    static constexpr int LabelColumnWidth = 135;

    const OpenPbrInputSpec& spec() const { return m_spec; }
    static bool isSpecActive(const OpenPbrInputSpec& spec, const Pbr::TextureSlotState& slotState);
    bool isInputActive() const;
    void setExpanded(bool expanded);
    void setRemovable(bool removable);
    void resetToDefaults();
    void addExtraWidget(QWidget* widget);

signals:
    void inputEdited(const QString& slotKey,
                     const QString& swapKey,
                     const QString& overrideKey,
                     const QString& paramName,
                     bool enabled,
                     const QString& path,
                     const QJsonValue& constantValue);
    void previewRequested(const QString& slotKey);
    void fillMatchingRequested(const QString& paramName, const QString& path);
    void textureSettingsChanged(const QString& slotKey, const QString& paramName, const QJsonObject& settings);
    void linkChanged(const QString& slotKey,
                     const QString& swapKey,
                     const QString& overrideKey,
                     const QString& paramName,
                     const QJsonObject& linkObj);
    void toolsRequested(const QString& slotKey, const QString& paramName, const QPoint& globalPos);
    void removeRequested();

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void updateUiState();
    void updateThumbnail();
    void emitChange();
    void browseTexture();
    void openInDefaultApp();
    void showThumbnailMenu(const QPoint& globalPos);
    void openTextureSettingsDialog();
    void openLinkMenu();
    void updateGearButtonStyle();
    void updateLinkButtonStyle();

    OpenPbrInputSpec m_spec;
    QString m_textureRoot;
    bool m_isSourceFile = false;
    bool m_enabled = false;
    bool m_expanded = false;
    QString m_path;
    QString m_sourceChannel = QStringLiteral("R");
    QJsonValue m_constantValue;
    QJsonObject m_texSettings;
    QJsonObject m_linkInfo;

    QToolButton* m_enableButton = nullptr;
    QToolButton* m_collapseButton = nullptr;
    QToolButton* m_previewButton = nullptr;
    QToolButton* m_toolsButton = nullptr;
    QToolButton* m_linkButton = nullptr;
    QToolButton* m_gearButton = nullptr;
    QToolButton* m_menuButton = nullptr;
    QToolButton* m_removeButton = nullptr;
    QLabel* m_title = nullptr;
    QLabel* m_subtitle = nullptr;
    QWidget* m_body = nullptr;
    QVBoxLayout* m_bodyLayout = nullptr;
    QLineEdit* m_pathEdit = nullptr;
    QPushButton* m_browseButton = nullptr;
    QPushButton* m_clearButton = nullptr;
    QLabel* m_infoLabel = nullptr;
    DragNumericEdit* m_numberEdit = nullptr;
    ColorEdit* m_colorEdit = nullptr;
};
