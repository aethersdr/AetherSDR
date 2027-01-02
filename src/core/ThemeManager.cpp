#include "ThemeManager.h"
#include "AppSettings.h"
#include "KdeThemeFiles.h"
#include "LogManager.h"

#include <QChar>
#include <QEvent>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QRegularExpression>
#include <QSaveFile>
#include <QWidget>
#include <QtMath>
#include <algorithm>
#include <cmath>

namespace AetherSDR {

namespace {

// Parse a JSON gradient into ThemeGradient:
//   { "type": "linear-gradient", "angle": 180,
//     "stops": [ { "at": 0.0, "color": "#aabbcc" }, ... ] }
//   { "type": "radial-gradient", "center": [0.5, 0.5], "radius": 0.7,
//     "stops": [ ... ] }
// Unknown types become Linear. With no stops, brush() renders transparent
// black and cssFragment() treats the token as invalid.
ThemeGradient parseGradient(const QJsonObject& obj)
{
    ThemeGradient g;
    const QString type = obj.value("type").toString();
    g.type = (type == QLatin1String("radial-gradient")) ? ThemeGradient::Radial
                                                        : ThemeGradient::Linear;
    g.angle = obj.value("angle").toDouble(180.0);
    if (g.type == ThemeGradient::Radial) {
        const QJsonArray c = obj.value("center").toArray();
        if (c.size() >= 2) {
            g.center = QPointF(c.at(0).toDouble(0.5), c.at(1).toDouble(0.5));
        } else if (obj.contains("centerX") || obj.contains("centerY")) {
            // Recovery path for themes written before the writer was fixed: it
            // emitted centerX/centerY as two scalars, which this parser never
            // looked for, so those files load with a lost centre. Accept the
            // old shape on read so an existing user theme keeps its gradient;
            // the next save rewrites it as the "center" array.
            g.center = QPointF(obj.value("centerX").toDouble(0.5),
                               obj.value("centerY").toDouble(0.5));
        }
        g.radius = obj.value("radius").toDouble(0.5);
    }
    const QJsonArray stops = obj.value("stops").toArray();
    g.stops.reserve(stops.size());
    for (const QJsonValue& v : stops) {
        const QJsonObject so = v.toObject();
        ThemeGradientStop s;
        s.at = so.value("at").toDouble(0.0);
        s.color = QColor(so.value("color").toString());
        g.stops.append(s);
    }
    return g;
}

// Parse a JSON compound-font object into the structured ThemeFont form.
// Schema: { "family": "Inter", "size": 12, "color": "#c8d8e8" }
// Family is required; size defaults to 0 (caller uses role-default);
// color defaults to invalid (caller falls back to color.text.primary).
ThemeFont parseFont(const QJsonObject& obj)
{
    ThemeFont f;
    f.family = obj.value("family").toString();
    if (obj.contains("size")) f.size = obj.value("size").toInt(0);
    if (obj.contains("color")) {
        const QColor c(obj.value("color").toString());
        if (c.isValid()) f.color = c;
    }
    return f;
}

// Round-trip-safe hex encoding for token storage.  Qt's QColor::name()
// defaults to "#rrggbb" and silently drops alpha — so any caller storing
// `color.name()` loses translucency.  Always use the explicit format that
// keeps alpha when present.
QString colorToTokenString(const QColor& c)
{
    return c.alpha() == 255 ? c.name(QColor::HexRgb)
                            : c.name(QColor::HexArgb);
}

QString colorCssFragment(const QColor& color)
{
    if (!color.isValid()) {
        return {};
    }
    if (color.alpha() == 255) {
        return color.name(QColor::HexRgb);
    }
    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red()).arg(color.green()).arg(color.blue())
        .arg(color.alphaF(), 0, 'f', 3);
}

// The single writer for the gradient JSON shape and the exact inverse of
// parseGradient(); both semantic tokens (scopeToJson) and the primitives
// palette (themeDocumentJson) use it, so radial centre/radius survive a save.
QJsonObject gradientToJson(const ThemeGradient& g)
{
    QJsonObject gj;
    gj.insert("type", g.type == ThemeGradient::Radial
                        ? QStringLiteral("radial-gradient")
                        : QStringLiteral("linear-gradient"));
    gj.insert("angle", g.angle);
    if (g.type == ThemeGradient::Radial) {
        // "center" as a [x, y] ARRAY — the shape the reader parses and this
        // file's own format comment documents.  This used to write
        // centerX/centerY as two scalars, which the reader never looks for,
        // so a radial gradient came back at the {0.5, 0.5} default.
        // `radius` round-tripped fine, which made the loss look like a
        // half-working feature rather than a format mismatch.
        gj.insert("center", QJsonArray{g.center.x(), g.center.y()});
        gj.insert("radius", g.radius);
    }
    QJsonArray stops;
    for (const auto& s : g.stops) {
        QJsonObject sj;
        sj.insert("at",    s.at);
        sj.insert("color", colorToTokenString(s.color));
        stops.append(sj);
    }
    gj.insert("stops", stops);
    return gj;
}

// Recursively walk a JSON object, emitting `category.subkey...leaf = value`
// pairs into `out`.  Schema lets users group tokens under "color", "font",
// "sizing" without having to repeat the prefix at every leaf.
void flattenTokens(const QJsonObject& obj, const QString& prefix,
                   QHash<QString, QVariant>& out)
{
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const QString key = prefix.isEmpty() ? it.key()
                                             : prefix + QLatin1Char('.') + it.key();
        const QJsonValue v = it.value();
        if (v.isObject()) {
            const QJsonObject inner = v.toObject();
            // Gradient objects carry a "type" string discriminator that
            // distinguishes them from plain nested token groups.
            if (inner.contains("type") && inner.value("type").isString()) {
                out.insert(key, QVariant::fromValue(parseGradient(inner)));
                continue;
            }
            // Compound font object — required `family` field with no
            // `type` discriminator.  Tells this layer apart from the
            // legacy bare-string family tokens.
            if (inner.contains("family") && inner.value("family").isString()) {
                out.insert(key, QVariant::fromValue(parseFont(inner)));
                continue;
            }
            flattenTokens(inner, key, out);
        } else if (v.isString()) {
            out.insert(key, v.toString());
        } else if (v.isDouble()) {
            out.insert(key, v.toDouble());
        } else if (v.isBool()) {
            out.insert(key, v.toBool());
        }
    }
}

// Convert a CSS-convention angle (0deg = bottom→top, 90deg = left→right,
// 180deg = top→bottom, 270deg = right→left) to a 0–1 normalised
// (x1, y1, x2, y2) endpoint pair that covers a unit square.
//
// Used by both brush() (mapping onto a real QRect) and cssFragment()
// (emitting normalised stylesheet coords).  Extracted so the two paths
// stay in lock-step — a future bug in one would otherwise produce subtle
// mismatches between the painted gradient and the stylesheet-emitted
// preview.
void linearAngleToEndpoints(qreal angleDeg,
                            qreal& x1, qreal& y1, qreal& x2, qreal& y2)
{
    const qreal rad = qDegreesToRadians(angleDeg);
    // Half-diagonal of the unit square — guarantees the gradient line
    // reaches the corners regardless of angle.  sqrt(2)/2 ≈ 0.7071.
    constexpr qreal kHalfDiagonal = 0.7071067811865476;
    const qreal dx = std::sin(rad);
    const qreal dy = -std::cos(rad);  // CSS Y axis is inverted vs screen
    x1 = 0.5 - dx * kHalfDiagonal;
    y1 = 0.5 - dy * kHalfDiagonal;
    x2 = 0.5 + dx * kHalfDiagonal;
    y2 = 0.5 + dy * kHalfDiagonal;
}

// Emit a Qt stylesheet gradient fragment for the given gradient, or an empty
// string when it has no stops or a stop's color is invalid.
QString gradientCssFragment(const ThemeGradient& g)
{
    if (g.stops.isEmpty()) {
        return {};
    }
    QString out;
    if (g.type == ThemeGradient::Linear) {
        qreal x1, y1, x2, y2;
        linearAngleToEndpoints(g.angle, x1, y1, x2, y2);
        out = QStringLiteral("qlineargradient(x1:%1, y1:%2, x2:%3, y2:%4")
                  .arg(x1, 0, 'f', 4).arg(y1, 0, 'f', 4)
                  .arg(x2, 0, 'f', 4).arg(y2, 0, 'f', 4);
    } else {
        out = QStringLiteral("qradialgradient(cx:%1, cy:%2, radius:%3, "
                             "fx:%1, fy:%2")
                  .arg(g.center.x(), 0, 'f', 4)
                  .arg(g.center.y(), 0, 'f', 4)
                  .arg(g.radius,     0, 'f', 4);
    }
    for (const auto& s : g.stops) {
        const QString color = colorCssFragment(s.color);
        if (color.isEmpty()) {
            return {};
        }
        out += QStringLiteral(", stop:%1 %2")
                   .arg(s.at, 0, 'f', 4)
                   .arg(color);
    }
    out += QLatin1Char(')');
    return out;
}

QString fontFamilyCssFragment(const QString& family)
{
    if (family.trimmed().isEmpty()) {
        return {};
    }
    for (const QChar ch : family) {
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\\')
            || ch.category() == QChar::Other_Control
            || ch.category() == QChar::Separator_Line
            || ch.category() == QChar::Separator_Paragraph) {
            return {};
        }
    }
    return QLatin1Char('"') + family + QLatin1Char('"');
}

QString tokenCssFragment(const QString& token, const QVariant& value)
{
    const int type = value.userType();
    if (token.startsWith(QLatin1String("font.family."))) {
        if (type == qMetaTypeId<ThemeFont>()) {
            return fontFamilyCssFragment(value.value<ThemeFont>().family);
        }
        return type == QMetaType::QString ? fontFamilyCssFragment(value.toString())
                                          : QString();
    }
    if (type == qMetaTypeId<ThemeGradient>()) {
        return gradientCssFragment(value.value<ThemeGradient>());
    }
    if (token.startsWith(QLatin1String("color."))) {
        return type == QMetaType::QString ? colorCssFragment(QColor(value.toString()))
                                          : QString();
    }
    if (type == QMetaType::Bool) {
        return value.toString();
    }
    const QString text = value.toString().trimmed();
    bool numeric = false;
    const double number = text.toDouble(&numeric);
    return numeric && std::isfinite(number) ? QVariant(number).toString() : QString();
}

} // namespace

// ─────────────────────────────────────────────── scope tree ──────────────

// A single node in the container scope tree.  Lives in the .cpp so the
// header doesn't need to expose its layout — public scope-aware API
// references scopes only by string path.
struct ThemeScope {
    QString name;                    // segment name (e.g. "spectrum")
    QString path;                    // full path "" / "spectrum" / "spectrum/panadapter"
    ThemeScope* parent {nullptr};
    QHash<QString, QVariant> tokens; // semantic tokens overridden at this scope
    // Children kept in a std::map (move-only-friendly + deterministic
    // iteration order) — QHash refuses unique_ptr values because its
    // implicit-copy paths can't compile against move-only types.
    std::map<QString, std::unique_ptr<ThemeScope>> children;
};

ThemeManager::~ThemeManager() = default;

ThemeScope* ThemeManager::scopeForPath(const QString& path) const
{
    if (path.isEmpty() || path == QLatin1String("root")) {
        return m_rootScope.get();
    }
    const auto it = m_scopeByPath.constFind(path);
    return (it == m_scopeByPath.constEnd()) ? nullptr : it.value();
}

ThemeScope* ThemeManager::scopeOrCreate(const QString& path)
{
    if (path.isEmpty() || path == QLatin1String("root")) return m_rootScope.get();
    if (auto* existing = scopeForPath(path)) return existing;

    // Walk segments from root, creating any missing intermediate scopes.
    ThemeScope* cur = m_rootScope.get();
    const QStringList segs = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QString runningPath;
    for (const QString& seg : segs) {
        runningPath = runningPath.isEmpty()
                          ? seg : runningPath + QLatin1Char('/') + seg;
        auto it = cur->children.find(seg);
        if (it == cur->children.end()) {
            auto child = std::make_unique<ThemeScope>();
            child->name   = seg;
            child->path   = runningPath;
            child->parent = cur;
            ThemeScope* raw = child.get();
            cur->children.emplace(seg, std::move(child));
            m_scopeByPath.insert(runningPath, raw);
            cur = raw;
        } else {
            cur = it->second.get();
        }
    }
    return cur;
}

QVariant ThemeManager::resolveAlias(const QVariant& v) const
{
    if (v.userType() != QMetaType::QString) return v;
    const QString s = v.toString();
    if (s.size() < 3 || !s.startsWith(QLatin1Char('{')) || !s.endsWith(QLatin1Char('}'))) {
        return v;
    }
    const QString key = s.mid(1, s.size() - 2);
    const auto it = m_primitives.constFind(key);
    if (it == m_primitives.constEnd()) return v;  // unresolved alias — return literal
    return it.value();
}

QVariant ThemeManager::lookupRaw(const QString& containerPath, const QString& key) const
{
    const ThemeScope* scope = scopeForPath(containerPath);
    if (!scope) scope = m_rootScope.get();
    while (scope) {
        const auto it = scope->tokens.constFind(key);
        if (it != scope->tokens.constEnd()) return resolveAlias(it.value());
        scope = scope->parent;
    }
    return {};
}

void ThemeManager::rebuildScopePathIndex()
{
    m_scopeByPath.clear();
    if (!m_rootScope) return;
    m_scopeByPath.insert(QString(), m_rootScope.get());      // empty key = root
    m_scopeByPath.insert(QStringLiteral("root"), m_rootScope.get());
    std::function<void(ThemeScope*)> walk = [&](ThemeScope* s) {
        for (auto& kv : s->children) {
            ThemeScope* child = kv.second.get();
            m_scopeByPath.insert(child->path, child);
            walk(child);
        }
    };
    walk(m_rootScope.get());
}

ThemeManager& ThemeManager::instance()
{
    static ThemeManager s_instance;
    return s_instance;
}

ThemeManager::ThemeManager()
    : m_rootScope(std::make_unique<ThemeScope>())
    , m_tokens(m_rootScope->tokens)
{
    // Root scope identity — empty name, empty path, no parent.  Indexed
    // under both "" (canonical) and "root" so callers using either form
    // resolve to the same node.
    m_rootScope->name = QString();
    m_rootScope->path = QString();
    m_scopeByPath.insert(QString(),                m_rootScope.get());
    m_scopeByPath.insert(QStringLiteral("root"),   m_rootScope.get());

    // Explicit metatype registration so qMetaTypeId<ThemeGradient>() and
    // direct userType comparisons resolve correctly even before the first
    // QVariant::fromValue<ThemeGradient>() call.  Q_DECLARE_METATYPE in
    // the header sets up the template machinery, but explicit registration
    // here makes saveCurrentThemeAs()'s type check timing-independent.
    qRegisterMetaType<ThemeGradient>("AetherSDR::ThemeGradient");
    qRegisterMetaType<ThemeFont>("AetherSDR::ThemeFont");

    seedBuiltinDefaults();
    scanAvailableThemes();

    // Stylesheet-painted widgets registered via applyStyleSheet() get
    // free live-reload on theme change — re-resolve the template, push
    // the new stylesheet, no consumer plumbing required.
    connect(this, &ThemeManager::themeChanged,
            this, &ThemeManager::reapplyAllTrackedStyleSheets);

    const bool hasSavedTheme = AppSettings::instance().contains("ActiveTheme");
    const QString saved = hasSavedTheme
        ? AppSettings::instance().value("ActiveTheme").toString()
        : defaultThemeName();
    // Preserve existing users' saved ActiveTheme untouched on startup; new
    // users without an ActiveTheme entry start on AetherSDR 2027.
    if (!applyTheme(saved, /*persist=*/false)) {
        qCWarning(lcGui) << "ThemeManager: saved theme" << saved
                         << "is unavailable — falling back to" << defaultThemeName();
        if (!applyTheme(defaultThemeName(), /*persist=*/false)
            && !applyTheme(legacyDarkThemeName(), /*persist=*/false)) {
            qCWarning(lcGui) << "ThemeManager: bundled themes also failed to load"
                             << "— UI will render with compiled-in defaults"
                             << "(rebuild resources?)";
        }
    }
}

QString ThemeManager::defaultThemeName()
{
    return QStringLiteral("AetherSDR 2027");
}

QString ThemeManager::legacyDarkThemeName()
{
    return QStringLiteral("AetherSDR 2026");
}

QString ThemeManager::resolveThemeAlias(const QString& name) const
{
    // Existing installs persisted "Default Dark" before the theme was renamed
    // to "AetherSDR 2026". The old name stays reserved (scanAvailableThemes), so
    // upgrading users keep their exact 2026 appearance.
    if (name == QLatin1String("Default Dark")) {
        return legacyDarkThemeName();
    }
    return name;
}

void ThemeManager::seedScopedToken(const QString& containerPath,
                                   const QString& token, const QVariant& value)
{
    if (ThemeScope* s = scopeOrCreate(containerPath))
        s->tokens.insert(token, value);
}

void ThemeManager::seedBuiltinDefaults()
{
    // Compiled-in defaults so the UI works with no theme files on disk. GENERATED
    // from resources/themes/default-dark.json (src/core/ThemeSeedGenerated.cpp,
    // tools/gen_theme_seed.py, #3184); regenerate after editing that theme, never
    // hand-add tokens. tools/check_theme_seed.py --strict gates PRs;
    // tests/theme_seed_test.cpp pins the seed values that reach m_tokens.
    seedGeneratedDefaults();
}

namespace {

// Installed KDE themes, one per file, named after the file. A color scheme keeps
// KDE's own extension; a Plasma Style's archive keeps its bytes under ours.
constexpr QLatin1StringView kSchemeSuffix(".colors");
constexpr QLatin1StringView kStyleSuffix(".plasmatheme");

QString kdeThemesDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
        + QStringLiteral("/AetherSDR/themes/kde");
}

bool isKdeThemeFile(const QString& path)
{
    return path.endsWith(kSchemeSuffix) || path.endsWith(kStyleSuffix);
}

// A download's name becomes a file name on any system.
QString installableName(const QString& wanted)
{
    QString name;
    for (const QChar c : wanted.left(80)) {
        name += !c.isPrint() || QStringLiteral("<>:\"/\\|?*").contains(c)
            ? QLatin1Char('_') : c;
    }
    name = name.trimmed();
    while (name.endsWith(QLatin1Char('.'))) {
        name.chop(1);
    }
    return ThemeManager::isValidThemeName(name) ? name.trimmed()
                                                : QStringLiteral("KDE theme");
}

} // namespace

// KDE themes: the ones installed here and, on Linux, Plasma's own color schemes.
// Only the folders are listed; a theme is opened when it is applied.
void ThemeManager::scanKdeThemes()
{
    const auto add = [this](const QString& folder, const QStringList& filters) {
        const QDir dir(folder);
        for (const QString& file : dir.entryList(filters, QDir::Files, QDir::Name)) {
            const QString name = QFileInfo(file).completeBaseName();
            if (!m_themePaths.contains(resolveThemeAlias(name))) {
                m_themePaths.insert(name, dir.absoluteFilePath(file));
            }
        }
    };
    add(kdeThemesDir(), {QLatin1Char('*') + kSchemeSuffix, QLatin1Char('*') + kStyleSuffix});
#ifdef Q_OS_LINUX
    for (const QString& folder : QStandardPaths::locateAll(
             QStandardPaths::GenericDataLocation, QStringLiteral("color-schemes"),
             QStandardPaths::LocateDirectory)) {
        add(folder, {QLatin1Char('*') + kSchemeSuffix});
    }
#endif
}

QJsonObject ThemeManager::readThemeDocument(const QString& path, QString* error) const
{
    if (isKdeThemeFile(path)) {
        return loadKdeThemeDocument(path, QFileInfo(path).completeBaseName(), error);
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("Cannot open file: %1").arg(file.errorString());
        return {};
    }
    QJsonParseError parsed{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parsed);
    if (parsed.error != QJsonParseError::NoError || !doc.isObject()) {
        *error = QStringLiteral("File is not a valid theme JSON: %1").arg(parsed.errorString());
        return {};
    }
    return doc.object();
}

void ThemeManager::scanAvailableThemes()
{
    // Built-ins: scan :/themes/ in the Qt resource system.  Bundled
    // themes land here via resources/resources.qrc.
    {
        QDir d(":/themes/");
        const auto entries = d.entryList({"*.json"}, QDir::Files);
        for (const QString& file : entries) {
            const QString full = ":/themes/" + file;
            QFile f(full);
            if (!f.open(QIODevice::ReadOnly)) continue;
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
            f.close();
            if (err.error != QJsonParseError::NoError || !doc.isObject()) continue;
            const QString name = doc.object().value("name").toString();
            if (!name.isEmpty()) m_themePaths.insert(name, full);
        }
    }

    // User themes live in GenericConfigLocation + "/AetherSDR/themes" (not
    // AppConfigLocation, which double-nests AetherSDR/AetherSDR), matching
    // AppSettings and the log dir. Loaded only if the directory exists (the
    // editor creates it on first save). Built-in names are reserved: a colliding
    // user file is skipped with a warning so a stale copy can't shadow the bundled
    // theme; users Save As under a new name.
    const QString userDir = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation)
                                + QStringLiteral("/AetherSDR/themes");
    QDir d(userDir);
    if (d.exists()) {
        const auto entries = d.entryList({"*.json"}, QDir::Files);
        for (const QString& file : entries) {
            const QString full = d.absoluteFilePath(file);
            QFile f(full);
            if (!f.open(QIODevice::ReadOnly)) continue;
            QJsonParseError err{};
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
            f.close();
            if (err.error != QJsonParseError::NoError || !doc.isObject()) continue;
            const QString name = doc.object().value("name").toString();
            if (name.isEmpty()) continue;
            const auto existing = m_themePaths.constFind(resolveThemeAlias(name));
            if (existing != m_themePaths.constEnd()
                && existing.value().startsWith(QStringLiteral(":/themes/"))) {
                qCWarning(lcGui) << "ThemeManager: ignoring user-dir theme"
                                 << full << "— name collides with built-in"
                                 << name << "(use Save As under a new name)";
                continue;
            }
            m_themePaths.insert(name, full);
        }
    }
    scanKdeThemes();
}

bool ThemeManager::loadThemeFromPath(const QString& path)
{
    QString error;
    const QJsonObject root = readThemeDocument(path, &error);
    if (root.isEmpty()) {
        qCWarning(lcGui) << "ThemeManager: cannot load" << path << ":" << error;
        return false;
    }

    const int schemaVersion = root.value("schemaVersion").toInt(0);
    if (schemaVersion < 1) {
        qCWarning(lcGui) << "ThemeManager: unsupported schemaVersion"
                          << schemaVersion << "in" << path;
        return false;
    }

    // Reset the scope tree before loading. clear() drops child scopes (including
    // per-applet seeds); seedBuiltinDefaults() re-seeds them via scopeOrCreate().
    // The compiled-in defaults are the floor for older theme files with fewer
    // tokens; the theme JSON (readScopeFromJson below) wins where it defines a value.
    m_rootScope->children.clear();
    m_primitives.clear();
    // Per-theme, not per-process: a token missing only in THIS theme should be
    // reported again when the operator comes back to it, otherwise the one log
    // line they need has scrolled away and never reappears.
    {
        QMutexLocker lock(&m_stylesheetTokenMutex);
        m_warnedStylesheetTokens.clear();
    }
    // A token only the previous theme defines must not outlive it.
    m_rootScope->tokens.clear();
    rebuildScopePathIndex();
    seedBuiltinDefaults();  // re-seeds the root tokens + applet/* scope tree

    if (schemaVersion >= 2) {
        // v2 — primitives + nested scopes.  Canonical shape is
        // `scopes: { root: { tokens, scopes } }`; we unwrap the literal
        // "root" here so readScopeFromJson only sees the recursive
        // {tokens, scopes} shape.
        readPrimitivesFromJson(root.value("primitives").toObject());
        if (root.contains("scopes")) {
            const QJsonObject scopesObj = root.value("scopes").toObject();
            if (scopesObj.contains("root")) {
                readScopeFromJson(scopesObj.value("root").toObject(),
                                  m_rootScope.get());
            } else {
                // Tolerate files that drop the root wrapper — every
                // entry under "scopes" becomes a direct child of root.
                readScopeFromJson(QJsonObject{{"scopes", scopesObj}},
                                  m_rootScope.get());
            }
        } else if (root.contains("tokens")) {
            // Tolerated mixed shape: v2 file with no scope wrapper —
            // tokens at the top level land in root scope.
            flattenTokens(root.value("tokens").toObject(),
                          QString(), m_rootScope->tokens);
        }
    } else {
        // v1 — flat tokens, all in root scope.  Auto-migrated to v2 on
        // the next saveActiveTheme().
        flattenTokens(root.value("tokens").toObject(),
                      QString(), m_rootScope->tokens);
    }
    rebuildScopePathIndex();
    // Replay declared containers — the JSON load just wiped the scope
    // tree's children, but widgets registered their container paths
    // at construction time and we need those scopes to keep existing
    // so the editor's tree picker can still navigate to them.
    for (const QString& path : m_declaredContainers) scopeOrCreate(path);

    // Decide the bundled base theme once, at load, from the file's own values.
    // Classifying at Reset time on live tokens would let a dragged-dark background
    // on a light theme reclassify it as dark and reset every token to dark values.
    m_activeThemeBase = resolveThemeBase(root);
    return true;
}

QString ThemeManager::resolveThemeBase(const QJsonObject& root) const
{
    // Prefer recorded parentage. saveCurrentThemeAs() stamps the base it forked
    // from into the document, so for any theme this build wrote there is no
    // guessing at all.
    const QString recorded = root.value(QStringLiteral("baseTheme")).toString();
    if (recorded == QLatin1String("Default Light")
        || recorded == QLatin1String("AetherSDR 2027")
        || recorded == QLatin1String("AetherSDR 2026")) {
        return recorded;
    }
    if (recorded == QLatin1String("Default Dark")) {
        return legacyDarkThemeName();
    }
    // Bundled themes carry their own canonical name directly.
    const QString docName = root.value(QStringLiteral("name")).toString();
    if (docName == QLatin1String("Default Light")
        || docName == QLatin1String("AetherSDR 2027")
        || docName == QLatin1String("AetherSDR 2026")) {
        return docName;
    }
    // No parentage recorded (a hand-written file, or one saved by a build
    // predating the field): fall back to the theme's own background luminance.
    const QVariant bg = lookupRaw(QString(),
                                  QStringLiteral("color.background.0"));
    const QColor c(bg.toString());
    if (c.isValid() && c.lightness() > 127) return QStringLiteral("Default Light");
    return legacyDarkThemeName();
}

void ThemeManager::readPrimitivesFromJson(const QJsonObject& obj)
{
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QJsonValue v = it.value();
        if (v.isString())      m_primitives.insert(it.key(), v.toString());
        else if (v.isDouble()) m_primitives.insert(it.key(), v.toDouble());
        else if (v.isBool())   m_primitives.insert(it.key(), v.toBool());
        else if (v.isObject()) {
            const QJsonObject o = v.toObject();
            if (o.contains("type") && o.value("type").isString()) {
                m_primitives.insert(it.key(),
                                    QVariant::fromValue(parseGradient(o)));
            }
        }
    }
}

void ThemeManager::readScopeFromJson(const QJsonObject& obj, ThemeScope* into)
{
    // Per-scope shape: `{tokens: {...}, scopes: {<name>: <subscope>}}`.
    // The loader is responsible for unwrapping the outermost "root"
    // before calling here; this function handles the recursive shape.
    if (obj.contains("tokens")) {
        flattenTokens(obj.value("tokens").toObject(),
                      QString(), into->tokens);
    }
    if (obj.contains("scopes")) {
        const QJsonObject children = obj.value("scopes").toObject();
        for (auto it = children.constBegin(); it != children.constEnd(); ++it) {
            const QString name = it.key();
            ThemeScope* childScope = nullptr;
            auto existing = into->children.find(name);
            if (existing != into->children.end()) {
                childScope = existing->second.get();
            } else {
                auto child = std::make_unique<ThemeScope>();
                child->name = name;
                child->path = into->path.isEmpty()
                                  ? name
                                  : into->path + QLatin1Char('/') + name;
                child->parent = into;
                childScope = child.get();
                into->children.emplace(name, std::move(child));
            }
            readScopeFromJson(it.value().toObject(), childScope);
        }
    }
}

QStringList ThemeManager::availableThemes() const
{
    QStringList names = m_themePaths.keys();
    names.sort(Qt::CaseInsensitive);
    return names;
}

QString ThemeManager::activeTheme() const
{
    return m_activeTheme;
}

QString ThemeManager::activeThemeBase() const
{
    return m_activeThemeBase.isEmpty() ? QStringLiteral("AetherSDR 2026")
                                       : m_activeThemeBase;
}

bool ThemeManager::applyTheme(const QString& name, bool persist)
{
    const QString resolved = resolveThemeAlias(name);
    if (resolved == m_activeTheme && !m_activeTheme.isEmpty()) {
        if (persist) {
            AppSettings::instance().setValue("ActiveTheme", resolved);
            AppSettings::instance().save();
        }
        return true;
    }
    const auto it = m_themePaths.constFind(resolved);
    if (it == m_themePaths.constEnd()) {
        qCDebug(lcGui) << "ThemeManager: theme" << name << "not found";
        return false;
    }
    if (!loadThemeFromPath(it.value())) return false;
    m_activeTheme = resolved;
    if (persist) {
        AppSettings::instance().setValue("ActiveTheme", resolved);
        AppSettings::instance().save();
    }
    emit themeChanged();
    return true;
}

bool ThemeManager::setActiveTheme(const QString& name)
{
    return applyTheme(name, /*persist=*/true);
}

QStringList ThemeManager::allTokenKeys() const
{
    QStringList keys = m_tokens.keys();
    keys.sort(Qt::CaseInsensitive);
    return keys;
}

void ThemeManager::setColor(const QString& token, const QColor& color)
{
    if (!color.isValid()) return;
    // Live-edit path stores the QColor as a hex string so cssFragment() /
    // resolve() pick it up the same way they pick up freshly-loaded tokens.
    // Use colorToTokenString() — bare QColor::name() drops alpha, which
    // breaks rgba editing through the picker.
    // Skip the emit if nothing actually changed (avoids burning a re-paint
    // cycle on a no-op edit).
    const QString hex = colorToTokenString(color);
    const auto it = m_tokens.constFind(token);
    if (it != m_tokens.constEnd() && it.value().toString() == hex) return;
    m_tokens.insert(token, QVariant(hex));
    // Smart-invalidation hint scope — reapplyAllTrackedStyleSheets reads
    // this during the synchronous themeChanged dispatch and skips every
    // tracked widget whose template doesn't reference `token`.  Cleared
    // before returning so subsequent full-theme reloads (setActiveTheme)
    // walk every widget.
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

void ThemeManager::setSizing(const QString& token, int value)
{
    const auto it = m_tokens.constFind(token);
    if (it != m_tokens.constEnd() && it.value().toInt() == value) return;
    m_tokens.insert(token, QVariant(value));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

ThemeGradient ThemeManager::gradient(const QString& token) const
{
    const QVariant v = lookupRaw(QString(), token);
    if (v.userType() != qMetaTypeId<ThemeGradient>()) return {};
    return v.value<ThemeGradient>();
}

void ThemeManager::setGradient(const QString& token, const ThemeGradient& g)
{
    m_tokens.insert(token, QVariant::fromValue(g));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

void ThemeManager::setString(const QString& token, const QString& value)
{
    const auto it = m_tokens.constFind(token);
    if (it != m_tokens.constEnd() &&
        it.value().userType() == QMetaType::QString &&
        it.value().toString() == value) {
        return;
    }
    m_tokens.insert(token, QVariant(value));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

bool ThemeManager::saveActiveTheme()
{
    if (m_activeTheme.isEmpty()) return false;
    if (isReadOnlyTheme(m_activeTheme)) {
        // Built-ins live in :/themes/ and can't be overwritten, and a KDE
        // theme's file isn't in our format.  The
        // TokenEditorWidget gates OK clicks on these themes through a
        // Save As prompt, so the only way we'd land here is a setter
        // being called outside that flow — be defensive and skip.
        return false;
    }
    const auto it = m_themePaths.constFind(m_activeTheme);
    if (it == m_themePaths.constEnd()) return false;
    return writeThemeFile(m_activeTheme, it.value());
}

QString ThemeManager::factoryBaselinePath() const
{
    // "Factory default" is the bundled theme the active one derives from, so
    // Reset while editing restores values from the matching bundled baseline.
    if (m_activeThemeBase == QLatin1String("Default Light")) {
        return QStringLiteral(":/themes/default-light.json");
    }
    if (m_activeThemeBase == QLatin1String("AetherSDR 2027")) {
        return QStringLiteral(":/themes/aethersdr-2027.json");
    }
    return QStringLiteral(":/themes/default-dark.json");
}

void ThemeManager::ensureFactoryLoaded() const
{
    // Keyed on the baseline the ACTIVE theme resolves to, not loaded once for
    // the process: switching Dark -> Light has to re-snapshot, or the editor
    // keeps offering the previous base's values.
    const QString wanted = factoryBaselinePath();
    if (m_factoryLoaded && m_factoryBaselinePath == wanted) return;
    m_factoryTokens.clear();  // stale entries from the other base must not leak

    QFile f(wanted);
    if (!f.open(QIODevice::ReadOnly)) {
        // Do NOT latch on failure. The old code set m_factoryLoaded before the
        // load could fail, so a single miss disabled every Reset affordance for
        // the rest of the process with nothing in the UI to say why. Leaving
        // the flag clear costs one failed QFile::open per Reset press and lets
        // it recover if the resource ever becomes readable.
        qCWarning(lcGui) << "ThemeManager: factory snapshot — failed to open"
                         << f.fileName();
        return;
    }
    QJsonParseError err;
    const auto doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcGui) << "ThemeManager: factory snapshot — JSON parse error"
                         << err.errorString();
        return;
    }
    const QJsonObject root = doc.object();
    const int schemaVer = root.value("schemaVersion").toInt(0);
    if (schemaVer >= 2) {
        // v2: tokens live under scopes.root.tokens, and most values are
        // {primitive} aliases that need resolving before factoryColor()
        // can return a valid QColor.  The legacy single-line flattenTokens
        // call below worked for v1 (flat tokens at the document root) but
        // landed an empty m_factoryTokens against every v2 theme — which
        // silently disabled the Reset button at root scope across the
        // whole editor.
        QHash<QString, QString> factoryPrims;
        const QJsonObject primitives = root.value("primitives").toObject();
        for (auto it = primitives.constBegin(); it != primitives.constEnd(); ++it) {
            if (it.value().isString())
                factoryPrims.insert(it.key(), it.value().toString());
        }
        const QJsonObject scopesObj = root.value("scopes").toObject();
        const QJsonObject rootScope = scopesObj.value("root").toObject();
        flattenTokens(rootScope.value("tokens").toObject(), QString(),
                      m_factoryTokens);
        // Resolve `{primitive}` aliases inline so factoryColor() /
        // factoryString() see concrete hex / family values without
        // needing a second lookup pass.  Single-hop resolution matches
        // the live runtime resolver (resolveAlias in this file).
        for (auto it = m_factoryTokens.begin(); it != m_factoryTokens.end(); ++it) {
            if (it.value().userType() != QMetaType::QString) continue;
            const QString s = it.value().toString();
            if (s.size() < 3 ||
                !s.startsWith(QLatin1Char('{')) ||
                !s.endsWith(QLatin1Char('}'))) continue;
            const auto pit = factoryPrims.constFind(s.mid(1, s.size() - 2));
            if (pit != factoryPrims.constEnd()) it.value() = pit.value();
        }
    } else {
        // v1: flat tokens at document root.  Auto-migrated to v2 on
        // saveActiveTheme, but pre-migration files still load through
        // this branch.
        flattenTokens(root.value("tokens").toObject(), QString(),
                      m_factoryTokens);
    }
    // Latch only on success — every early return above leaves the flags clear
    // so the next Reset press retries instead of serving an empty snapshot.
    m_factoryLoaded       = true;
    m_factoryBaselinePath = wanted;
}

ThemeGradient ThemeManager::factoryGradient(const QString& token) const
{
    ensureFactoryLoaded();
    const auto it = m_factoryTokens.constFind(token);
    if (it == m_factoryTokens.constEnd()) return {};
    if (!it.value().canConvert<ThemeGradient>()) return {};
    return it.value().value<ThemeGradient>();
}

QColor ThemeManager::factoryColor(const QString& token) const
{
    ensureFactoryLoaded();
    const auto it = m_factoryTokens.constFind(token);
    if (it == m_factoryTokens.constEnd()) return QColor();
    if (it.value().canConvert<ThemeGradient>()) {
        // Token is a gradient in the factory baseline — graceful fallback
        // to the first stop's colour, matching ThemeManager::color()'s
        // behaviour for gradient tokens.
        const auto g = it.value().value<ThemeGradient>();
        if (g.stops.isEmpty()) return QColor();
        return g.stops.first().color;
    }
    if (it.value().userType() != QMetaType::QString) return QColor();
    return QColor(it.value().toString());
}

int ThemeManager::factorySizing(const QString& token) const
{
    ensureFactoryLoaded();
    const auto it = m_factoryTokens.constFind(token);
    if (it == m_factoryTokens.constEnd()) return -1;
    bool ok = false;
    const int v = it.value().toInt(&ok);
    if (!ok) return -1;
    return v;
}

QString ThemeManager::factoryString(const QString& token) const
{
    ensureFactoryLoaded();
    const auto it = m_factoryTokens.constFind(token);
    if (it == m_factoryTokens.constEnd()) return QString();
    if (it.value().userType() != QMetaType::QString) return QString();
    return it.value().toString();
}

bool ThemeManager::hasFactoryValue(const QString& token) const
{
    ensureFactoryLoaded();
    return m_factoryTokens.contains(token);
}

bool ThemeManager::isBuiltInTheme(const QString& name) const
{
    // Built-ins live inside the Qt resource bundle.  Path map records
    // ":/themes/<file>.json" for them; user themes use absolute paths.
    const auto it = m_themePaths.constFind(resolveThemeAlias(name));
    if (it == m_themePaths.constEnd()) return false;
    return it.value().startsWith(QStringLiteral(":/themes/"));
}

bool ThemeManager::isReadOnlyTheme(const QString& name) const
{
    return isBuiltInTheme(name) || isKdeThemeFile(m_themePaths.value(name));
}

bool ThemeManager::isArtworkTheme(const QString& name) const
{
    return m_themePaths.value(name).endsWith(kStyleSuffix);
}

bool ThemeManager::isRemovableTheme(const QString& name) const
{
    // Plasma's own color schemes belong to the desktop.
    const QString path = m_themePaths.value(name);
    return !path.isEmpty() && !isBuiltInTheme(name)
        && (!isKdeThemeFile(path) || QFileInfo(path).absolutePath() == kdeThemesDir());
}

bool ThemeManager::deleteTheme(const QString& name)
{
    if (name.isEmpty()) return false;
    if (!isRemovableTheme(name)) {
        qCWarning(lcGui) << "ThemeManager::deleteTheme: refusing to delete "
                            "built-in theme" << name;
        return false;
    }
    const auto it = m_themePaths.constFind(name);
    if (it == m_themePaths.constEnd()) return false;
    const QString path = it.value();

    // If the operator is deleting the currently active theme, fall back
    // to the default theme before unlinking — otherwise every consumer of the
    // active theme would briefly render against an inconsistent token
    // map while the file is still being closed.
    if (m_activeTheme == name) {
        if (!setActiveTheme(defaultThemeName())) {
            setActiveTheme(legacyDarkThemeName());
        }
    }

    QFile f(path);
    if (!f.remove()) {
        qCWarning(lcGui) << "ThemeManager::deleteTheme: unlink failed for"
                         << path << f.errorString();
        return false;
    }
    m_themePaths.remove(name);
    return true;
}

// A theme name becomes a filename, so it must carry no path structure and no
// name that breaks on another OS; every rule applies on every platform because
// theme files are portable. Checked (with operator-facing `reason`) rather
// than rewritten where the operator typed the name; importThemeFromFile()
// substitutes instead, since nobody is there to retype.
bool ThemeManager::isValidThemeName(const QString& name, QString* reason)
{
    auto no = [reason](const QString& why) {
        if (reason) *reason = why;
        return false;
    };
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return no(QStringLiteral("A theme name can't be empty."));

    if (trimmed.contains(QLatin1Char('/')) || trimmed.contains(QLatin1Char('\\')))
        return no(QStringLiteral("A theme name can't contain \"/\" or \"\\\" — "
                                 "it becomes a filename."));
    if (trimmed.contains(QLatin1Char(':')))
        return no(QStringLiteral("A theme name can't contain \":\" — it becomes "
                                 "a filename, and \":\" is reserved on Windows."));
    for (const QChar c : trimmed) {
        if (c.unicode() < 0x20)
            return no(QStringLiteral("A theme name can't contain control "
                                     "characters."));
    }
    // Win32 strips a trailing dot, so "My Theme." and "My Theme" would collide
    // on disk while reading as two different themes in the list.
    if (trimmed.endsWith(QLatin1Char('.')))
        return no(QStringLiteral("A theme name can't end with \".\"."));

    // Reserved DOS device names: still special on Win32 today, with or without
    // an extension, so "CON.json" opens the console rather than a file.
    static const QStringList kReserved = {
        QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"),
        QStringLiteral("NUL"),
        QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"),
        QStringLiteral("COM4"), QStringLiteral("COM5"), QStringLiteral("COM6"),
        QStringLiteral("COM7"), QStringLiteral("COM8"), QStringLiteral("COM9"),
        QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"),
        QStringLiteral("LPT4"), QStringLiteral("LPT5"), QStringLiteral("LPT6"),
        QStringLiteral("LPT7"), QStringLiteral("LPT8"), QStringLiteral("LPT9"),
    };
    const QString stem = trimmed.section(QLatin1Char('.'), 0, 0).toUpper();
    if (kReserved.contains(stem))
        return no(QStringLiteral("\"%1\" is a name Windows reserves for a "
                                 "device — pick another.").arg(trimmed));

    if (reason) reason->clear();
    return true;
}

bool ThemeManager::renameTheme(const QString& oldName, const QString& newName)
{
    const QString trimmed = newName.trimmed();
    if (oldName.isEmpty() || trimmed.isEmpty()) return false;
    if (oldName == trimmed) return true;  // no-op rename
    // Becomes a filename below — same rule as saveCurrentThemeAs() and
    // importThemeFromFile().
    QString why;
    if (!isValidThemeName(trimmed, &why)) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: refusing name"
                         << trimmed << "—" << why;
        return false;
    }
    if (isReadOnlyTheme(oldName)) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: refusing to rename "
                            "read-only theme" << oldName;
        return false;
    }
    if (isBuiltInTheme(trimmed) || m_themePaths.contains(trimmed)) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: target already exists"
                         << trimmed;
        return false;
    }
    const auto it = m_themePaths.constFind(oldName);
    if (it == m_themePaths.constEnd()) return false;
    const QString oldPath = it.value();
    const QFileInfo fi(oldPath);
    const QString newPath = fi.absolutePath()
                            + QLatin1Char('/') + trimmed + QStringLiteral(".json");

    // The theme name is stored inside the JSON too — round-trip the file
    // through QJsonDocument so the on-disk "name" field matches the new
    // filename (otherwise the editor's "Editing: …" header would lie).
    QFile f(oldPath);
    if (!f.open(QIODevice::ReadOnly)) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: cannot read"
                         << oldPath << f.errorString();
        return false;
    }
    QJsonParseError perr;
    auto doc = QJsonDocument::fromJson(f.readAll(), &perr);
    f.close();
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: parse error"
                         << perr.errorString();
        return false;
    }
    QJsonObject root = doc.object();
    root.insert("name", trimmed);
    doc.setObject(root);

    QFile out(newPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qCWarning(lcGui) << "ThemeManager::renameTheme: cannot write"
                         << newPath << out.errorString();
        return false;
    }
    out.write(doc.toJson(QJsonDocument::Indented));
    out.close();

    QFile::remove(oldPath);
    m_themePaths.remove(oldName);
    m_themePaths.insert(trimmed, newPath);

    if (m_activeTheme == oldName) {
        m_activeTheme = trimmed;
        AppSettings::instance().setValue("ActiveTheme", trimmed);
        AppSettings::instance().save();
        emit themeChanged();
    }
    return true;
}

QJsonObject ThemeManager::scopeToJson(const ThemeScope* scope) const
{
    // Per-scope shape: { "tokens": {...}, "scopes": {<child>: ...} }.
    // Either / both may be omitted when empty.  Tokens are written flat
    // (dotted keys) — the migration through scope tree doesn't try to
    // re-nest token keys back into the legacy bundled layout, both
    // because earlier deep-walk attempts at that hit prefix-conflict
    // bugs (color.accent vs. color.accent.bright) and because the
    // editor never reads the file in nested form.
    const int gradMetaId = qMetaTypeId<ThemeGradient>();
    const int fontMetaId = qMetaTypeId<ThemeFont>();
    QJsonObject result;
    if (!scope->tokens.isEmpty()) {
        QJsonObject toks;
        for (auto it = scope->tokens.constBegin(); it != scope->tokens.constEnd(); ++it) {
            const QVariant& v = it.value();
            const int ut = v.userType();
            QJsonValue leaf;
            if (ut == QMetaType::QString)      leaf = v.toString();
            else if (ut == QMetaType::Int)     leaf = v.toInt();
            else if (ut == QMetaType::Double)  leaf = v.toDouble();
            else if (ut == QMetaType::Bool)    leaf = v.toBool();
            else if (ut == gradMetaId) {
                leaf = gradientToJson(v.value<ThemeGradient>());
            }
            else if (ut == fontMetaId) {
                const ThemeFont f = v.value<ThemeFont>();
                QJsonObject fj;
                fj.insert("family", f.family);
                if (f.size > 0)       fj.insert("size",  f.size);
                if (f.color.isValid()) fj.insert("color", colorToTokenString(f.color));
                leaf = fj;
            }
            else {
                qCWarning(lcGui) << "ThemeManager::scopeToJson: skipping token"
                                 << it.key() << "with unsupported metatype" << ut;
                continue;
            }
            toks.insert(it.key(), leaf);
        }
        result.insert("tokens", toks);
    }
    if (!scope->children.empty()) {
        QJsonObject scopesObj;
        for (auto& kv : scope->children) {
            scopesObj.insert(kv.first, scopeToJson(kv.second.get()));
        }
        result.insert("scopes", scopesObj);
    }
    return result;
}

QJsonObject ThemeManager::themeDocumentJson(const QString& themeName,
                                            const QString& description) const
{
    // The one place a theme document is assembled; save and export both use it,
    // so exports include `primitives` that scope `{color.red.500}` aliases point
    // into. v2 schema: primitives map + nested scope tree; v1 themes upgrade on
    // first save.
    QJsonObject primitives;
    const int gradMetaId = qMetaTypeId<ThemeGradient>();
    for (auto it = m_primitives.constBegin(); it != m_primitives.constEnd(); ++it) {
        const QVariant& v = it.value();
        const int ut = v.userType();
        if (ut == QMetaType::QString)      primitives.insert(it.key(), v.toString());
        else if (ut == QMetaType::Int)     primitives.insert(it.key(), v.toInt());
        else if (ut == QMetaType::Double)  primitives.insert(it.key(), v.toDouble());
        else if (ut == QMetaType::Bool)    primitives.insert(it.key(), v.toBool());
        else if (ut == gradMetaId) {
            // Literally the same writer the scope tokens use — this used to
            // be a separate copy that omitted `center` and `radius`, so a
            // radial gradient in the palette round-tripped to the defaults.
            primitives.insert(it.key(), gradientToJson(v.value<ThemeGradient>()));
        }
    }

    QJsonObject scopes;
    scopes.insert(QStringLiteral("root"), scopeToJson(m_rootScope.get()));

    QJsonObject doc;
    doc.insert("schemaVersion", 2);
    doc.insert("name",          themeName);
    doc.insert("author",        QStringLiteral("AetherSDR user"));
    doc.insert("version",       QStringLiteral("1.0"));
    doc.insert("description",   description);
    // Recorded parentage: which bundled theme this one descends from, so
    // "Reset to default" restores the right base without having to guess from
    // the theme's own colours.  Additive within v2 — older builds ignore an
    // unknown key, and resolveThemeBase() falls back to luminance when it's
    // absent, which is every file written before this field existed.
    if (!m_activeThemeBase.isEmpty())
        doc.insert("baseTheme", m_activeThemeBase);
    if (!primitives.isEmpty()) doc.insert("primitives", primitives);
    doc.insert("scopes",        scopes);
    return doc;
}

bool ThemeManager::writeThemeFile(const QString& themeName, const QString& path)
{
    const QJsonObject doc = themeDocumentJson(
        themeName, QStringLiteral("Edited via the Theme Editor."));

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qCWarning(lcGui) << "ThemeManager::writeThemeFile failed to open"
                         << path << f.errorString();
        return false;
    }
    f.write(QJsonDocument(doc).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

bool ThemeManager::saveCurrentThemeAs(const QString& newThemeName)
{
    // Trim ONCE and use the trimmed name for everything below — the guard, the
    // filename, and the map key.  The old code trimmed only for the emptiness
    // test, so "My Theme " registered under a key with a trailing space and
    // wrote "My Theme .json"; Win32 strips trailing spaces from filenames, so
    // the key and the file on disk would disagree there.  renameTheme() has
    // always trimmed throughout; match it.
    const QString name = newThemeName.trimmed();
    // The name becomes a FILENAME below. importThemeFromFile() already refuses
    // path separators for exactly this reason ("sanitise so we can't
    // path-traverse via a malicious name field"), but this entry point — the
    // editor's Save As, where the operator types the name — did not, so a name
    // containing a separator wrote outside the themes directory. Same rule,
    // applied consistently.
    QString why;
    if (!isValidThemeName(name, &why)) {
        qCWarning(lcGui) << "ThemeManager::saveCurrentThemeAs: refusing name"
                         << newThemeName << "—" << why;
        return false;
    }
    if (isReadOnlyTheme(name)) {
        qCWarning(lcGui) << "ThemeManager::saveCurrentThemeAs: refusing reserved name"
                         << name;
        return false;
    }

    // Mirror scanAvailableThemes — GenericConfigLocation + "/AetherSDR"
    // keeps the saved theme alongside the existing user-dir layout
    // (singular path, not the double-nested AppConfigLocation form).
    const QString userDir = QStandardPaths::writableLocation(
                                QStandardPaths::GenericConfigLocation)
                            + QStringLiteral("/AetherSDR/themes");
    QDir().mkpath(userDir);
    const QString path = userDir + QLatin1Char('/')
                       + name + QStringLiteral(".json");
    if (!writeThemeFile(name, path)) return false;

    // Register the new theme in the path map so availableThemes() picks it
    // up immediately, then make it the active theme (loads cleanly from
    // the file we just wrote, so the on-disk shape doubles as a validation
    // check).
    //
    // m_activeThemeBase is deliberately carried across unchanged: a fork of
    // Default Light is still a descendant of Default Light, and that is exactly
    // the parentage writeThemeFile() just stamped into the new file.
    m_themePaths.insert(name, path);
    m_activeTheme = name;
    AppSettings::instance().setValue("ActiveTheme", name);
    AppSettings::instance().save();
    emit themeChanged();
    return true;
}

bool ThemeManager::exportThemeToFile(const QString& themeName,
                                     const QString& filePath,
                                     QString* errorMessage) const
{
    auto fail = [errorMessage](const QString& msg) {
        if (errorMessage) *errorMessage = msg;
        return false;
    };
    if (themeName.isEmpty()) return fail(QStringLiteral("Empty theme name."));
    if (filePath.isEmpty())  return fail(QStringLiteral("Empty file path."));

    // For the *active* theme, the live scope tree already holds the operator's
    // session edits — saveCurrentThemeAs serialises the same thing.  For any
    // other theme, re-read its on-disk JSON so we don't accidentally export the
    // active theme's tokens under a different name.
    QJsonObject doc;
    if (themeName == m_activeTheme) {
        // Export the same document the save path writes (themeDocumentJson): m_tokens
        // is only the root scope, and scoped tokens are `{color.red.500}` aliases that
        // need the `primitives` palette alongside them.
        doc = themeDocumentJson(themeName,
                                QStringLiteral("Exported via the Theme Editor."));
    } else {
        const auto pit = m_themePaths.constFind(themeName);
        if (pit == m_themePaths.constEnd())
            return fail(QStringLiteral("Theme \"%1\" is not registered.").arg(themeName));
        QString why;
        doc = readThemeDocument(pit.value(), &why);
        if (doc.isEmpty())
            return fail(why);
    }

    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(QStringLiteral("Cannot write file: %1").arg(f.errorString()));
    f.write(QJsonDocument(doc).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

bool ThemeManager::isImportableThemeFile(const QUrl& url)
{
    if (!url.isLocalFile()) {
        return false;
    }
    const QString suffix = QFileInfo(url.toLocalFile()).suffix().toLower();
    return suffix == QStringLiteral("aethertheme") || suffix == QStringLiteral("json");
}

bool ThemeManager::isInstallableThemeFile(const QUrl& url)
{
    static const QStringList kde{QStringLiteral("colors"), QStringLiteral("gz"),
                                 QStringLiteral("tgz"), QStringLiteral("xz"),
                                 QStringLiteral("txz"), QStringLiteral("tar"),
                                 QStringLiteral("zip")};
    return isImportableThemeFile(url)
        || (url.isLocalFile()
            && kde.contains(QFileInfo(url.toLocalFile()).suffix().toLower()));
}

QStringList ThemeManager::installTheme(const QString& filePath, QString* errorMessage)
{
    if (isImportableThemeFile(QUrl::fromLocalFile(filePath))) {
        const QString name = importThemeFromFile(filePath, errorMessage);
        return name.isEmpty() ? QStringList() : QStringList{name};
    }
    QString ignored;
    QString& error = errorMessage ? *errorMessage : ignored;
    const QList<KdeThemeFile> themes = readKdeThemeFile(filePath, &error);
    if (themes.isEmpty()) {
        return {};
    }
    QDir().mkpath(kdeThemesDir());
    QStringList installed;
    QStringList added;   // all of a download is installed, or none of it
    const auto undo = [this, &added] {
        for (const QString& name : std::as_const(added)) {
            QFile::remove(m_themePaths.take(name));
        }
    };
    for (const KdeThemeFile& theme : themes) {
        const QString wanted = installableName(theme.name);
        const QLatin1StringView suffix = theme.hasArtwork ? kStyleSuffix : kSchemeSuffix;
        QString name = wanted;
        QString path;
        bool present = false;
        for (int copy = 2;; ++copy) {
            path = kdeThemesDir() + QLatin1Char('/') + name + suffix;
            QFile existing(path);
            // Installing the same download again just applies it.
            present = m_themePaths.value(name) == path && existing.open(QIODevice::ReadOnly)
                && existing.readAll() == theme.source;
            if (present
                || (!m_themePaths.contains(resolveThemeAlias(name)) && !existing.exists())) {
                break;
            }
            name = QStringLiteral("%1 (%2)").arg(wanted).arg(copy);
        }
        if (!present) {
            QSaveFile out(path);
            const qint64 written =
                out.open(QIODevice::WriteOnly) ? out.write(theme.source) : -1;
            if (written != theme.source.size() || !out.commit()) {
                error = written >= 0 && written < theme.source.size()
                    ? tr("The theme could not be saved: only part of it was written. "
                         "The disk may be full.")
                    : tr("The theme could not be saved: %1").arg(out.errorString());
                undo();
                return {};
            }
            m_themePaths.insert(name, path);
            added.append(name);
        }
        installed.append(name);
    }
    if (!installed.isEmpty() && !setActiveTheme(installed.first())) {
        undo();
        error = tr("The theme could not be applied.");
        return {};
    }
    return installed;
}

QString ThemeManager::importThemeFromFile(const QString& filePath,
                                          QString* errorMessage)
{
    auto fail = [errorMessage](const QString& msg) -> QString {
        if (errorMessage) *errorMessage = msg;
        return QString();
    };
    if (filePath.isEmpty()) return fail(QStringLiteral("Empty file path."));

    QFile in(filePath);
    if (!in.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("Cannot open file: %1").arg(in.errorString()));
    QJsonParseError perr;
    const auto doc = QJsonDocument::fromJson(in.readAll(), &perr);
    in.close();
    if (perr.error != QJsonParseError::NoError || !doc.isObject())
        return fail(QStringLiteral("File is not a valid theme JSON: %1").arg(perr.errorString()));

    const QJsonObject root = doc.object();
    const int schemaVersion = root.value(QStringLiteral("schemaVersion")).toInt(0);
    if (schemaVersion <= 0)
        return fail(QStringLiteral("Missing or invalid schemaVersion — file may not be a theme."));
    if (schemaVersion > 2) {
        // Forward-compatible-ish: load anyway, but warn the operator.
        // Unknown tokens round-trip; missing tokens fall back to factory.
        //
        // The gate was `> 1`, which is stale: loadThemeFile() has read v2
        // natively since the scope-tree work, and both the save and export
        // paths now emit v2 — so every ordinary "export a theme, hand it to
        // another operator, import it" round trip logged "newer than this
        // build supports". v2 IS what this build writes.
        qCWarning(lcGui) << "ThemeManager::importThemeFromFile: schemaVersion"
                         << schemaVersion << "is newer than this build supports;"
                         << "loading anyway with unknown tokens preserved.";
    }

    // Pick a destination name: prefer the JSON's "name" field, fall back
    // to the file's basename.  Sanitise so we can't path-traverse via
    // a malicious name field — slashes get replaced with underscores.
    QString name = root.value(QStringLiteral("name")).toString().trimmed();
    if (name.isEmpty()) name = QFileInfo(filePath).completeBaseName();
    name.replace(QLatin1Char('/'),  QLatin1Char('_'));
    name.replace(QLatin1Char('\\'), QLatin1Char('_'));
    if (name.isEmpty()) return fail(QStringLiteral("Cannot derive a theme name from the file."));

    // Refuse to clobber a built-in theme by name — the user can't edit
    // those anyway and the resource-bundle copy shadows whatever lands
    // on disk, which would be confusing.
    if (isBuiltInTheme(name))
        return fail(QStringLiteral("\"%1\" matches a built-in theme name. "
                                   "Rename the file's \"name\" field or "
                                   "rename the file itself.").arg(name));

    const QString userDir = QStandardPaths::writableLocation(
                                QStandardPaths::GenericConfigLocation)
                            + QStringLiteral("/AetherSDR/themes");
    QDir().mkpath(userDir);
    const QString destPath = userDir + QLatin1Char('/')
                           + name + QStringLiteral(".json");

    // If a same-named user theme already exists, append a numeric suffix
    // instead of overwriting — operators sharing themes shouldn't have
    // to be paranoid about collisions destroying their existing work.
    QString finalName = name;
    QString finalPath = destPath;
    int suffix = 2;
    while (QFile::exists(finalPath) || isReadOnlyTheme(finalName)) {
        finalName = QStringLiteral("%1 (%2)").arg(name).arg(suffix++);
        finalPath = userDir + QLatin1Char('/')
                  + finalName + QStringLiteral(".json");
        if (suffix > 99) return fail(QStringLiteral("Too many collisions on name \"%1\".").arg(name));
    }

    // Rewrite "name" so the destination JSON matches its on-disk filename
    // (otherwise the editor's "Editing: …" header would show the file's
    // original name even after we suffixed it).
    QJsonObject patched = root;
    patched.insert("name", finalName);
    QFile out(finalPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(QStringLiteral("Cannot write destination: %1").arg(out.errorString()));
    out.write(QJsonDocument(patched).toJson(QJsonDocument::Indented));
    out.close();

    m_themePaths.insert(finalName, finalPath);
    if (!setActiveTheme(finalName)) {
        return fail(QStringLiteral("Imported file at %1 but failed to apply it.")
                        .arg(finalPath));
    }
    return finalName;
}

QColor ThemeManager::color(const QString& token) const
{
    // Route through lookupRaw so `{primitive.key}` aliases stored in
    // semantic tokens resolve through the primitives map.  Passing ""
    // for the path reads root scope, matching legacy bare-token
    // behaviour exactly when no aliases are in play.
    const QVariant v = lookupRaw(QString(), token);
    if (!v.isValid()) {
        qCWarning(lcGui) << "ThemeManager: missing color token" << token;
        return QColor(Qt::transparent);
    }
    if (v.userType() == qMetaTypeId<ThemeGradient>()) {
        const auto g = v.value<ThemeGradient>();
        if (!g.stops.isEmpty()) return g.stops.first().color;
        return QColor(Qt::transparent);
    }
    return QColor(v.toString());
}

QBrush ThemeManager::brush(const QString& token, const QRect& bounds) const
{
    return brushAt(QString(), token, bounds);
}

QBrush ThemeManager::brushAt(const QString& path, const QString& token, const QRect& bounds) const
{
    const QVariant val = lookupRaw(path, token);
    if (!val.isValid()) {
        qCWarning(lcGui) << "ThemeManager: missing brush token" << token;
        return QBrush(Qt::transparent);
    }
    if (val.userType() != qMetaTypeId<ThemeGradient>()) {
        // Scalar — wrap the colour into a solid brush.
        return QBrush(QColor(val.toString()));
    }
    const auto g = val.value<ThemeGradient>();
    if (g.type == ThemeGradient::Linear) {
        qreal nx1, ny1, nx2, ny2;
        linearAngleToEndpoints(g.angle, nx1, ny1, nx2, ny2);
        QPointF start, end;
        if (bounds.isValid()) {
            // Map normalised endpoints onto the requested rect.
            start = QPointF(bounds.x() + bounds.width()  * nx1,
                            bounds.y() + bounds.height() * ny1);
            end   = QPointF(bounds.x() + bounds.width()  * nx2,
                            bounds.y() + bounds.height() * ny2);
        } else {
            // Default to ObjectBoundingMode (0-1 normalised) — useful when
            // the caller intends to assign the brush via QPalette and let
            // Qt scale it to the widget at paint time.
            start = QPointF(nx1, ny1);
            end   = QPointF(nx2, ny2);
        }
        QLinearGradient lg(start, end);
        if (!bounds.isValid()) {
            lg.setCoordinateMode(QGradient::ObjectBoundingMode);
        }
        for (const auto& s : g.stops) lg.setColorAt(s.at, s.color);
        return QBrush(lg);
    }
    // Radial.
    QPointF center;
    qreal radius;
    if (bounds.isValid()) {
        center = QPointF(bounds.x() + bounds.width()  * g.center.x(),
                         bounds.y() + bounds.height() * g.center.y());
        radius = std::min(bounds.width(), bounds.height()) * g.radius;
    } else {
        center = g.center;
        radius = g.radius;
    }
    QRadialGradient rg(center, radius);
    if (!bounds.isValid()) {
        rg.setCoordinateMode(QGradient::ObjectBoundingMode);
    }
    for (const auto& s : g.stops) rg.setColorAt(s.at, s.color);
    return QBrush(rg);
}

QString ThemeManager::cssFragment(const QString& token) const
{
    return cssFragmentAt(QString(), token);
}

QFont ThemeManager::font(const QString& token) const
{
    // Compound-token fast path — if the operator passed a font.family.*
    // (or any token that resolved to a ThemeFont), assemble directly
    // from its family + embedded size.  Falls back to the legacy
    // composition (font.family.ui family + sizing(token)) for callers
    // that pass a font.size.* token name.
    const QVariant v = lookupRaw(QString(), token);
    if (v.userType() == qMetaTypeId<ThemeFont>()) {
        const ThemeFont tf = v.value<ThemeFont>();
        QFont qf(tf.family);
        if (tf.size > 0) qf.setPointSize(tf.size);
        return qf;
    }
    QFont f;
    const QString family = value("font.family.ui");
    if (!family.isEmpty()) f.setFamily(family);
    f.setPointSize(sizing(token));
    return f;
}

int ThemeManager::sizing(const QString& token) const
{
    const QVariant val = lookupRaw(QString(), token);
    if (val.isValid()) {
        bool ok = false;
        const int v = val.toInt(&ok);
        if (ok) return v;
        return static_cast<int>(val.toDouble());
    }
    // Virtual font.size.<role> fallback into font.family.<role>'s
    // embedded size, mirroring the cssFragment path.  Paint code that
    // composes a QFont sized off a per-role compound thus reads the
    // same number QSS templates do.
    if (token.startsWith(QStringLiteral("font.size."))) {
        const QString role = token.mid(QStringLiteral("font.size.").size());
        const QVariant compound = lookupRaw(QString(),
                                            QStringLiteral("font.family.") + role);
        if (compound.userType() == qMetaTypeId<ThemeFont>()) {
            const int sz = compound.value<ThemeFont>().size;
            if (sz > 0) return sz;
        }
    }
    qCWarning(lcGui) << "ThemeManager: missing sizing token" << token;
    return 0;
}

QString ThemeManager::value(const QString& token) const
{
    const QVariant v = lookupRaw(QString(), token);
    if (!v.isValid()) return QString();
    if (v.userType() == qMetaTypeId<ThemeGradient>()) return QString();
    // Compound font tokens transparently downgrade to their family
    // string so the ~35 sites that read `tm.value("font.family.ui")`
    // keep working after the v1-string → v2-compound migration.
    if (v.userType() == qMetaTypeId<ThemeFont>()) {
        return v.value<ThemeFont>().family;
    }
    return v.toString();
}

ThemeFont ThemeManager::fontToken(const QString& token) const
{
    return fontTokenAt(QString(), token);
}

ThemeFont ThemeManager::fontTokenAt(const QString& containerPath,
                                    const QString& token) const
{
    const QVariant v = lookupRaw(containerPath, token);
    if (v.userType() == qMetaTypeId<ThemeFont>()) return v.value<ThemeFont>();
    // Legacy v1 path: bare family string with no embedded size / color.
    ThemeFont f;
    f.family = v.toString();
    return f;
}

void ThemeManager::setFontToken(const QString& token, const ThemeFont& f)
{
    setFontToken(QString(), token, f);
}

void ThemeManager::setFontToken(const QString& containerPath,
                                const QString& token, const ThemeFont& f)
{
    ThemeScope* scope = containerPath.isEmpty()
                            ? m_rootScope.get()
                            : scopeOrCreate(containerPath);
    if (!scope) return;
    scope->tokens.insert(token, QVariant::fromValue(f));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

QString ThemeManager::resolve(const QString& stylesheetTemplate) const
{
    return resolveFor(nullptr, stylesheetTemplate);
}

QString ThemeManager::resolveFor(const QWidget* widget,
                                 const QString& stylesheetTemplate) const
{
    // Replace every {{token.name}} with the token's stylesheet fragment.
    // When `widget` is non-null the token is resolved through its
    // container chain (containerPathFor → scope tree walk).  When null
    // (legacy resolve() callers) lookups go straight to root scope.
    static const QRegularExpression kRe(QStringLiteral(R"(\{\{([^}]+)\}\})"));
    QString out = m_sheetFilter ? m_sheetFilter(widget, stylesheetTemplate) : stylesheetTemplate;
    QRegularExpressionMatchIterator it = kRe.globalMatch(out);
    int offset = 0;
    QString path;   // found once, and only for a sheet that names a fallback
    const auto literal = [](const QString& s) {
        return s.startsWith(QLatin1Char('#')) || s.startsWith(QLatin1String("palette("))
            || (!s.isEmpty() && s.front().isDigit());
    };
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString token = m.captured(1).trimmed();
        // {{a|b}}: `b` where no theme scope of this widget defines `a`, and so on
        // for {{a|b|c}}. The last is a token, a hex color or number an older sheet
        // had, or a role of the widget's palette.
        const qsizetype bar = token.indexOf(QLatin1Char('|'));
        QString name = token;
        if (bar >= 0) {
            if (widget && path.isEmpty()) {
                path = containerPathFor(widget);
            }
            const QStringList names = token.split(QLatin1Char('|'));
            const auto defined = std::find_if(names.cbegin(), names.cend() - 1, [&](const QString& one) {
                return lookupRaw(path, one.trimmed()).isValid();
            });
            name = defined->trimmed();
        }
        const auto fragment = [&](const QString& value) {
            return bar >= 0 && literal(value) ? value
                : widget ? cssFragment(widget, value) : cssFragment(value);
        };
        QString val = fragment(name);
        if (bar >= 0 && val.isEmpty()) {   // defined, but not a usable value
            name = token.section(QLatin1Char('|'), -1).trimmed();
            val = fragment(name);
        }
        out.replace(m.capturedStart(0) + offset,
                    m.capturedLength(0),
                    val);
        offset += (val.length() - m.capturedLength(0));
    }
    return out;
}

QStringList ThemeManager::extractReferencedTokens(const QString& stylesheetTemplate)
{
    static const QRegularExpression kRe(QStringLiteral(R"(\{\{([^}]+)\}\})"));
    QStringList tokens;
    QRegularExpressionMatchIterator it = kRe.globalMatch(stylesheetTemplate);
    while (it.hasNext()) {
        const QStringList names = it.next().captured(1).split(QLatin1Char('|'));
        for (const QString& name : names) {
            const QString token = name.trimmed();
            if (!token.isEmpty() && !token.startsWith(QLatin1Char('#')) && !token.front().isDigit()
                && !token.startsWith(QLatin1String("palette(")) && !tokens.contains(token)) {
                tokens.append(token);
            }
        }
    }
    return tokens;
}

QString ThemeManager::TrackedWidget::effectiveTemplate(const QWidget* widget) const
{
    if (foregroundToken.isEmpty()) {
        return stylesheetTemplate;
    }
    QString base = stylesheetTemplate;
    static const QRegularExpression tokenPlaceholder(QStringLiteral("\\{\\{[^{}]*\\}\\}"));
    QString structure = base;
    structure.replace(tokenPlaceholder, QStringLiteral("token"));
    // Token placeholders are not rule braces in declaration-only sheets.
    if (!base.isEmpty() && !structure.contains(QLatin1Char('{'))) {
        base = QStringLiteral("* { %1 }").arg(base);
    }
    const QString self = QStringLiteral("[aetherForegroundOwner=\"%1\"]")
        .arg(widget->property("aetherForegroundOwner").toString());
    QStringList selectors{QStringLiteral("*") + self};
    // Preserve specificity, including object IDs and checked/hover states.
    // Each overriding selector is restricted to this widget, not descendants;
    // subcontrols (arrows, indicators) keep their own token families.
    static const QRegularExpression rule(QStringLiteral("(?:^|})\\s*([^{}]+)\\{"));
    QString selectorSource = base;
    static const QRegularExpression comment(QStringLiteral("/\\*.*?\\*/"),
                                             QRegularExpression::DotMatchesEverythingOption);
    selectorSource.remove(comment);
    selectorSource.replace(tokenPlaceholder, QStringLiteral("token"));
    auto matches = rule.globalMatch(selectorSource);
    while (matches.hasNext()) {
        const QStringList originals = matches.next().captured(1).split(QLatin1Char(','));
        for (const QString& original : originals) {
            if (!original.contains(QStringLiteral("::"))) {
                selectors.append(original.trimmed() + self);
            }
        }
    }
    return base + QStringLiteral("\n%1 { color: {{%2}}; }")
        .arg(selectors.join(QStringLiteral(", ")), foregroundToken);
}

void ThemeManager::setWidgetForegroundToken(QWidget* widget, const QString& token)
{
    if (!widget) {
        return;
    }
    auto it = m_trackedWidgets.find(widget);
    if (it == m_trackedWidgets.end()) {
        if (token.isEmpty()) {
            return;  // Do not take ownership of an untouched active widget.
        }
        applyStyleSheet(widget, widget->styleSheet());
        it = m_trackedWidgets.find(widget);
    }
    if (it->foregroundToken == token) {
        return;
    }
    widget->setProperty("aetherForegroundOwner",
                        QString::number(reinterpret_cast<quintptr>(widget), 16));
    it->foregroundToken = token;
    const QString base = it->stylesheetTemplate;
    applyStyleSheet(widget, base);
}

void ThemeManager::applyStyleSheet(QWidget* widget, const QString& stylesheetTemplate)
{
    if (!widget) return;

    // Resolve and apply right away so the caller gets the same visual
    // result they'd have gotten from setStyleSheet(resolve(...)) — the
    // tracking is an additive side-effect, not a behaviour change.
    // Scope-aware resolve — the widget's container chain decides which
    // overrides apply.  Widgets with no declared ancestor fall through
    // to root scope, matching the historical flat behaviour.
    TrackedWidget ctx = m_trackedWidgets.value(widget);
    ctx.stylesheetTemplate = stylesheetTemplate;
    const QString combined = ctx.effectiveTemplate(widget);
    const QString resolved = resolveFor(widget, combined);

    // First-time registration: connect to destroyed() so the entry
    // disappears when the widget does, AND install ourselves as an
    // event filter so a later QEvent::ParentChange re-resolves the
    // template against the widget's now-correct scope chain.
    // (Widgets configured pre-reparent — common for helpers like
    // applyPrimarySliderStyle — would otherwise be stuck with their
    // resolved-at-no-parent root-scope QSS.)  Subsequent calls on
    // the same widget just overwrite the recorded template / token
    // list without re-installing.
    if (!m_trackedWidgets.contains(widget)) {
        connect(widget, &QObject::destroyed,
                this, &ThemeManager::onTrackedWidgetDestroyed);
        // Event filter cost: installEventFilter routes every event
        // delivered to `widget` through ThemeManager::eventFilter().
        // The handler early-outs on a single int compare for everything
        // that isn't QEvent::ParentChange, so per-event overhead is
        // negligible — but with N tracked widgets the cumulative
        // wakeups during high-frequency interaction (drag, paint
        // storms) is N×events.  If profiling ever flags this, gate the
        // install to "widgets that have no parent at apply time" since
        // those are the only ones that NEED the post-reparent fix.
        widget->installEventFilter(this);
    }
    // Remember what we actually pushed so eventFilter can tell "still ours"
    // from "somebody set their own sheet afterwards".
    ctx.appliedStylesheet  = resolved;
    ctx.tokens = extractReferencedTokens(combined);
    m_trackedWidgets.insert(widget, ctx);
    if (widget->styleSheet() != resolved) {
        widget->setStyleSheet(resolved);
    }
}

bool ThemeManager::eventFilter(QObject* watched, QEvent* event)
{
    // Re-resolve a tracked widget when its final parent chain may have changed.
    // ParentChange alone misses an untracked ANCESTOR being reparented (#4520):
    //
    //     stack = new QStackedWidget;    // no parent
    //     label = new QLabel;            // no parent
    //     applyStyleSheet(label, ...);   // resolves at ROOT — wrong scope
    //     stack->addWidget(label);       // ParentChange on the label; stack orphaned
    //     layout->addWidget(stack);      // ParentChange on the untracked stack only
    //
    // Show / ShowToParent catch that (the widget is in its final chain when first
    // shown; the #4520 test fails without them). Polish fires once and may be
    // spent too early, but reaches never-current QStackedWidget pages (e.g.
    // VfoWidget's m_freqEdit). ParentChange is the cheap direct case. Show fires
    // on every visibility toggle, so the no-op guard below keeps it cheap:
    // setStyleSheet() only runs when the resolved QSS changed.
    if (event->type() == QEvent::ParentChange
        || event->type() == QEvent::Polish
        || event->type() == QEvent::Show
        || event->type() == QEvent::ShowToParent) {
        QWidget* w = qobject_cast<QWidget*>(watched);
        if (w) {
            const auto it = m_trackedWidgets.constFind(w);
            if (it != m_trackedWidgets.constEnd()
                && !it.value().effectiveTemplate(w).isEmpty()
                // Registration through applyStyleSheet() does NOT mean the
                // widget is still wearing what we gave it.  The house pattern
                // "register a generic themed look, then overwrite it directly
                // with per-state colour" is everywhere — RxApplet's per-slice
                // badge colour, VfoWidget's split badge and RADE SNR label, the
                // status bar's TX indicator (which would otherwise repaint
                // itself TX-red while the radio is receiving).  Re-resolving
                // over one of those wipes real state, so only re-resolve while
                // the widget still carries exactly the QSS we last applied.
                && w->styleSheet() == it.value().appliedStylesheet) {
                const QString resolved =
                    resolveFor(w, it.value().effectiveTemplate(w));
                // No-op guard: Show + ShowToParent fire as a pair on every
                // show, so without this each toggle costs two full repolishes
                // per tracked widget for an identical result.
                if (resolved != it.value().appliedStylesheet) {
                    // Record BEFORE setStyleSheet: the repolish it triggers can
                    // re-enter arbitrary widget code that touches
                    // m_trackedWidgets, which would invalidate `it`.
                    m_trackedWidgets[w].appliedStylesheet = resolved;
                    w->setStyleSheet(resolved);
                }
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

void ThemeManager::clearWidgetTracking(QWidget* widget)
{
    if (!widget) return;
    if (m_trackedWidgets.remove(widget)) {
        QObject::disconnect(widget, &QObject::destroyed,
                            this, &ThemeManager::onTrackedWidgetDestroyed);
    }
}

void ThemeManager::declareWidgetTokens(QWidget* widget, const QStringList& tokens)
{
    if (!widget) return;

    // Hook the destroyed() signal exactly once per widget — same convention
    // as applyStyleSheet so the inspector reverse-map never holds a
    // dangling pointer.
    if (!m_trackedWidgets.contains(widget)) {
        connect(widget, &QObject::destroyed,
                this, &ThemeManager::onTrackedWidgetDestroyed);
    }
    // Preserve any regions previously declared for the widget — token
    // updates and region updates are independent facets.
    TrackedWidget ctx = m_trackedWidgets.value(widget);
    ctx.stylesheetTemplate.clear();
    ctx.tokens = tokens;
    m_trackedWidgets.insert(widget, ctx);
}

void ThemeManager::declareWidgetRegions(QWidget* widget,
                                        const QList<ThemeRegion>& regions)
{
    if (!widget) return;

    if (!m_trackedWidgets.contains(widget)) {
        connect(widget, &QObject::destroyed,
                this, &ThemeManager::onTrackedWidgetDestroyed);
    }
    TrackedWidget ctx = m_trackedWidgets.value(widget);
    ctx.regions = regions;
    // Mirror each region's token into the coarse token list so
    // tokensForWidget() (the fallback path) still returns sensible
    // results when the click point misses every hit-test.
    QStringList rt;
    for (const auto& r : regions) {
        if (!r.token.isEmpty() && !rt.contains(r.token))
            rt.append(r.token);
    }
    if (ctx.tokens.isEmpty()) ctx.tokens = rt;
    m_trackedWidgets.insert(widget, ctx);
}

QStringList ThemeManager::tokensAtPoint(const QWidget* widget,
                                       const QPoint& localPos) const
{
    if (!widget) return QStringList();
    const auto it = m_trackedWidgets.constFind(const_cast<QWidget*>(widget));
    if (it == m_trackedWidgets.constEnd()) return QStringList();

    const auto& ctx = it.value();
    QStringList hits;
    for (const auto& r : ctx.regions) {
        if (r.hitTest && r.hitTest(localPos) && !hits.contains(r.token)) {
            hits.append(r.token);
        }
    }
    if (!hits.isEmpty()) return hits;
    // No region claimed the point — fall back to the coarse token list
    // so the inspector still surfaces something useful for the widget.
    return ctx.tokens;
}

QStringList ThemeManager::tokensForWidget(const QWidget* widget) const
{
    // const_cast is safe — the QHash lookup doesn't mutate the widget,
    // we just need a non-const key to match the storage type used by
    // applyStyleSheet().
    const auto it = m_trackedWidgets.constFind(const_cast<QWidget*>(widget));
    if (it == m_trackedWidgets.constEnd()) return QStringList();
    return it.value().tokens;
}

void ThemeManager::onTrackedWidgetDestroyed(QObject* obj)
{
    // The sender is the QWidget being destroyed.  By the time the
    // destroyed() signal fires, ~QWidget has already run; obj is a
    // QObject* in its destruction phase — safe to use as a hash key
    // (we just need its address for lookup) but we can NOT call any
    // QWidget methods on it.
    m_trackedWidgets.remove(static_cast<QWidget*>(obj));
}

void ThemeManager::setArtworkHooks(std::function<void()> themeChanged, SheetFilter filter)
{
    m_artworkThemeChanged = std::move(themeChanged);
    m_sheetFilter = std::move(filter);
}

void ThemeManager::reapplyAllTrackedStyleSheets()
{
    if (m_artworkThemeChanged) {
        m_artworkThemeChanged();
    }
    // Snapshot the keys before iterating — re-applying a stylesheet can
    // trigger arbitrary widget code (lazy-builds, focus shifts, etc.)
    // that might in turn touch m_trackedWidgets.  Iterating a copy
    // avoids the QHash-mutation-during-iteration undefined behaviour.
    const auto widgets = m_trackedWidgets.keys();
    // Smart invalidation: when this re-apply is the consequence of a
    // single-token edit (setColor / setGradient / setSizing / setString),
    // m_currentEditToken is set and we skip every widget whose recorded
    // template doesn't reference that token.  For 500+ tracked widgets
    // and a typical token consumed by ~5–10 sites, this is a 50–100x
    // speedup over the full walk and is the difference between a
    // smooth picker drag and "every mouse move stalls the UI".
    // setActiveTheme leaves m_currentEditToken empty so the full theme
    // switch still touches every tracked stylesheet.
    const bool targeted = !m_currentEditToken.isEmpty();
    for (QWidget* w : widgets) {
        const auto it = m_trackedWidgets.constFind(w);
        if (it == m_trackedWidgets.constEnd()) continue;  // dropped mid-sweep
        // Paint-code widgets registered via declareWidgetTokens() have an
        // empty template — skip them so we don't wipe any stylesheet they
        // may have inherited from a parent / Theme.h helper.  They handle
        // theme changes by connecting to themeChanged themselves.
        const auto& ctx = it.value();
        if (ctx.effectiveTemplate(w).isEmpty()) continue;
        if (targeted && !ctx.tokens.contains(m_currentEditToken)) continue;
        // Scope-aware re-apply, same path as applyStyleSheet(). Unlike eventFilter
        // this re-applies unconditionally, even over a sheet a caller set directly (a
        // theme switch is explicit). Record appliedStylesheet so eventFilter's "still
        // ours" test stays meaningful, and before setStyleSheet(), which can re-enter
        // code that mutates m_trackedWidgets.
        const QString resolved = resolveFor(w, ctx.effectiveTemplate(w));
        m_trackedWidgets[w].appliedStylesheet = resolved;
        w->setStyleSheet(resolved);
    }
}

// ─────────────────────────────────────── scope-aware public API ─────────

QString ThemeManager::containerPathFor(const QWidget* widget) const
{
    // Walk the Qt parent chain looking for the nearest declared
    // themeContainer property.  An empty / missing property is treated
    // as "no declaration here" — the walk continues past it.  Returns
    // an empty string (== root scope) if no ancestor declares one.
    const QWidget* w = widget;
    while (w) {
        const QVariant prop = w->property("themeContainer");
        if (prop.isValid()) {
            const QString s = prop.toString();
            if (!s.isEmpty()) return s;
        }
        w = w->parentWidget();
    }
    return QString();
}

void ThemeManager::registerDeclaredContainer(const QString& containerPath)
{
    if (containerPath.isEmpty()) return;
    m_declaredContainers.insert(containerPath);
    // Ensure the scope exists in the tree even when no override is
    // present yet — keeps the path visible to the editor's tree
    // picker between theme loads.
    scopeOrCreate(containerPath);
}

QColor ThemeManager::colorAt(const QString& containerPath, const QString& token) const
{
    const QVariant v = lookupRaw(containerPath, token);
    if (!v.isValid()) return color(token);
    if (v.userType() == qMetaTypeId<ThemeGradient>()) {
        const ThemeGradient g = v.value<ThemeGradient>();
        return g.stops.isEmpty() ? QColor() : g.stops.first().color;
    }
    return QColor(v.toString());
}

int ThemeManager::sizingAt(const QString& containerPath, const QString& token) const
{
    const QVariant v = lookupRaw(containerPath, token);
    if (!v.isValid()) return sizing(token);
    bool ok = false;
    const int n = v.toInt(&ok);
    return ok ? n : sizing(token);
}

QString ThemeManager::valueAt(const QString& containerPath, const QString& token) const
{
    const QVariant v = lookupRaw(containerPath, token);
    if (!v.isValid()) return value(token);
    if (v.userType() == qMetaTypeId<ThemeGradient>()) return {};
    // Compound font tokens transparently downgrade to .family — same
    // contract as the bare `value(token)` overload.
    if (v.userType() == qMetaTypeId<ThemeFont>()) {
        return v.value<ThemeFont>().family;
    }
    return v.toString();
}

ThemeGradient ThemeManager::gradientAt(const QString& containerPath, const QString& token) const
{
    const QVariant v = lookupRaw(containerPath, token);
    if (v.userType() == qMetaTypeId<ThemeGradient>()) return v.value<ThemeGradient>();
    return gradient(token);
}

bool ThemeManager::isOverriddenAt(const QString& containerPath, const QString& token) const
{
    const ThemeScope* s = scopeForPath(containerPath);
    if (!s) return false;
    return s->tokens.constFind(token) != s->tokens.constEnd();
}

void ThemeManager::removeOverride(const QString& containerPath, const QString& token)
{
    ThemeScope* s = scopeForPath(containerPath);
    if (!s) return;
    // Root scope is the BASE — there's nothing for the token to
    // inherit FROM if we drop its root entry, so a "clear" there would
    // delete the value tree-wide rather than restore inheritance.
    // Reject root-scope clears defensively; the editor surface
    // already hides the menu for the root column.
    if (s == m_rootScope.get()) {
        qCWarning(lcGui) << "ThemeManager::removeOverride: refusing to drop"
                         << token << "from root scope (would delete it tree-wide)";
        return;
    }
    if (s->tokens.remove(token) == 0) return;  // nothing to drop
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

QStringList ThemeManager::containerPaths() const
{
    QStringList out;
    out.reserve(m_scopeByPath.size());
    std::function<void(const ThemeScope*)> walk = [&](const ThemeScope* s) {
        if (s == m_rootScope.get()) {
            out.append(QString());
        } else {
            out.append(s->path);
        }
        // Deterministic alphabetical order at each level.
        // std::map iterates in key order already — pass children
        // through directly.
        for (auto& kv : s->children) walk(kv.second.get());
    };
    walk(m_rootScope.get());
    return out;
}

QColor ThemeManager::color(const QWidget* widget, const QString& token) const
{
    const QVariant v = lookupRaw(containerPathFor(widget), token);
    if (!v.isValid()) {
        // Same fallback rules as the bare-token color() overload.
        return color(token);
    }
    if (v.userType() == qMetaTypeId<ThemeGradient>()) {
        const ThemeGradient g = v.value<ThemeGradient>();
        return g.stops.isEmpty() ? QColor() : g.stops.first().color;
    }
    return QColor(v.toString());
}

int ThemeManager::sizing(const QWidget* widget, const QString& token) const
{
    const QVariant v = lookupRaw(containerPathFor(widget), token);
    if (!v.isValid()) return sizing(token);
    bool ok = false;
    const int n = v.toInt(&ok);
    return ok ? n : sizing(token);
}

QFont ThemeManager::font(const QWidget* widget, const QString& token) const
{
    Q_UNUSED(widget);
    // Font tokens currently resolve as plain string family + a fixed
    // size in the bare-token overload.  Scope-aware font resolution
    // (where a container can override "font.family.ui" or
    // "font.size.normal") falls through to the legacy code path
    // unchanged until PR 4 starts populating container scopes.  The
    // widget-aware lookup wired through containerPathFor will still
    // pick up any overrides for tokens defined under nested scopes
    // when callers route through here.
    return font(token);
}

QString ThemeManager::value(const QWidget* widget, const QString& token) const
{
    const QVariant v = lookupRaw(containerPathFor(widget), token);
    if (!v.isValid()) return value(token);
    if (v.userType() == qMetaTypeId<ThemeGradient>()) return {};
    return v.toString();
}

QBrush ThemeManager::brush(const QWidget* widget, const QString& token,
                           const QRect& bounds) const
{
    return brushAt(containerPathFor(widget), token, bounds);
}

QString ThemeManager::cssFragment(const QWidget* widget, const QString& token) const
{
    return cssFragmentAt(containerPathFor(widget), token);
}

QString ThemeManager::cssFragmentAt(const QString& path, const QString& token) const
{
    const ThemeScope* scope = scopeForPath(path);
    if (!scope) {
        scope = m_rootScope.get();
    }
    bool invalid = false;
    for (; scope; scope = scope->parent) {
        const auto it = scope->tokens.constFind(token);
        if (it == scope->tokens.constEnd()) {
            continue;
        }
        const QString fragment = tokenCssFragment(token, resolveAlias(it.value()));
        if (!fragment.isEmpty()) {
            return fragment;
        }
        invalid = true;
        warnStylesheetToken(token, true);
    }

    // A font size can be embedded in the corresponding compound family.
    if (token.startsWith(QStringLiteral("font.size."))) {
        const QString role = token.mid(QStringLiteral("font.size.").size());
        const QVariant compound = lookupRaw(path, QStringLiteral("font.family.") + role);
        if (compound.userType() == qMetaTypeId<ThemeFont>()) {
            const int size = compound.value<ThemeFont>().size;
            if (size > 0) {
                return QString::number(size);
            }
        }
    }
    if (invalid) {
        ensureFactoryLoaded();
        return tokenCssFragment(token, m_factoryTokens.value(token));
    }
    warnStylesheetToken(token, false);
    return {};
}

void ThemeManager::warnStylesheetToken(const QString& token, bool invalid) const
{
    QMutexLocker lock(&m_stylesheetTokenMutex);
    if (!m_warnedStylesheetTokens.contains(token)) {
        m_warnedStylesheetTokens.insert(token);
        qCWarning(lcGui) << (invalid ? "ThemeManager: ignoring invalid stylesheet token"
                                    : "ThemeManager: stylesheet references unknown token")
                         << token;
    }
}

ThemeGradient ThemeManager::gradient(const QWidget* widget, const QString& token) const
{
    const QVariant v = lookupRaw(containerPathFor(widget), token);
    if (v.userType() == qMetaTypeId<ThemeGradient>()) return v.value<ThemeGradient>();
    return gradient(token);
}

void ThemeManager::setColor(const QString& containerPath, const QString& token, const QColor& color)
{
    if (!color.isValid()) return;
    if (containerPath.isEmpty()) {
        setColor(token, color);  // route through the root-scope overload
        return;
    }
    const QString hex = colorToTokenString(color);
    ThemeScope* scope = scopeOrCreate(containerPath);
    const auto it = scope->tokens.constFind(token);
    if (it != scope->tokens.constEnd() && it.value().toString() == hex) return;
    scope->tokens.insert(token, QVariant(hex));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

void ThemeManager::setSizing(const QString& containerPath, const QString& token, int v)
{
    if (containerPath.isEmpty()) { setSizing(token, v); return; }
    ThemeScope* scope = scopeOrCreate(containerPath);
    const auto it = scope->tokens.constFind(token);
    if (it != scope->tokens.constEnd() && it.value().toInt() == v) return;
    scope->tokens.insert(token, QVariant(v));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

void ThemeManager::setGradient(const QString& containerPath, const QString& token, const ThemeGradient& g)
{
    if (containerPath.isEmpty()) { setGradient(token, g); return; }
    ThemeScope* scope = scopeOrCreate(containerPath);
    scope->tokens.insert(token, QVariant::fromValue(g));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

void ThemeManager::setString(const QString& containerPath, const QString& token, const QString& v)
{
    if (containerPath.isEmpty()) { setString(token, v); return; }
    ThemeScope* scope = scopeOrCreate(containerPath);
    const auto it = scope->tokens.constFind(token);
    if (it != scope->tokens.constEnd()
        && it.value().userType() == QMetaType::QString
        && it.value().toString() == v) {
        return;
    }
    scope->tokens.insert(token, QVariant(v));
    m_currentEditToken = token;
    emit themeChanged();
    m_currentEditToken.clear();
    saveActiveTheme();
}

namespace theme {
void setContainer(QWidget* widget, const QString& containerPath)
{
    if (!widget) return;
    widget->setProperty("themeContainer", containerPath);
    // Register the declared path with ThemeManager so it stays visible
    // in the editor's container tree even when no override has been
    // written to that scope yet.
    if (!containerPath.isEmpty()) {
        ThemeManager::instance().registerDeclaredContainer(containerPath);
    }
}

QString containerOf(const QWidget* widget)
{
    if (!widget) return {};
    return widget->property("themeContainer").toString();
}
} // namespace theme

} // namespace AetherSDR
