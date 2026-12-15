#include "clicommands.h"

#include "converter.h"
#include "converternodes.h"
#include "geometryao.h"
#include "materialdocument.h"
#include "texturearchive.h"
#include "texturecache.h"
#include "textureimage.h"
#include "texturepacker.h"
#include "texturewriter.h"

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QTextStream>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <mutex>
#include <thread>
#include <vector>

namespace PbrmCli {

namespace {

QTextStream& out()
{
    static QTextStream stream(stdout);
    return stream;
}

// Splits args into flags (with optional values) and positional paths.
struct Options {
    QStringList paths;
    QHash<QString, QString> flags;   // "--flag" -> value ("" for bare flags)
    bool has(const QString& flag) const { return flags.contains(flag); }
    QString value(const QString& flag, const QString& fallback = {}) const { return flags.value(flag, fallback); }
};

// Flags in this set consume the following argument as their value.
Options parseOptions(const QStringList& args, const QSet<QString>& valueFlags)
{
    Options options;
    for (int i = 0; i < args.size(); ++i) {
        const QString& arg = args[i];
        if (arg.startsWith(QStringLiteral("--"))) {
            if (valueFlags.contains(arg) && i + 1 < args.size()) options.flags.insert(arg, args[++i]);
            else options.flags.insert(arg, QString());
        } else {
            options.paths.append(arg);
        }
    }
    return options;
}

QString effectiveTextureRoot(const Options& options)
{
    if (options.has(QStringLiteral("--texture-root"))) return options.value(QStringLiteral("--texture-root"));
    // Fallback: the editor's configured sources (predictable CI machines pass
    // the flag explicitly).
    QSettings settings;
    QString root = settings.value(QStringLiteral("textureRoot")).toString();
    if (root.isEmpty())
        root = settings.value(QStringLiteral("TextureSources/modFolders")).toStringList().value(0);
    return root;
}

QStringList collectMaterialFiles(const QStringList& targets, QStringList* missing = nullptr)
{
    QStringList files;
    for (const QString& target : targets) {
        const QFileInfo info(target);
        if (info.isDir()) {
            QDirIterator it(info.absoluteFilePath(), {QStringLiteral("*.pbrm")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) files.append(it.next());
        } else if (info.isFile()) {
            files.append(info.absoluteFilePath());
        } else if (missing) {
            missing->append(target);
        }
    }
    return files;
}

// Reads the raw JSON payload of a .pbrm envelope (any accepted version).
QByteArray rawPayload(const QString& fileName)
{
    QFile file(fileName);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint32 magic = 0, version = 0, size = 0;
    stream >> magic >> version >> size;
    if (magic != Pbr::MaterialDocument::Magic) return {};
    return file.read(size);
}

struct Finding {
    QString file;
    bool error = false;
    QString message;
};

// Prints findings as text lines or one JSON document; returns 1 if any error.
int reportFindings(const QVector<Finding>& findings, int fileCount, bool json, const QString& action)
{
    int errors = 0, warnings = 0;
    for (const Finding& finding : findings) (finding.error ? errors : warnings)++;
    if (json) {
        QJsonArray array;
        for (const Finding& finding : findings)
            array.append(QJsonObject{{QStringLiteral("file"), finding.file},
                {QStringLiteral("severity"), finding.error ? QStringLiteral("error") : QStringLiteral("warning")},
                {QStringLiteral("message"), finding.message}});
        const QJsonObject root{{QStringLiteral("action"), action}, {QStringLiteral("files"), fileCount},
            {QStringLiteral("errors"), errors}, {QStringLiteral("warnings"), warnings},
            {QStringLiteral("findings"), array}};
        out() << QJsonDocument(root).toJson(QJsonDocument::Indented) << Qt::flush;
    } else {
        for (const Finding& finding : findings)
            out() << finding.file << (finding.error ? ": error: " : ": warning: ") << finding.message << '\n';
        out() << fileCount << " file(s), " << errors << " error(s), " << warnings << " warning(s)\n" << Qt::flush;
    }
    return errors > 0 ? 1 : 0;
}

} // namespace

int runValidate(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--texture-root")});
    const QString textureRoot = effectiveTextureRoot(options);
    QStringList missing;
    const QStringList files = collectMaterialFiles(options.paths, &missing);
    QVector<Finding> findings;
    for (const QString& target : missing) findings.append({target, true, QStringLiteral("path does not exist")});
    if (files.isEmpty() && missing.isEmpty()) {
        out() << "no .pbrm files found\n" << Qt::flush;
        return 1;
    }
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString loadError;
        if (!document.load(file, &loadError)) {
            findings.append({file, true, loadError});
            continue;
        }
        QString fileTexRoot = textureRoot;
        if (fileTexRoot.isEmpty()) {
            const QString normFile = QDir::fromNativeSeparators(QFileInfo(file).absoluteFilePath());
            const int mIdx = normFile.indexOf(QStringLiteral("/Materials/"), 0, Qt::CaseInsensitive);
            if (mIdx > 0) fileTexRoot = normFile.left(mIdx) + QStringLiteral("/Textures");
        }
        const bool isCompiledPbrm = file.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive);
        if (Pbr::hasLegacySurfaceStateGroups(document))
            findings.append({file, true, QStringLiteral("legacy per-material surface state groups; extract to a definitions JSON and strip them (pbrm extract-states + strip-legacy)")});
        for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
            const QJsonObject set = document.textureSet(setName);
            for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
                if (it.key().endsWith(QStringLiteral("SurfaceStateResponse")))
                    findings.append({file, true, setName + QStringLiteral(": retired Surface State Response input; repack R into RMAOS alpha and B into Normal alpha, then strip legacy surface data")});
                const QJsonObject slotValues = it.value().toObject().value(QStringLiteral("values")).toObject();
                if (it.key().endsWith(QStringLiteral("Normal")) && slotValues.value(QStringLiteral("layerMaskInAlpha")).toBool(false))
                    findings.append({file, false, setName + QLatin1Char('/') + it.key()
                        + QStringLiteral(": retired layer-modulation-in-alpha flag; repack the mask to a Layer Coverage texture or use Height Blend coverage")});
            }
        }
        const auto checkSet = [&](const QString& setName, const QJsonObject& set) {
            for (auto it = set.constBegin(); it != set.constEnd(); ++it) {
                const auto state = Pbr::TextureSlotState::fromJson(it.value().toObject());
                if (!state.enabled) continue;
                if (!isCompiledPbrm && TextureCache::hasChannelSwaps(state.values))
                    findings.append({file, false, setName + QLatin1Char('/') + it.key()
                        + QStringLiteral(": unbaked channel sources; export a packed texture before runtime use")});
                if (state.path.trimmed().isEmpty()) continue;
                if (TextureImage::resolvePath(state.path, fileTexRoot).isEmpty()) {
                    findings.append({file, true, setName + QLatin1Char('/') + it.key()
                        + QStringLiteral(": texture cannot be resolved: ") + state.path});
                    continue;
                }
                const TextureImage::Diagnostics info = TextureImage::inspect(state.path, fileTexRoot);
                if (!info.valid)
                    findings.append({file, true, setName + QLatin1Char('/') + it.key() + QStringLiteral(": ") + info.error});
                else if (qMax(info.width, info.height) > 1 && info.mipLevels == 1)
                    findings.append({file, false, setName + QLatin1Char('/') + it.key() + QStringLiteral(": no mip chain")});
            }
        };
        for (const QString& set : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")})
            checkSet(set, document.textureSet(set));
        const QJsonObject resources = document.toJson().value(QStringLiteral("resources")).toObject();
        for (auto it = resources.constBegin(); it != resources.constEnd(); ++it)
            checkSet(it.key(), it.value().toObject());
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("validate"));
}

int runMigrate(const QStringList& args)
{
    const Options options = parseOptions(args, {});
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    int migrated = 0;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QByteArray current = rawPayload(file);
        const QByteArray next = QJsonDocument(document.toJson()).toJson(QJsonDocument::Compact);
        if (current == next) continue;
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        ++migrated;
        findings.append({file, false, dryRun ? QStringLiteral("would migrate to the current schema") : QStringLiteral("migrated to the current schema")});
    }
    if (!options.has(QStringLiteral("--json")))
        out() << migrated << (dryRun ? " file(s) would migrate\n" : " file(s) migrated\n");
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("migrate"));
}

int runExtractStates(const QStringList& args)
{
    const Options options = parseOptions(args, {});
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        if (!Pbr::hasLegacySurfaceStateGroups(document)) continue;
        const QFileInfo info(file);
        const QString target = info.absolutePath() + QLatin1Char('/') + info.completeBaseName() + QStringLiteral(".SurfaceStates.json");
        if (Pbr::extractLegacyStates(document, target, &error))
            findings.append({file, false, QStringLiteral("extracted legacy states to ") + target});
        else
            findings.append({file, true, QStringLiteral("extraction failed: ") + error});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("extract-states"));
}

int runStripLegacy(const QStringList& args)
{
    const Options options = parseOptions(args, {});
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const int removed = Pbr::stripLegacySurfaceData(document);
        if (removed == 0) continue;
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would strip ") : QStringLiteral("stripped "))
            + QString::number(removed) + QStringLiteral(" legacy surface item(s)")});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("strip-legacy"));
}

int runSetSetting(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--section"), QStringLiteral("--key"), QStringLiteral("--value")});
    const QString section = options.value(QStringLiteral("--section"));
    const QString key = options.value(QStringLiteral("--key"));
    const QString raw = options.value(QStringLiteral("--value"));
    if (section.isEmpty() || key.isEmpty() || !options.flags.contains(QStringLiteral("--value"))) {
        out() << "usage: pbrm set-setting --section <Section> --key <key> --value <value> <files-or-folders...>\n" << Qt::flush;
        return 2;
    }
    QJsonValue value;
    bool isNumber = false;
    const double number = raw.toDouble(&isNumber);
    if (raw.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) value = true;
    else if (raw.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) value = false;
    else if (isNumber) value = number;
    else value = raw;
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QJsonObject before = document.toJson();
        document.setSetting(section, key, value);
        if (document.toJson() == before) continue;
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would set ") : QStringLiteral("set "))
            + section + QLatin1Char('/') + key});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("set-setting"));
}

int runRepairPaths(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--texture-root")});
    const QString textureRoot = effectiveTextureRoot(options);
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    const QVector<TextureImage::Resource> resources = TextureImage::enumerate(textureRoot);
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QJsonObject before = document.toJson();
        QStringList notes;
        for (const QString& setName : {QStringLiteral("UV0"), QStringLiteral("UV1"), QStringLiteral("UV2")}) {
            const QJsonObject set = document.textureSet(setName);
            for (auto slotIt = set.constBegin(); slotIt != set.constEnd(); ++slotIt) {
                auto state = Pbr::TextureSlotState::fromJson(slotIt.value().toObject());
                if (state.path.trimmed().isEmpty()) continue;
                if (!TextureImage::resolvePath(state.path, textureRoot).isEmpty()) continue;
                const QString fileName = QFileInfo(state.path).fileName();
                for (const TextureImage::Resource& resource : resources) {
                    if (QFileInfo(resource.path).fileName().compare(fileName, Qt::CaseInsensitive) != 0) continue;
                    notes << setName + QLatin1Char('/') + slotIt.key() + QStringLiteral(": ") + state.path
                        + QStringLiteral(" -> ") + resource.path;
                    state.path = resource.path;
                    document.setTextureSlot(setName, slotIt.key(), state);
                    break;
                }
            }
        }
        if (document.toJson() == before) continue;
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        for (const QString& note : notes)
            findings.append({file, false, (dryRun ? QStringLiteral("would repair ") : QStringLiteral("repaired ")) + note});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("repair-paths"));
}

// Points one existing texture slot at another texture (sibling materials sharing one map).
int runSetSlot(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--set"), QStringLiteral("--slot"),
        QStringLiteral("--path"), QStringLiteral("--texture-root")});
    const QString setName = options.value(QStringLiteral("--set")).isEmpty() ? QStringLiteral("UV0")
        : options.value(QStringLiteral("--set"));
    const QString slot = options.value(QStringLiteral("--slot"));
    const QString path = options.value(QStringLiteral("--path"));
    if (slot.isEmpty() || path.isEmpty()) {
        out() << "usage: pbrm set-slot [--set UV0] --slot <slot key> --path <texture path> [--texture-root <dir>] "
                 "<files-or-folders...>\n" << Qt::flush;
        return 2;
    }
    if (options.has(QStringLiteral("--texture-root"))
        && TextureImage::resolvePath(path, effectiveTextureRoot(options)).isEmpty()) {
        out() << "texture not found under the texture root: " << path << "\n" << Qt::flush;
        return 1;
    }
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QJsonObject set = document.textureSet(setName);
        if (!set.contains(slot)) {
            findings.append({file, true, setName + QLatin1Char('/') + slot + QStringLiteral(": no such slot")});
            continue;
        }
        auto state = Pbr::TextureSlotState::fromJson(set.value(slot).toObject());
        if (state.path == path) continue;
        const QString before = state.path;
        state.path = path;
        document.setTextureSlot(setName, slot, state);
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would set ") : QStringLiteral("set ")) + setName
            + QLatin1Char('/') + slot + QStringLiteral(": ") + before + QStringLiteral(" -> ") + path});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("set-slot"));
}

// Turns one texture slot off and clears its path (a deleted map; the runtime then treats the feature as off).
int runDisableSlot(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--set"), QStringLiteral("--slot")});
    const QString setName = options.value(QStringLiteral("--set")).isEmpty() ? QStringLiteral("UV0")
        : options.value(QStringLiteral("--set"));
    const QString slot = options.value(QStringLiteral("--slot"));
    if (slot.isEmpty()) {
        out() << "usage: pbrm disable-slot [--set UV0] --slot <slot key> <files-or-folders...>\n" << Qt::flush;
        return 2;
    }
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QJsonObject set = document.textureSet(setName);
        if (!set.contains(slot)) {
            findings.append({file, true, setName + QLatin1Char('/') + slot + QStringLiteral(": no such slot")});
            continue;
        }
        auto state = Pbr::TextureSlotState::fromJson(set.value(slot).toObject());
        if (!state.enabled && state.path.isEmpty()) continue;
        const QString before = state.path;
        state.enabled = false;
        state.path.clear();
        document.setTextureSlot(setName, slot, state);
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would disable ") : QStringLiteral("disabled ")) + setName
            + QLatin1Char('/') + slot + QStringLiteral(" (was ") + before + QLatin1Char(')')});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("disable-slot"));
}

// copy-slot: the whole slot (enabled, path, values) from --from into each material, through the editor's load/save.
// Made for giving paint variants their base material's tint mask (12-05).
int runCopySlot(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--set"), QStringLiteral("--slot"),
        QStringLiteral("--from")});
    const QString setName = options.value(QStringLiteral("--set")).isEmpty() ? QStringLiteral("UV0")
        : options.value(QStringLiteral("--set"));
    const QString slot = options.value(QStringLiteral("--slot"));
    const QString from = options.value(QStringLiteral("--from"));
    if (slot.isEmpty() || from.isEmpty()) {
        out() << "usage: pbrm copy-slot [--set UV0] --slot <slot key> --from <source.pbrm> <files-or-folders...>\n"
              << Qt::flush;
        return 2;
    }
    Pbr::MaterialDocument source;
    QString error;
    if (!source.load(from, &error)) {
        out() << "cannot load " << from << ": " << error << "\n" << Qt::flush;
        return 1;
    }
    const QJsonObject sourceSet = source.textureSet(setName);
    if (!sourceSet.contains(slot)) {
        out() << from << ": " << setName << '/' << slot << ": no such slot\n" << Qt::flush;
        return 1;
    }
    const auto state = Pbr::TextureSlotState::fromJson(sourceSet.value(slot).toObject());
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QJsonObject set = document.textureSet(setName);
        if (set.value(slot).toObject() == state.toJson()) continue;
        document.setTextureSlot(setName, slot, state);
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would copy ") : QStringLiteral("copied ")) + setName
            + QLatin1Char('/') + slot + QStringLiteral(" from ") + from});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("copy-slot"));
}

// Sets values on the UV0 primarySubsurface slot and root thinWalled.
int runSetSubsurface(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--thin-walled"), QStringLiteral("--weight"),
        QStringLiteral("--mode"), QStringLiteral("--transmission"),
        QStringLiteral("--use-base-color"), QStringLiteral("--saturation"), QStringLiteral("--brightness")});
    const bool hasThinWalled = options.has(QStringLiteral("--thin-walled"));
    const bool hasWeight = options.has(QStringLiteral("--weight"));
    const bool hasMode = options.has(QStringLiteral("--mode"));
    const bool hasTransmission = options.has(QStringLiteral("--transmission"));
    const bool hasUseBaseColor = options.has(QStringLiteral("--use-base-color"));
    const bool hasSaturation = options.has(QStringLiteral("--saturation"));
    const bool hasBrightness = options.has(QStringLiteral("--brightness"));
    const bool enableSlot = options.has(QStringLiteral("--enable"));
    if (!hasThinWalled && !hasWeight && !hasMode && !hasTransmission && !hasUseBaseColor && !hasSaturation && !hasBrightness) {
        out() << "usage: pbrm set-subsurface <files-or-folders...> [--thin-walled true|false] [--weight 0..1] "
                 "[--mode \"Diffusion Profile\"|\"Thin Transmission\"|\"Combined\"] [--transmission 0..4] "
                 "[--use-base-color true|false] [--saturation 0..4] [--brightness 0..4] "
                 "[--enable] [--json] [--dry-run]\n" << Qt::flush;
        return 2;
    }
    bool thinWalled = false;
    if (hasThinWalled) {
        const QString raw = options.value(QStringLiteral("--thin-walled"));
        if (raw.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) thinWalled = true;
        else if (raw.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) thinWalled = false;
        else {
            out() << "error: --thin-walled must be true or false (got '" << raw << "')\n" << Qt::flush;
            return 2;
        }
    }
    if (hasThinWalled && thinWalled && (hasMode || hasTransmission)) {
        out() << "error: --thin-walled true cannot be combined with --mode or --transmission\n" << Qt::flush;
        return 2;
    }
    const QString mode = options.value(QStringLiteral("--mode"));
    if (hasMode && mode != QStringLiteral("Diffusion Profile") && mode != QStringLiteral("Thin Transmission")
        && mode != QStringLiteral("Combined")) {
        out() << "error: --mode must be \"Diffusion Profile\", \"Thin Transmission\", or \"Combined\" (got '"
              << mode << "')\n" << Qt::flush;
        return 2;
    }
    const auto parseRange = [&](const QString& flag, double maxVal, double& outValue) -> bool {
        bool ok = false;
        const double value = options.value(flag).toDouble(&ok);
        if (!ok || !std::isfinite(value) || value < 0.0 || value > maxVal) {
            out() << "error: " << flag << " must be a number in 0.." << maxVal << " (got '" << options.value(flag) << "')\n" << Qt::flush;
            return false;
        }
        outValue = value;
        return true;
    };
    double weight = 0.0, transmission = 0.0, saturation = 0.0, brightness = 0.0;
    if (hasWeight && !parseRange(QStringLiteral("--weight"), 1.0, weight)) return 2;
    if (hasTransmission && !parseRange(QStringLiteral("--transmission"), 4.0, transmission)) return 2;
    if (hasSaturation && !parseRange(QStringLiteral("--saturation"), 4.0, saturation)) return 2;
    if (hasBrightness && !parseRange(QStringLiteral("--brightness"), 4.0, brightness)) return 2;
    bool useBaseColor = false;
    if (hasUseBaseColor) {
        const QString raw = options.value(QStringLiteral("--use-base-color"));
        if (raw.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0) useBaseColor = true;
        else if (raw.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0) useBaseColor = false;
        else {
            out() << "error: --use-base-color must be true or false (got '" << raw << "')\n" << Qt::flush;
            return 2;
        }
    }
    const bool dryRun = options.has(QStringLiteral("--dry-run"));
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    const QString setName = QStringLiteral("UV0");
    const QString slot = QStringLiteral("primarySubsurface");
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const bool effectiveThinWalled = hasThinWalled ? thinWalled : document.thinWalled();
        if (effectiveThinWalled && (hasMode || hasTransmission)) {
            findings.append({file, true, QStringLiteral("cannot set --mode or --transmission on a thin-walled material")});
            continue;
        }
        const QJsonObject set = document.textureSet(setName);
        if (!set.contains(slot)) {
            findings.append({file, true, setName + QLatin1Char('/') + slot + QStringLiteral(": no such slot")});
            continue;
        }
        auto state = Pbr::TextureSlotState::fromJson(set.value(slot).toObject());
        if (!state.enabled && !enableSlot) {
            findings.append({file, true, setName + QLatin1Char('/') + slot + QStringLiteral(": slot is disabled")});
            continue;
        }
        QStringList changes;
        // --enable: turn a disabled slot on (constants only; its path, if any, is kept as authored).
        if (!state.enabled) {
            state.enabled = true;
            changes.append(QStringLiteral("enabled false->true"));
        }
        const auto setNumber = [&](const QString& key, double value) {
            const QJsonValue prev = state.values.value(key);
            if (prev.isDouble() && prev.toDouble() == value) return;
            const QString before = prev.isDouble() ? QString::number(prev.toDouble()) : QStringLiteral("<unset>");
            state.values.insert(key, value);
            changes.append(key + QLatin1Char(' ') + before + QStringLiteral("->") + QString::number(value));
        };
        const auto setBool = [&](const QString& key, bool value) {
            const QJsonValue prev = state.values.value(key);
            if (prev.isBool() && prev.toBool() == value) return;
            const QString before = prev.isBool() ? (prev.toBool() ? QStringLiteral("true") : QStringLiteral("false"))
                : QStringLiteral("<unset>");
            state.values.insert(key, value);
            changes.append(key + QLatin1Char(' ') + before + QStringLiteral("->")
                + (value ? QStringLiteral("true") : QStringLiteral("false")));
        };
        if (hasThinWalled) {
            if (document.thinWalled() != thinWalled) {
                changes.append(QStringLiteral("geometry_thin_walled ")
                    + (document.thinWalled() ? QStringLiteral("true") : QStringLiteral("false"))
                    + QStringLiteral("->") + (thinWalled ? QStringLiteral("true") : QStringLiteral("false")));
                document.setThinWalled(thinWalled);
            }
            state.values.remove(QStringLiteral("geometry_thin_walled"));
            if (thinWalled) {
                for (const char* legacyKey : {"subsurface_mode", "transmission_weight", "transmission_color"}) {
                    const QString k = QLatin1String(legacyKey);
                    if (state.values.contains(k)) {
                        state.values.remove(k);
                        changes.append(QStringLiteral("removed ") + k);
                    }
                }
            }
        }
        if (hasWeight) setNumber(QStringLiteral("subsurface_weight"), weight);
        if (hasMode) {
            const QJsonValue prev = state.values.value(QStringLiteral("subsurface_mode"));
            if (!prev.isString() || prev.toString() != mode) {
                const QString before = prev.isString() ? prev.toString() : QStringLiteral("<unset>");
                state.values.insert(QStringLiteral("subsurface_mode"), mode);
                changes.append(QStringLiteral("subsurface_mode ") + before + QStringLiteral("->") + mode);
            }
        }
        if (hasTransmission) setNumber(QStringLiteral("transmission_weight"), transmission);
        if (hasUseBaseColor) {
            setBool(QStringLiteral("subsurface_use_base_color"), useBaseColor);
            if (useBaseColor) setBool(QStringLiteral("subsurface_color_override"), true);
        }
        if (hasSaturation) setNumber(QStringLiteral("subsurface_base_color_saturation"), saturation);
        if (hasBrightness) setNumber(QStringLiteral("subsurface_base_color_brightness"), brightness);
        if (changes.isEmpty()) continue;
        document.setTextureSlot(setName, slot, state);
        if (!dryRun && !document.save(file, &error)) {
            findings.append({file, true, QStringLiteral("save failed: ") + error});
            continue;
        }
        findings.append({file, false, (dryRun ? QStringLiteral("would set ") : QString())
            + QStringLiteral("subsurface UV0: ") + changes.join(QStringLiteral(", "))});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("set-subsurface"));
}

int runExportDefinitions(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--out")});
    QString target = options.value(QStringLiteral("--out"));
    if (target.isEmpty() && !options.paths.isEmpty()) target = options.paths.first();
    if (target.isEmpty()) {
        out() << "usage: pbrm export-definitions <file.json>\n" << Qt::flush;
        return 2;
    }
    QString error;
    if (!Pbr::saveSurfaceStateDefinitions(target, Pbr::surfaceStatePresets(), &error)) {
        out() << "error: " << error << '\n' << Qt::flush;
        return 1;
    }
    out() << "wrote built-in surface state definitions to " << target << '\n' << Qt::flush;
    return 0;
}

int runExportJson(const QStringList& args)
{
    const Options options = parseOptions(args, {});
    const QStringList files = collectMaterialFiles(options.paths);
    if (files.isEmpty()) { out() << "no .pbrm files found\n" << Qt::flush; return 1; }
    QVector<Finding> findings;
    for (const QString& file : files) {
        Pbr::MaterialDocument document;
        QString error;
        if (!document.load(file, &error)) {
            findings.append({file, true, error});
            continue;
        }
        const QString target = file + QStringLiteral(".json");
        QFile outFile(target);
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            findings.append({file, true, QStringLiteral("cannot write ") + target});
            continue;
        }
        outFile.write(QJsonDocument(document.toJson()).toJson(QJsonDocument::Indented));
        findings.append({file, false, QStringLiteral("exported ") + target});
    }
    return reportFindings(findings, files.size(), options.has(QStringLiteral("--json")), QStringLiteral("export-json"));
}

int runPack(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--material"), QStringLiteral("--set"), QStringLiteral("--slot"),
        QStringLiteral("--out"), QStringLiteral("--format"), QStringLiteral("--toksvig"), QStringLiteral("--texture-root")});
    const QString materialFile = options.value(QStringLiteral("--material"), options.paths.value(0));
    const QString setName = options.value(QStringLiteral("--set"), QStringLiteral("UV0"));
    const QString slotKey = options.value(QStringLiteral("--slot"));
    const QString target = options.value(QStringLiteral("--out"));
    if (materialFile.isEmpty() || slotKey.isEmpty() || target.isEmpty()) {
        out() << "usage: pbrm pack --material <file.pbrm> --slot <slotKey> --out <file.dds> [--set UV0]"
                 " [--format bc1|bc4|bc5|bc7|bc7-srgb|rgba8] [--no-mips] [--toksvig <normal texture>] [--texture-root <dir>]\n" << Qt::flush;
        return 2;
    }
    Pbr::MaterialDocument document;
    QString error;
    if (!document.load(materialFile, &error)) {
        out() << "error: " << error << '\n' << Qt::flush;
        return 1;
    }
    const QString textureRoot = effectiveTextureRoot(options);
    const Pbr::TextureSlotState state = document.textureSlot(setName, slotKey);
    const QImage composite = TextureCache::packedImage(state, textureRoot);
    if (composite.isNull()) {
        out() << "error: the slot's composite image is empty (missing texture or unknown slot)\n" << Qt::flush;
        return 1;
    }
    const QString formatName = options.value(QStringLiteral("--format"), QStringLiteral("bc7")).toLower();
    TextureWriter::DdsFormat format = TextureWriter::DdsFormat::Bc7;
    if (formatName == QLatin1String("bc1")) format = TextureWriter::DdsFormat::Bc1;
    else if (formatName == QLatin1String("bc4")) format = TextureWriter::DdsFormat::Bc4;
    else if (formatName == QLatin1String("bc5")) format = TextureWriter::DdsFormat::Bc5;
    else if (formatName == QLatin1String("bc7-srgb")) format = TextureWriter::DdsFormat::Bc7Srgb;
    else if (formatName == QLatin1String("rgba8")) format = TextureWriter::DdsFormat::Rgba8;
    else if (formatName != QLatin1String("bc7")) {
        out() << "error: unknown format '" << formatName << "'\n" << Qt::flush;
        return 2;
    }
    QImage toksvigNormal;
    if (options.flags.contains(QStringLiteral("--toksvig"))) {
        QString toksvigError;
        toksvigNormal = TextureImage::load(options.value(QStringLiteral("--toksvig")), textureRoot, &toksvigError);
        if (toksvigNormal.isNull()) {
            out() << "error: Toksvig normal could not be loaded: " << toksvigError << '\n' << Qt::flush;
            return 1;
        }
    }
    if (!TextureWriter::saveDds(composite, target, format, !options.has(QStringLiteral("--no-mips")), &error, toksvigNormal)) {
        out() << "error: " << error << '\n' << Qt::flush;
        return 1;
    }
    out() << "packed " << setName << '/' << slotKey << " -> " << target << '\n' << Qt::flush;
    return 0;
}

int runBakeAo(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--mesh"), QStringLiteral("--out"),
        QStringLiteral("--size"), QStringLiteral("--directions"), QStringLiteral("--strength"),
        QStringLiteral("--shape"), QStringLiteral("--material"), QStringLiteral("--texture-root")});
    const QString meshPath = options.value(QStringLiteral("--mesh"));
    const QString outPath = options.value(QStringLiteral("--out"));
    const bool listOnly = options.has(QStringLiteral("--list"));
    if (meshPath.isEmpty() || (outPath.isEmpty() && !listOnly)) {
        out() << "usage: pbrm bake-ao --mesh <nif or fbx> --out <image> [--size <px>]\n"
                 "                    [--directions <n>] [--strength <exp>]\n"
                 "                    [--shape <name|index,...>] [--material <path substring>]\n"
                 "                    [--texture-root <data dir>] [--no-alpha]\n"
                 "       pbrm bake-ao --mesh <nif> --list   # shapes, materials, alpha test\n"
                 "  --shape/--material pick the shapes that RECEIVE AO (all shapes still cast);\n"
                 "  alpha-tested shapes cast only where their diffuse alpha passes the material's\n"
                 "  threshold (material from --texture-root, else the NIF's NiAlphaProperty).\n" << Qt::flush;
        return 2;
    }
    QString error;
    PreviewMesh mesh = meshPath.endsWith(QStringLiteral(".fbx"), Qt::CaseInsensitive)
        ? PreviewMeshes::loadStaticFbx(meshPath, &error)
        : PreviewMeshes::loadStaticNif(meshPath, &error);
    if (!mesh.isValid()) {
        out() << meshPath << ": error: " << (error.isEmpty() ? QStringLiteral("mesh invalid") : error) << "\n" << Qt::flush;
        return 1;
    }
    if (listOnly) {
        for (int index = 0; index < mesh.submeshes.size(); ++index) {
            const PreviewSubmesh& submesh = mesh.submeshes[index];
            out() << index << "\t" << submesh.name << "\t"
                  << (submesh.materialPath.isEmpty() ? QStringLiteral("-") : submesh.materialPath)
                  << "\talpha=" << (submesh.alphaTest ? QString::number(submesh.alphaThreshold) : QStringLiteral("off"))
                  << "\ttwoSided=" << (submesh.twoSided ? 1 : 0) << "\ttriangles=" << submesh.indexCount / 3 << "\n";
        }
        out() << mesh.submeshes.size() << " shape(s)\n" << Qt::flush;
        return 0;
    }
    GeometryAO::Options aoOptions;
    const QString shapes = options.value(QStringLiteral("--shape"));
    const QString material = options.value(QStringLiteral("--material"));
    if (!shapes.isEmpty() || !material.isEmpty()) {
        aoOptions.receivers = GeometryAO::selectSubmeshes(mesh, shapes, material);
        if (aoOptions.receivers.isEmpty()) {
            out() << meshPath << ": error: no shape matches --shape '" << shapes << "' / --material '" << material
                  << "' (see --list)\n" << Qt::flush;
            return 1;
        }
        QStringList chosen;
        for (int index : aoOptions.receivers)
            chosen << QStringLiteral("%1 (%2)").arg(index).arg(mesh.submeshes[index].name);
        out() << "receivers: " << chosen.join(QStringLiteral(", ")) << "\n";
    }
    QStringList notes;
    if (!options.has(QStringLiteral("--no-alpha")))
        GeometryAO::resolveSurfaces(mesh, effectiveTextureRoot(options), aoOptions, &notes);
    if (options.has(QStringLiteral("--size"))) aoOptions.mapSize = options.value(QStringLiteral("--size")).toInt();
    if (options.has(QStringLiteral("--directions"))) aoOptions.directions = options.value(QStringLiteral("--directions")).toInt();
    if (options.has(QStringLiteral("--strength"))) aoOptions.strength = options.value(QStringLiteral("--strength")).toFloat();
    const QImage baked = GeometryAO::bake(mesh, aoOptions, &notes);
    if (baked.isNull()) {
        out() << meshPath << ": error: bake produced no image\n" << Qt::flush;
        return 1;
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    if (!baked.save(outPath)) {
        out() << outPath << ": error: could not write the AO image\n" << Qt::flush;
        return 1;
    }
    for (const QString& note : notes) out() << note << "\n";
    out() << "wrote " << outPath << "\n" << Qt::flush;
    return 0;
}

int runMaterialInfo(const QStringList& args)
{
    const Options options = parseOptions(args, {});
    if (options.paths.isEmpty()) {
        out() << "usage: pbrm material-info <files.bgsm/.bgem...>\n" << Qt::flush;
        return 2;
    }
    int failures = 0;
    for (const QString& path : options.paths) {
        Bgsm::Material material;
        QString error;
        if (!Bgsm::readFile(path, &material, &error)) {
            out() << path << ": error: " << error << "\n";
            ++failures;
            continue;
        }
        const auto vec = [](const QVector3D& v) {
            return QStringLiteral("%1 %2 %3").arg(v.x(), 0, 'f', 3).arg(v.y(), 0, 'f', 3).arg(v.z(), 0, 'f', 3);
        };
        out() << path << ": " << (material.kind == Bgsm::Kind::Bgem ? "BGEM" : "BGSM")
              << " v" << material.version << (material.isFallout76() ? " (FO76)" : " (FO4)") << "\n";
        const QList<QPair<QString, QString>> textures = {
            {QStringLiteral("diffuse"), material.diffuseTexture}, {QStringLiteral("base"), material.baseTexture},
            {QStringLiteral("normal"), material.normalTexture}, {QStringLiteral("smoothSpec"), material.smoothSpecTexture},
            {QStringLiteral("greyscale"), material.greyscaleTexture}, {QStringLiteral("envmap"), material.envmapTexture},
            {QStringLiteral("envmapMask"), material.envmapMaskTexture}, {QStringLiteral("glow"), material.glowTexture},
            {QStringLiteral("innerLayer"), material.innerLayerTexture}, {QStringLiteral("displacement"), material.displacementTexture},
            {QStringLiteral("specular (_r)"), material.specularTexture}, {QStringLiteral("lighting (_l)"), material.lightingTexture},
            {QStringLiteral("wrinkles"), material.wrinklesTexture}, {QStringLiteral("flow"), material.flowTexture},
            {QStringLiteral("root"), material.rootMaterialPath}};
        for (const auto& pair : textures)
            if (!pair.second.trimmed().isEmpty()) out() << "  " << pair.first << ": " << pair.second << "\n";
        out() << "  tiling U/V " << material.tileU << "/" << material.tileV
              << " scale " << material.uScale << "," << material.vScale
              << " offset " << material.uOffset << "," << material.vOffset << "\n";
        out() << "  alpha " << material.alpha << " blend " << int(material.blendMode)
              << " test " << material.alphaTest << " ref " << material.alphaTestRef
              << " twoSided " << material.twoSided << " decal " << material.decal << "\n";
        out() << "  envMapping " << material.environmentMapping << " maskScale " << material.environmentMappingMaskScale
              << " smoothness " << material.smoothness << " specMult " << material.specularMult
              << " specColor " << vec(material.specularColor) << "\n";
        out() << "  grayscaleToPaletteColor " << material.grayscaleToPaletteColor
              << " grayscaleToPaletteScale " << material.grayscaleToPaletteScale << "\n";
        if (material.emitEnabled || material.glowmap)
            out() << "  emit " << material.emitEnabled << " glowmap " << material.glowmap
                  << " color " << vec(material.emittanceColor) << " mult " << material.emittanceMult << "\n";
        if (material.kind == Bgsm::Kind::Bgem)
            out() << "  baseColor " << vec(material.baseColor) << " scale " << material.baseColorScale
                  << " effectLighting " << material.effectLightingEnabled << " falloff " << material.falloffEnabled << "\n";
        if (material.pbr || material.customPorosity)
            out() << "  pbr " << material.pbr << " customPorosity " << material.customPorosity
                  << " porosity " << material.porosityValue << "\n";
        if (material.skinTint || material.facegen || material.hair || material.translucency || material.subsurfaceLighting)
            out() << "  skinTint " << material.skinTint << " facegen " << material.facegen << " hair " << material.hair
                  << " translucency " << material.translucency << " subsurface " << material.subsurfaceLighting << "\n";
    }
    out() << Qt::flush;
    return failures ? 1 : 0;
}

int runConvert(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--out"), QStringLiteral("--texture-root"),
        QStringLiteral("--recovery"), QStringLiteral("--gloss-curve"), QStringLiteral("--derivation-size"),
        QStringLiteral("--correction-mask"), QStringLiteral("--graph")});
    const QString outputRoot = options.value(QStringLiteral("--out"));
    const QString manifestName = QStringLiteral("/pbrm-conversion-manifest.json");
    if (outputRoot.isEmpty() || (options.paths.isEmpty() && !options.has(QStringLiteral("--clean")))) {
        out() << "usage: pbrm convert --out <mod folder> [--texture-root <dir>] [--dry-run] [--json]\n"
                 "                    [--force] [--height-in-blue] [--no-detail-ao] [--metal-diagnostic]\n"
                 "                    [--recovery <0-1>] [--gloss-curve <v>] [--derivation-size <px>]\n"
                 "                    [--correction-mask <image>]  # 0.5-neutral metallic correction\n"
                 "                    [--graph <file.pbrgraph>]    # convert through a node graph\n"
                 "                    [--uncompressed]  # lossless DDS: RGBA8 (sRGB colour) / R8, full mips\n"
                 "                    <materials, folders, or .ba2 archives...>\n"
                 "       pbrm convert --out <mod folder> --clean   # remove exactly the recorded output\n" << Qt::flush;
        return 2;
    }

    // --clean: roll back exactly what the manifest records — nothing else.
    if (options.has(QStringLiteral("--clean"))) {
        const QString cleanRoot = QDir::cleanPath(QDir::fromNativeSeparators(outputRoot));
        QFile manifestFile(cleanRoot + manifestName);
        if (!manifestFile.open(QIODevice::ReadOnly)) {
            out() << cleanRoot << ": error: no conversion manifest to clean against\n" << Qt::flush;
            return 1;
        }
        const QJsonObject manifest = QJsonDocument::fromJson(manifestFile.readAll()).object();
        manifestFile.close();
        int removed = 0, missing = 0;
        QSet<QString> pruneDirs;
        const auto removeOutput = [&](const QString& absolute) {
            const QString cleaned = QDir::cleanPath(absolute);
            if (!cleaned.startsWith(cleanRoot + QLatin1Char('/'), Qt::CaseInsensitive)) return; // never step outside
            if (QFile::exists(cleaned)) {
                QFile::remove(cleaned);
                ++removed;
            } else {
                ++missing;
            }
            pruneDirs.insert(QFileInfo(cleaned).absolutePath());
        };
        const QJsonArray entries = manifest.value(QStringLiteral("entries")).toArray();
        for (const QJsonValue& value : entries) {
            const QJsonObject entry = value.toObject();
            removeOutput(entry.value(QStringLiteral("pbrm")).toString());
            const QJsonArray textures = entry.value(QStringLiteral("textures")).toArray();
            for (const QJsonValue& texture : textures)
                removeOutput(cleanRoot + QStringLiteral("/Textures/") + texture.toString());
        }
        QFile::remove(cleanRoot + manifestName);
        // Prune now-empty directories upward (rmdir refuses non-empty ones).
        for (const QString& start : pruneDirs) {
            QDir dir(start);
            while (dir.absolutePath().startsWith(cleanRoot + QLatin1Char('/'), Qt::CaseInsensitive)
                && dir.rmdir(dir.absolutePath())) {
                if (!dir.cdUp()) break;
            }
        }
        out() << removed << " file(s) removed, " << missing << " already gone; manifest cleared\n" << Qt::flush;
        return 0;
    }
    Converter::JobOptions job;
    job.outputRoot = QDir::fromNativeSeparators(outputRoot);
    job.textureRoot = effectiveTextureRoot(options);
    job.dryRun = options.has(QStringLiteral("--dry-run"));
    job.detailAo = !options.has(QStringLiteral("--no-detail-ao"));
    job.heightInBlue = options.has(QStringLiteral("--height-in-blue"));
    job.writeMetallicDiagnostic = options.has(QStringLiteral("--metal-diagnostic"));
    job.uncompressed = options.has(QStringLiteral("--uncompressed"));
    if (options.has(QStringLiteral("--recovery")))
        job.math.recoveryStrength = options.value(QStringLiteral("--recovery")).toFloat();
    if (options.has(QStringLiteral("--gloss-curve")))
        job.math.glossCurve = options.value(QStringLiteral("--gloss-curve")).toFloat();
    if (options.has(QStringLiteral("--derivation-size")))
        job.derive.derivationSize = options.value(QStringLiteral("--derivation-size")).toInt();
    job.correctionMaskPath = options.value(QStringLiteral("--correction-mask"));

    // --graph: the node graph produces the images; the orchestrator still owns
    // portable paths, dedup, the sibling document, and the manifest.
    NodeGraph::Graph conversionGraph;
    const QString graphPath = options.value(QStringLiteral("--graph"));
    if (!graphPath.isEmpty()) {
        QString graphError;
        conversionGraph = ConverterNodes::loadGraphFile(graphPath, &graphError);
        QStringList graphErrors;
        if (conversionGraph.nodes.isEmpty())
            graphErrors.append(graphError.isEmpty() ? QStringLiteral("the graph is empty") : graphError);
        else
            conversionGraph.validate(ConverterNodes::sharedRegistry(), &graphErrors);
        if (!graphErrors.isEmpty()) {
            for (const QString& error : graphErrors) out() << "error: " << graphPath << ": " << error << "\n";
            out() << Qt::flush;
            return 2;
        }
    }

    struct MaterialSource {
        QString path;      // loose file, or the BA2 archive
        QString entry;     // empty = loose; else the material's path inside the archive
        QString display() const { return entry.isEmpty() ? path : path + QStringLiteral(" :: ") + entry; }
    };
    QVector<MaterialSource> materials;
    for (const QString& target : options.paths) {
        const QFileInfo info(target);
        if (info.isDir()) {
            QDirIterator it(info.absoluteFilePath(), {QStringLiteral("*.bgsm"), QStringLiteral("*.bgem")},
                QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) materials.append({it.next(), {}});
        } else if (info.isFile() && target.endsWith(QStringLiteral(".ba2"), Qt::CaseInsensitive)) {
            // Archive-direct: convert every material the BA2 carries.
            QString archiveError;
            QStringList entries = TextureArchive::entryPaths(info.absoluteFilePath(), QStringLiteral(".bgsm"), &archiveError);
            entries += TextureArchive::entryPaths(info.absoluteFilePath(), QStringLiteral(".bgem"), nullptr);
            if (!archiveError.isEmpty()) {
                out() << target << ": error: " << archiveError << "\n";
                continue;
            }
            entries.sort(Qt::CaseInsensitive);
            for (const QString& entry : entries) materials.append({info.absoluteFilePath(), entry});
        } else if (info.isFile()) {
            materials.append({info.absoluteFilePath(), {}});
        } else {
            out() << target << ": error: path does not exist\n";
        }
    }
    if (materials.isEmpty()) {
        out() << "no .bgsm/.bgem materials found\n" << Qt::flush;
        return 1;
    }

    // Incremental re-runs: an entry is up-to-date when the source is
    // unchanged, the same options produced it, and its sibling still exists.
    const QString jobSignature = QStringLiteral("v1|%1|%2|%3|%4|%5|%6|%7|%8|%9")
        .arg(job.math.recoveryStrength).arg(job.math.glossCurve).arg(job.derive.derivationSize)
        .arg(job.heightInBlue).arg(job.detailAo).arg(job.writeMetallicDiagnostic).arg(job.textureRoot.toLower())
        .arg(job.correctionMaskPath.isEmpty() ? QString()
            : job.correctionMaskPath.toLower() + QString::number(QFileInfo(job.correctionMaskPath).lastModified().toSecsSinceEpoch()))
        .arg(job.uncompressed ? QStringLiteral("u") : QString());
    QHash<QString, QJsonObject> previousEntries;
    {
        QFile manifestFile(job.outputRoot + manifestName);
        if (manifestFile.open(QIODevice::ReadOnly)) {
            const QJsonArray entries = QJsonDocument::fromJson(manifestFile.readAll()).object()
                .value(QStringLiteral("entries")).toArray();
            for (const QJsonValue& value : entries) {
                const QJsonObject entry = value.toObject();
                previousEntries.insert(QDir::cleanPath(entry.value(QStringLiteral("material")).toString()).toLower(), entry);
            }
        }
    }
    const bool force = options.has(QStringLiteral("--force"));

    Converter::TextureCache textureCache;
    QVector<Finding> findings;
    QJsonArray manifestEntries;
    int converted = 0, flagged = 0, failed = 0, upToDate = 0;
    for (const MaterialSource& source : materials) {
        const QString material = source.display();
        // Archive entries inherit the archive's timestamp for skip checks.
        const QString sourceModified = QFileInfo(source.path).lastModified().toString(Qt::ISODateWithMs);
        const QJsonObject previous = previousEntries.value(QDir::cleanPath(material).toLower());
        if (!force && !job.dryRun && previous.value(QStringLiteral("converted")).toBool(false)
            && previous.value(QStringLiteral("sourceModified")).toString() == sourceModified
            && previous.value(QStringLiteral("optionsSignature")).toString() == jobSignature
            && QFileInfo::exists(previous.value(QStringLiteral("pbrm")).toString())) {
            ++upToDate;
            manifestEntries.append(previous);
            continue;
        }
        Converter::JobResult jobResult;
        Converter::JobOptions materialJob = job;
        if (!conversionGraph.nodes.isEmpty() && source.entry.isEmpty()) {
            QStringList graphErrors;
            materialJob.supplied = ConverterNodes::runGraph(conversionGraph, source.path,
                job.textureRoot, job.geometryNifPath, job.correctionMaskPath, &graphErrors);
            if (!materialJob.supplied.active) {
                jobResult.materialPath = material;
                jobResult.errors.append(graphErrors.isEmpty()
                    ? QStringLiteral("the graph produced no output") : graphErrors.join(QStringLiteral("; ")));
                // Fall through to reporting: nothing is written for this one.
            }
        }
        if (!jobResult.errors.isEmpty()) {
            // graph failure above
        } else if (source.entry.isEmpty()) {
            jobResult = Converter::convertMaterial(source.path, materialJob, &textureCache);
        } else {
            QString extractError;
            const QByteArray data = TextureArchive::extract(source.path, source.entry, &extractError);
            if (data.isEmpty()) {
                jobResult.materialPath = material;
                jobResult.errors.append(extractError.isEmpty()
                    ? QStringLiteral("could not extract the material from the archive") : extractError);
            } else {
                jobResult = Converter::convertMaterialData(source.path, source.entry, data, materialJob, &textureCache);
            }
        }
        for (const QString& note : jobResult.notes) findings.append({material, false, note});
        for (const QString& jobError : jobResult.errors) findings.append({material, true, jobError});
        if (jobResult.converted) {
            ++converted;
            findings.append({material, false, (job.dryRun ? QStringLiteral("would convert -> ") : QStringLiteral("converted -> "))
                + jobResult.pbrmPath
                + QStringLiteral(" (metal %1%)").arg(int(std::lround(jobResult.metalCoverage * 100.0f)))});
        } else {
            ++failed;
        }
        if (jobResult.flagged) ++flagged;
        manifestEntries.append(QJsonObject{
            {QStringLiteral("material"), material},
            {QStringLiteral("pbrm"), jobResult.pbrmPath},
            {QStringLiteral("converted"), jobResult.converted},
            {QStringLiteral("flagged"), jobResult.flagged},
            {QStringLiteral("metalCoverage"), double(jobResult.metalCoverage)},
            {QStringLiteral("sourceModified"), sourceModified},
            {QStringLiteral("optionsSignature"), jobSignature},
            {QStringLiteral("textures"), QJsonArray::fromStringList(jobResult.writtenTextures)},
            {QStringLiteral("notes"), QJsonArray::fromStringList(jobResult.notes)},
            {QStringLiteral("errors"), QJsonArray::fromStringList(jobResult.errors)}});
    }
    if (!job.dryRun) {
        QDir().mkpath(job.outputRoot);
        QFile manifest(job.outputRoot + manifestName);
        if (manifest.open(QIODevice::WriteOnly | QIODevice::Truncate))
            manifest.write(QJsonDocument(QJsonObject{
                {QStringLiteral("schema"), QStringLiteral("FO4.PBRM.ConversionManifest")},
                {QStringLiteral("schemaVersion"), 1},
                {QStringLiteral("entries"), manifestEntries}}).toJson(QJsonDocument::Indented));
    }
    if (!options.has(QStringLiteral("--json"))) {
        out() << converted << (job.dryRun ? " material(s) would convert, " : " material(s) converted, ")
              << flagged << " flagged for review, " << failed << " failed";
        if (upToDate) out() << ", " << upToDate << " up-to-date (skipped)";
        out() << "\n";
    }
    const int findingsCode = reportFindings(findings, materials.size(), options.has(QStringLiteral("--json")), QStringLiteral("convert"));
    return failed > 0 ? 1 : findingsCode;
}

int runInspect(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--texture-root")});
    if (options.paths.isEmpty()) {
        out() << "usage: pbrm inspect [--texture-root <dir>] <textures...>\n" << Qt::flush;
        return 2;
    }
    const QString textureRoot = effectiveTextureRoot(options);
    int failures = 0;
    for (const QString& path : options.paths) {
        const TextureImage::Diagnostics info = TextureImage::inspect(path, textureRoot);
        if (!info.valid) {
            out() << path << ": error: " << info.error << '\n';
            ++failures;
            continue;
        }
        out() << path << ": " << info.width << 'x' << info.height << " " << info.format
              << " " << info.colorSpace << " channels " << info.channels.join(QString())
              << " mips " << info.mipLevels << '\n';
        QString loadError;
        const QImage image = TextureImage::load(path, textureRoot, &loadError).convertToFormat(QImage::Format_RGBA8888);
        if (image.isNull()) {
            out() << "  (decode failed: " << loadError << ")\n";
            continue;
        }
        // Per-channel statistics answer packing questions with data.
        double sum[4] = {}, minimum[4] = {255, 255, 255, 255}, maximum[4] = {};
        double variance[4] = {};
        const double texels = double(image.width()) * image.height();
        for (int y = 0; y < image.height(); ++y) {
            const uchar* line = image.constScanLine(y);
            for (int x = 0; x < image.width(); ++x)
                for (int channel = 0; channel < 4; ++channel) {
                    const double value = line[x * 4 + channel];
                    sum[channel] += value;
                    minimum[channel] = qMin(minimum[channel], value);
                    maximum[channel] = qMax(maximum[channel], value);
                }
        }
        for (int y = 0; y < image.height(); ++y) {
            const uchar* line = image.constScanLine(y);
            for (int x = 0; x < image.width(); ++x)
                for (int channel = 0; channel < 4; ++channel) {
                    const double delta = line[x * 4 + channel] - sum[channel] / texels;
                    variance[channel] += delta * delta;
                }
        }
        const char* channelNames[4] = {"R", "G", "B", "A"};
        for (int channel = 0; channel < 4; ++channel)
            out() << "  " << channelNames[channel]
                  << " mean " << QString::number(sum[channel] / texels / 255.0, 'f', 3)
                  << " min " << QString::number(minimum[channel] / 255.0, 'f', 3)
                  << " max " << QString::number(maximum[channel] / 255.0, 'f', 3)
                  << " stddev " << QString::number(std::sqrt(variance[channel] / texels) / 255.0, 'f', 3) << '\n';
    }
    out() << Qt::flush;
    return failures > 0 ? 1 : 0;
}

int runExportGraph(const QStringList& args)
{
    const Options options = parseOptions(args, {QStringLiteral("--out"), QStringLiteral("--profile")});
    const QString outputPath = options.value(QStringLiteral("--out"));
    const QString profile = options.value(QStringLiteral("--profile")).toLower();
    if (outputPath.isEmpty() || (profile != QStringLiteral("fo4") && profile != QStringLiteral("fo76"))) {
        out() << "usage: pbrm export-graph --profile <fo4|fo76> --out <file.pbrgraph>\n"
                 "       writes the stock conversion graph, ready to edit or run with convert --graph\n" << Qt::flush;
        return 2;
    }
    const NodeGraph::Graph graph = profile == QStringLiteral("fo76")
        ? ConverterNodes::defaultFo76Graph() : ConverterNodes::defaultFo4Graph();
    QString error;
    if (!ConverterNodes::saveGraphFile(graph, outputPath, &error)) {
        out() << "error: " << error << "\n" << Qt::flush;
        return 1;
    }
    out() << "wrote " << QDir::toNativeSeparators(outputPath) << " (" << graph.nodes.size() << " nodes, "
          << graph.connections.size() << " links)\n" << Qt::flush;
    return 0;
}

int runCompile(const QStringList& args)
{
    bool dryRun = false;
    QString textureRoot;
    QString outPbrm;
    QString outTexDir;
    QString relPrefix;
    QString inputPath;
    for (int i = 0; i < args.size(); ++i) {
        const QString& a = args.at(i);
        if (a == QLatin1String("--dry-run")) dryRun = true;
        else if (a == QLatin1String("--texture-root") && i + 1 < args.size()) textureRoot = args.at(++i);
        else if (a == QLatin1String("--out-pbrm") && i + 1 < args.size()) outPbrm = args.at(++i);
        else if (a == QLatin1String("--out-textures") && i + 1 < args.size()) outTexDir = args.at(++i);
        else if (a == QLatin1String("--prefix") && i + 1 < args.size()) relPrefix = args.at(++i);
        else if (!a.startsWith(QLatin1Char('-')) && inputPath.isEmpty()) inputPath = a;
    }
    if (inputPath.isEmpty()) {
        out() << "usage: pbrm compile [--dry-run] [--texture-root <dir>] [--out-pbrm <path>] [--out-textures <dir>] [--prefix <rel>] <material.pbrmsrc|material.pbrm>\n" << Qt::flush;
        return 2;
    }
    Pbr::MaterialDocument doc;
    TexturePacker::SourceCompileTarget target;
    QString err;
    const bool isSrc = inputPath.endsWith(QStringLiteral(".pbrmsrc"), Qt::CaseInsensitive);
    if (isSrc) {
        if (!TexturePacker::loadSourceFile(inputPath, &doc, &target, &err)) {
            out() << "error: " << err << "\n" << Qt::flush;
            return 1;
        }
    } else if (!doc.load(inputPath, &err)) {
        out() << "error: " << err << "\n" << Qt::flush;
        return 1;
    }
    if (textureRoot.isEmpty())
        textureRoot = QSettings().value(QStringLiteral("Paths/textureRoot")).toString();

    const QFileInfo fi(inputPath);
    TexturePacker::PackOptions opts;
    opts.baseName = target.baseName.isEmpty() ? fi.completeBaseName() : target.baseName;
    opts.outputTextureDir = !outTexDir.isEmpty() ? outTexDir
        : (!target.outputTextureDir.isEmpty() ? target.outputTextureDir : fi.absolutePath());
    opts.relativeTexturePrefix = !relPrefix.isEmpty() ? relPrefix : target.relativeTexturePrefix;
    opts.opaqueBaseColor = doc.setting(QStringLiteral("Transparency/Composition"), QStringLiteral("mode"), QStringLiteral("Opaque")).toString() == QLatin1String("Opaque");
    opts.packIntoOpaqueBaseColorAlpha = target.packIntoOpaqueBaseColorAlpha;
    opts.packIntoNormalBA = target.packIntoNormalBA;
    opts.normalPackMode = target.normalPackMode;
    opts.allowCrossSlotPacking = target.allowCrossSlotPacking;
    opts.foldConstantChannels = target.foldConstantChannels;
    opts.toksvigRoughnessMips = target.toksvigRoughnessMips;
    opts.previousOutputHashes = target.lastOutputHashes;

    qint64 beforeBytes = 0;
    const auto inputs = TexturePacker::extractInputsFromDocument(doc, textureRoot, &beforeBytes);
    const QString destPbrm = !outPbrm.isEmpty() ? outPbrm
        : (!target.outputPbrmPath.isEmpty() ? target.outputPbrmPath : fi.dir().filePath(opts.baseName + QStringLiteral("_v7.pbrm")));
    TexturePacker::PackPlan plan = TexturePacker::planPack(inputs, opts);
    const int deduped = TexturePacker::deduplicateAgainstModFolder(plan, destPbrm, opts.outputTextureDir);
    Q_UNUSED(deduped);

    for (const auto& o : plan.outputs) {
        QStringList ch;
        for (const auto& a : o.assignments)
            ch.append(QStringLiteral("%1=%2").arg(a.dstSwizzle.toUpper(), a.paramName));
        out() << (o.upToDate ? "skip   " : "encode ") << o.fileName << "  [" << TexturePacker::formatLabel(o.format)
              << " " << o.width << "x" << o.height << "]  " << ch.join(QStringLiteral(", ")) << "\n";
    }
    out() << "summary: " << inputs.size() << " input(s) -> " << plan.outputs.size() << " DDS, "
          << plan.foldedConstants.size() << " folded constant(s), "
          << QString::number(double(beforeBytes) / (1024.0 * 1024.0), 'f', 2) << " MiB -> "
          << QString::number(double(plan.afterBytes) / (1024.0 * 1024.0), 'f', 2) << " MiB\n" << Qt::flush;
    if (dryRun)
        return 0;

    QStringList removed;
    int skipped = 0;
    if (!TexturePacker::executePack(plan, inputs, opts, target.lastCompiledFiles, &removed, &skipped, &err)) {
        out() << "error: " << err << "\n" << Qt::flush;
        return 1;
    }
    if (!TexturePacker::saveCompiledV7(destPbrm, doc, plan, &err)) {
        out() << "error: " << err << "\n" << Qt::flush;
        return 1;
    }
    if (isSrc) {
        target.outputPbrmPath = destPbrm;
        target.outputTextureDir = opts.outputTextureDir;
        target.relativeTexturePrefix = opts.relativeTexturePrefix;
        target.lastCompiledFiles.clear();
        target.lastOutputHashes.clear();
        for (const auto& o : plan.outputs) {
            target.lastCompiledFiles.append(o.fileName);
            target.lastOutputHashes.insert(o.fileName, o.contentHash);
        }
        TexturePacker::saveSourceFile(inputPath, doc, target);
    }
    out() << "wrote " << QDir::toNativeSeparators(destPbrm) << " (" << skipped << " skipped, " << removed.size() << " stale removed)\n" << Qt::flush;
    return 0;
}

int runDecompile(const QStringList& args)
{
    QString textureRoot;
    QStringList pos;
    for (int i = 0; i < args.size(); ++i) {
        if (args.at(i) == QLatin1String("--texture-root") && i + 1 < args.size())
            textureRoot = args.at(++i);
        else if (!args.at(i).startsWith(QLatin1Char('-')))
            pos.append(args.at(i));
    }
    if (pos.size() < 2) {
        out() << "usage: pbrm decompile [--texture-root <dir>] <material.pbrm> <outDir>\n" << Qt::flush;
        return 2;
    }
    if (textureRoot.isEmpty())
        textureRoot = QSettings().value(QStringLiteral("Paths/textureRoot")).toString();
    Pbr::MaterialDocument doc;
    QString err;
    if (!doc.load(pos.at(0), &err)) {
        out() << "error: " << err << "\n" << Qt::flush;
        return 1;
    }
    QString srcPath;
    int extracted = 0;
    const QString baseName = QFileInfo(pos.at(0)).completeBaseName();
    if (!TexturePacker::decompileToSource(doc, textureRoot, pos.at(1), baseName, &srcPath, &extracted, &err)) {
        out() << "error: " << err << "\n" << Qt::flush;
        return 1;
    }
    out() << "decompiled " << extracted << " channel(s) -> " << QDir::toNativeSeparators(srcPath) << "\n" << Qt::flush;
    return 0;
}

int runDecompileMod(const QStringList& args)
{
    if (args.size() < 2) {
        out() << "usage: pbrm decompile-mod <mo2ModDir> <sourceDestDir>\n" << Qt::flush;
        return 2;
    }
    const QDir modDir(args.at(0));
    const QDir destDir(args.at(1));
    const QString texRoot = modDir.filePath(QStringLiteral("Textures"));
    const QString matRoot = modDir.filePath(QStringLiteral("Materials"));
    if (!modDir.exists() || !QDir(matRoot).exists()) {
        out() << "error: mod folder or Materials subfolder not found: " << args.at(0) << "\n" << Qt::flush;
        return 1;
    }

    QStringList pbrmFiles;
    QDirIterator it(matRoot, {QStringLiteral("*.pbrm")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) pbrmFiles.append(it.next());
    pbrmFiles.sort(Qt::CaseInsensitive);

    struct ExtractJob {
        QString srcDds;
        QString dstPng;
        QString swiz;
        int channels = 1;
    };
    QHash<QString, ExtractJob> uniqueJobs;

    struct MatRecord {
        QString pbrmPath;
        QString srcPath;
        Pbr::MaterialDocument doc;
        TexturePacker::SourceCompileTarget target;
    };
    QVector<MatRecord> records;
    records.reserve(pbrmFiles.size());

    auto cleanStem = [](const QString& ddsFileName) {
        QString s = QFileInfo(ddsFileName).completeBaseName();
        static const QRegularExpression kSuffix(QStringLiteral("_(BC|N|RMAOS|RMAO|E|SSS|COAT|FX|D|S|M|G|AO|H|TM|SM)$"),
                                                QRegularExpression::CaseInsensitiveOption);
        s.remove(kSuffix);
        return s.isEmpty() ? QFileInfo(ddsFileName).completeBaseName() : s;
    };

    const QDir texRootDir(texRoot);
    const QDir matRootDir(matRoot);
    int loadErrors = 0;

    for (const QString& pbrmPath : pbrmFiles) {
        Pbr::MaterialDocument doc;
        QString err;
        if (!doc.load(pbrmPath, &err)) {
            out() << "warning: failed to load " << pbrmPath << ": " << err << "\n";
            ++loadErrors;
            continue;
        }
        const auto inputs = TexturePacker::extractInputsFromDocument(doc, texRoot);
        Pbr::MaterialDocument unpackedDoc = doc;
        QString firstRelTexDir;

        for (const auto& in : inputs) {
            if (in.sourcePath.isEmpty()) continue;
            QString relToTex = texRootDir.relativeFilePath(in.sourcePath);
            if (relToTex.startsWith(QStringLiteral("..")))
                relToTex = QFileInfo(in.sourcePath).fileName();
            const QFileInfo relFi(relToTex);
            const QString subDir = (relFi.path() == QLatin1String(".")) ? QString() : relFi.path();
            if (firstRelTexDir.isEmpty() && !subDir.isEmpty())
                firstRelTexDir = subDir;

            const QString pngName = QStringLiteral("%1_%2.png").arg(cleanStem(relFi.fileName()), in.paramName);
            const QString dstRel = subDir.isEmpty() ? pngName : (subDir + QLatin1Char('/') + pngName);
            const QString dstPng = destDir.filePath(QStringLiteral("Textures/") + dstRel);

            const QString jobKey = dstPng.toLower();
            if (!uniqueJobs.contains(jobKey))
                uniqueJobs.insert(jobKey, ExtractJob{in.sourcePath, dstPng, in.sourceSwizzle, in.channels});

            auto wireInput = [&](const QString& slotKey, const QString& swapKey, const QString& overrideKey) {
                Pbr::TextureSlotState st = unpackedDoc.textureSlot(QStringLiteral("UV0"), slotKey);
                st.enabled = true;
                if (!overrideKey.isEmpty())
                    st.values.insert(overrideKey, false);
                if (swapKey.isEmpty()) {
                    st.path = dstPng;
                } else {
                    st.path.clear();
                    st.values.insert(swapKey, QJsonObject{{QStringLiteral("path"), dstPng}, {QStringLiteral("channel"), QStringLiteral("R")}});
                }
                unpackedDoc.setTextureSlot(QStringLiteral("UV0"), slotKey, st);
            };

            if (in.paramName == QLatin1String("base_color")) wireInput(QStringLiteral("primaryBaseColor"), {}, QStringLiteral("base_color_override"));
            else if (in.paramName == QLatin1String("geometry_opacity")) wireInput(QStringLiteral("primaryBaseColor"), QStringLiteral("swapA"), QStringLiteral("geometry_opacity_override"));
            else if (in.paramName == QLatin1String("geometry_normal")) wireInput(QStringLiteral("primaryNormal"), {}, QStringLiteral("geometry_normal_override"));
            else if (in.paramName == QLatin1String("geometry_height")) wireInput(QStringLiteral("primaryNormal"), QStringLiteral("swapB"), QStringLiteral("geometry_height_override"));
            else if (in.paramName == QLatin1String("curvature")) wireInput(QStringLiteral("primaryNormal"), QStringLiteral("swapA"), {});
            else if (in.paramName == QLatin1String("specular_roughness")) wireInput(QStringLiteral("primaryRmaos"), QStringLiteral("swapR"), QStringLiteral("specular_roughness_override"));
            else if (in.paramName == QLatin1String("base_metalness")) wireInput(QStringLiteral("primaryRmaos"), QStringLiteral("swapG"), QStringLiteral("base_metalness_override"));
            else if (in.paramName == QLatin1String("ambient_occlusion")) wireInput(QStringLiteral("primaryRmaos"), QStringLiteral("swapB"), QStringLiteral("ambient_occlusion_override"));
            else if (in.paramName == QLatin1String("specular_weight")) wireInput(QStringLiteral("primaryRmaos"), QStringLiteral("swapA"), QStringLiteral("specular_weight_override"));
            else if (in.paramName == QLatin1String("porosity")) wireInput(QStringLiteral("primaryRmaos"), QStringLiteral("swapA"), QStringLiteral("porosity_override"));
            else if (in.paramName == QLatin1String("emission_color")) wireInput(QStringLiteral("primaryEmissive"), {}, QStringLiteral("emission_color_override"));
            else if (in.paramName == QLatin1String("emission_mask")) wireInput(QStringLiteral("primaryEmissive"), QStringLiteral("swapA"), QStringLiteral("emission_mask_override"));
            else if (in.paramName == QLatin1String("fuzz_weight")) wireInput(QStringLiteral("primarySurfaceEffects"), QStringLiteral("swapR"), QStringLiteral("fuzz_weight_override"));
            else if (in.paramName == QLatin1String("glints_weight")) wireInput(QStringLiteral("primarySurfaceEffects"), QStringLiteral("swapG"), QStringLiteral("glints_weight_override"));
            else if (in.paramName == QLatin1String("thin_film_thickness")) wireInput(QStringLiteral("primarySurfaceEffects"), QStringLiteral("swapB"), QStringLiteral("thin_film_thickness_override"));
            else if (in.paramName == QLatin1String("thin_film_weight")) wireInput(QStringLiteral("primarySurfaceEffects"), QStringLiteral("swapA"), QStringLiteral("thin_film_weight_override"));
            else if (in.paramName == QLatin1String("geometry_coat_normal")) wireInput(QStringLiteral("primaryCoat"), {}, QStringLiteral("geometry_coat_normal_override"));
            else if (in.paramName == QLatin1String("coat_roughness")) wireInput(QStringLiteral("primaryCoat"), QStringLiteral("swapB"), QStringLiteral("coat_roughness_override"));
            else if (in.paramName == QLatin1String("coat_weight")) wireInput(QStringLiteral("primaryCoat"), QStringLiteral("swapA"), QStringLiteral("coat_weight_override"));
            else if (in.paramName == QLatin1String("subsurface_color")) wireInput(QStringLiteral("primarySubsurface"), {}, QStringLiteral("subsurface_color_override"));
            else if (in.paramName == QLatin1String("subsurface_weight")) wireInput(QStringLiteral("primarySubsurface"), QStringLiteral("swapA"), QStringLiteral("subsurface_weight_override"));
            else if (in.paramName == QLatin1String("subsurface_radius")) wireInput(QStringLiteral("primarySubsurfaceParams"), QStringLiteral("swapR"), QStringLiteral("subsurface_radius_override"));
            else if (in.paramName == QLatin1String("subsurface_thickness")) wireInput(QStringLiteral("primarySubsurfaceParams"), QStringLiteral("swapG"), QStringLiteral("subsurface_thickness_override"));
            else if (in.paramName == QLatin1String("subsurface_scatter_anisotropy")) wireInput(QStringLiteral("primarySubsurfaceParams"), QStringLiteral("swapB"), QStringLiteral("subsurface_scatter_anisotropy_override"));
            else if (in.paramName == QLatin1String("retroreflection_weight")) wireInput(QStringLiteral("primaryRetroreflection"), QStringLiteral("swapR"), QStringLiteral("retroreflection_weight_override"));
        }

        const QString relMat = matRootDir.relativeFilePath(pbrmPath);
        QString srcRel = relMat;
        if (srcRel.endsWith(QStringLiteral(".pbrm"), Qt::CaseInsensitive))
            srcRel.chop(5);
        srcRel += QStringLiteral(".pbrmsrc");

        TexturePacker::SourceCompileTarget target;
        target.baseName = QFileInfo(pbrmPath).completeBaseName();
        target.outputPbrmPath = QDir::toNativeSeparators(pbrmPath);
        QString relPrefix = firstRelTexDir;
        relPrefix.replace(QLatin1Char('/'), QLatin1Char('\\'));
        target.relativeTexturePrefix = relPrefix;
        target.outputTextureDir = QDir::toNativeSeparators(
            firstRelTexDir.isEmpty() ? texRoot : texRootDir.filePath(firstRelTexDir));

        records.append({pbrmPath, destDir.filePath(QStringLiteral("Materials/") + srcRel), std::move(unpackedDoc), std::move(target)});
    }

    // Group unique extraction jobs by source DDS so each DDS is decoded ONCE across CPU threads!
    QHash<QString, QVector<ExtractJob>> jobsByDds;
    for (auto jIt = uniqueJobs.cbegin(); jIt != uniqueJobs.cend(); ++jIt)
        jobsByDds[jIt.value().srcDds].append(jIt.value());

    const QStringList ddsList = jobsByDds.keys();
    std::atomic<int> nextIdx{0};
    std::atomic<int> pngsWritten{0};
    std::atomic<int> pngErrors{0};
    std::mutex logMutex;

    const int numThreads = std::max(1, std::min(int(std::thread::hardware_concurrency()), 12));
    std::vector<std::thread> workers;
    workers.reserve(numThreads);
    for (int t = 0; t < numThreads; ++t) {
        workers.emplace_back([&]() {
            auto chIdx = [](QChar c) {
                switch (c.toLower().toLatin1()) {
                case 'r': return 0; case 'g': return 1; case 'b': return 2; case 'a': return 3; default: return 0;
                }
            };
            auto readCh = [](QRgb px, int ch) {
                return ch == 0 ? qRed(px) : (ch == 1 ? qGreen(px) : (ch == 2 ? qBlue(px) : qAlpha(px)));
            };
            while (true) {
                const int i = nextIdx.fetch_add(1);
                if (i >= ddsList.size()) break;
                const QString ddsPath = ddsList.at(i);
                QString decodeErr;
                QImage src = TextureImage::load(ddsPath, QString(), &decodeErr);
                if (src.isNull()) {
                    ++pngErrors;
                    std::lock_guard<std::mutex> lk(logMutex);
                    out() << "warning: decode failed for " << ddsPath << ": " << decodeErr << "\n";
                    continue;
                }
                src = src.convertToFormat(QImage::Format_ARGB32);
                const auto& jobs = jobsByDds[ddsPath];
                for (const ExtractJob& job : jobs) {
                    QFileInfo dstFi(job.dstPng);
                    if (!dstFi.dir().exists()) dstFi.dir().mkpath(QStringLiteral("."));
                    QImage outImg(src.width(), src.height(), QImage::Format_ARGB32);
                    const QString swiz = job.swiz.isEmpty() ? QStringLiteral("rgba") : job.swiz;
                    const int c0 = chIdx(swiz.at(0));
                    const int c1 = chIdx(swiz.size() > 1 ? swiz.at(1) : QLatin1Char('g'));
                    const int c2 = chIdx(swiz.size() > 2 ? swiz.at(2) : QLatin1Char('b'));
                    for (int y = 0; y < src.height(); ++y) {
                        const auto* sRow = reinterpret_cast<const QRgb*>(src.constScanLine(y));
                        auto* dRow = reinterpret_cast<QRgb*>(outImg.scanLine(y));
                        if (job.channels == 1) {
                            for (int x = 0; x < src.width(); ++x) {
                                const int v = readCh(sRow[x], c0);
                                dRow[x] = qRgba(v, v, v, 255);
                            }
                        } else if (job.channels == 2) {
                            for (int x = 0; x < src.width(); ++x) {
                                dRow[x] = qRgba(readCh(sRow[x], c0), readCh(sRow[x], c1), 255, 255);
                            }
                        } else {
                            for (int x = 0; x < src.width(); ++x) {
                                dRow[x] = qRgba(readCh(sRow[x], c0), readCh(sRow[x], c1), readCh(sRow[x], c2), 255);
                            }
                        }
                    }
                    if (outImg.save(job.dstPng, "PNG", 85)) ++pngsWritten;
                    else ++pngErrors;
                }
            }
        });
    }
    for (auto& w : workers) w.join();

    int srcWritten = 0;
    for (const auto& rec : records) {
        QString err;
        if (TexturePacker::saveSourceFile(rec.srcPath, rec.doc, rec.target, &err))
            ++srcWritten;
        else
            out() << "warning: failed to write " << rec.srcPath << ": " << err << "\n";
    }

    out() << modDir.dirName() << ": " << srcWritten << " .pbrmsrc, " << pngsWritten.load()
          << " unpacked PNGs (from " << ddsList.size() << " unique DDS), "
          << (loadErrors + pngErrors.load()) << " error(s)\n" << Qt::flush;
    return (loadErrors + pngErrors.load()) == 0 ? 0 : 1;
}

QString helpText()
{
    return QStringLiteral(
        "pbrm - PBRM Editor headless companion\n"
        "\n"
        "usage: pbrm <verb> [options] [files or folders...]\n"
        "\n"
        "verbs:\n"
        "  validate            check materials (same findings as the GUI validation)\n"
        "  migrate             re-save materials on the current schema\n"
        "  extract-states      write legacy per-material states to definitions JSON sidecars\n"
        "  strip-legacy        remove legacy surface data (groups, response slots, retired keys)\n"
        "  set-setting         set one setting key across materials\n"
        "  repair-paths        re-point broken texture paths by filename\n"
        "  set-slot            point one texture slot at a given texture (siblings sharing a map)\n"
        "  disable-slot        turn one texture slot off and clear its path (map deleted)\n"
        "  copy-slot           copy one slot (enabled, path, values) from a source material into materials\n"
        "  set-subsurface      set UV0 primarySubsurface values and root geometry_thin_walled (--thin-walled, --weight, --use-base-color, --mode)\n"
        "  export-definitions  write the built-in surface state definitions JSON\n"
        "  export-json         write readable .pbrm.json sidecars\n"
        "  pack                composite a slot's channel sources into a game-ready DDS\n"
        "  inspect             texture diagnostics + per-channel statistics\n"
        "  convert             convert FO4/FO76 .bgsm/.bgem materials + textures to PBR\n"
        "                      (incremental via the manifest; --force re-runs, --clean rolls back)\n"
        "  export-graph        write the stock conversion node graph for a title\n"
        "  material-info       dump parsed .bgsm/.bgem fields (textures, scalars, flags)\n"
        "  bake-ao             bake geometry AO from a reference mesh to an image\n"
        "                      (--list shapes; --shape/--material pick receivers; alpha cards cut out)\n"
        "  compile             auto-pack a .pbrmsrc or .pbrm into optimal BC4/BC5/BC7 .dds + v7 .pbrm\n"
        "  decompile           unpack a .pbrm's active channels to lossless PNGs + a .pbrmsrc authoring file\n"
        "  mcp                 start the Model Context Protocol (MCP) JSON-RPC 2.0 stdio server\n"
        "\n"
        "common options: --json (machine-readable reports), --dry-run (report only),\n"
        "  --texture-root <dir> (explicit source root; editor settings are the fallback)\n");
}

int runVerb(const QString& verb, const QStringList& args)
{
    if (verb == QLatin1String("validate")) return runValidate(args);
    if (verb == QLatin1String("migrate")) return runMigrate(args);
    if (verb == QLatin1String("extract-states")) return runExtractStates(args);
    if (verb == QLatin1String("strip-legacy")) return runStripLegacy(args);
    if (verb == QLatin1String("set-setting")) return runSetSetting(args);
    if (verb == QLatin1String("repair-paths")) return runRepairPaths(args);
    if (verb == QLatin1String("set-slot")) return runSetSlot(args);
    if (verb == QLatin1String("disable-slot")) return runDisableSlot(args);
    if (verb == QLatin1String("copy-slot")) return runCopySlot(args);
    if (verb == QLatin1String("set-subsurface")) return runSetSubsurface(args);
    if (verb == QLatin1String("export-definitions")) return runExportDefinitions(args);
    if (verb == QLatin1String("export-json")) return runExportJson(args);
    if (verb == QLatin1String("pack")) return runPack(args);
    if (verb == QLatin1String("inspect")) return runInspect(args);
    if (verb == QLatin1String("convert")) return runConvert(args);
    if (verb == QLatin1String("export-graph")) return runExportGraph(args);
    if (verb == QLatin1String("material-info")) return runMaterialInfo(args);
    if (verb == QLatin1String("bake-ao")) return runBakeAo(args);
    if (verb == QLatin1String("compile")) return runCompile(args);
    if (verb == QLatin1String("decompile")) return runDecompile(args);
    if (verb == QLatin1String("decompile-mod")) return runDecompileMod(args);
    out() << helpText() << Qt::flush;
    return verb == QLatin1String("help") || verb == QLatin1String("--help") ? 0 : 2;
}

} // namespace PbrmCli
