#include "PanLayoutDialog.h"
#include "CanonIndicators.h"
#include "GlassKeys.h"
#include "GlassGround.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QPushButton>
#include <QLabel>
#include <QPainter>
#include <QRect>
#include <QSize>
#include "core/ThemeManager.h"

namespace AetherSDR {

// ── Layout definitions ───────────────────────────────────────────────────────

static const QVector<PanLayout> kAllLayouts = {
    {"2v",  "A / B",       2, {{1}, {1}}},
    {"2h",  "A | B",       2, {{1, 1}}},
    {"2h1", "A|B / C",     3, {{1, 1}, {1}}},
    {"12h", "A / B|C",     3, {{1}, {1, 1}}},
    {"3v",  "A / B / C",   3, {{1}, {1}, {1}}},
    {"2x2", "A|B / C|D",   4, {{1, 1}, {1, 1}}},
    {"4v",  "A/B/C/D",     4, {{1}, {1}, {1}, {1}}},
    {"3h2", "A|B|C / D|E", 5, {{1, 1, 1}, {1, 1}}},
    {"2x3", "A|B / C|D / E|F", 6, {{1, 1}, {1, 1}, {1, 1}}},
    {"4h3", "A|B|C|D / E|F|G", 7, {{1, 1, 1, 1}, {1, 1, 1}}},
    {"2x4", "A|B / C|D / E|F / G|H", 8, {{1, 1}, {1, 1}, {1, 1}, {1, 1}}},
    {"1",   "Single",      1, {{1}}},
};

// Letters for each cell in order
static const char kLetters[] = "ABCDEFGH";

// ── Thumbnail widget ─────────────────────────────────────────────────────────

class LayoutThumbnail : public QWidget {
public:
    LayoutThumbnail(const PanLayout& layout, bool isCurrent, bool enabled,
                    QWidget* parent = nullptr)
        : QWidget(parent), m_layout(layout), m_current(isCurrent), m_enabled(enabled)
    {
        setFixedSize(120, 90);
        setCursor(enabled ? Qt::PointingHandCursor : Qt::ForbiddenCursor);
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);

        const int pad = 4;
        const int w = width() - pad * 2;
        const int h = height() - pad * 2;
        const int gap = 3;

        const bool glass = GlassGround::active(this);
        auto& tm = ThemeManager::instance();

        // Background
        QColor bg = m_current ? QColor(0x00, 0x60, 0x7a) : QColor(0x1a, 0x2a, 0x3a);
        if (!m_enabled) bg = QColor(0x10, 0x10, 0x18);
        if (!glass) { p.fillRect(rect(), bg); }

        // Border
        QColor border = m_current ? QColor(0x00, 0xb4, 0xd8) : QColor(0x30, 0x40, 0x50);
        if (!m_enabled) border = QColor(0x20, 0x20, 0x30);
        if (glass) {
            border = tm.color(this, m_current ? QStringLiteral("color.canon.cyan")
                                              : QStringLiteral("color.canon.line"));
        }
        p.setPen(QPen(border, m_current ? 2 : 1));
        p.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 4, 4);

        // Draw cells
        const auto& rows = m_layout.rows;
        const int totalRows = rows.size();
        const int rowH = (h - gap * (totalRows - 1)) / totalRows;

        QColor cellColor = m_enabled ? QColor(0x2a, 0x5a, 0x8a) : QColor(0x1a, 0x1a, 0x2a);
        QColor textColor = m_enabled ? QColor(0xc8, 0xd8, 0xe8) : QColor(0x40, 0x40, 0x50);

        if (glass) {
            textColor = tm.color(this, !m_enabled ? QStringLiteral("color.control.unavailable")
                                     : m_current ? QStringLiteral("color.canon.keyOnInk")
                                                 : QStringLiteral("color.canon.ink"));
        }

        int letterIdx = 0;
        for (int r = 0; r < totalRows; ++r) {
            const int cols = rows[r].size();
            const int colW = (w - gap * (cols - 1)) / cols;
            const int y = pad + r * (rowH + gap);

            for (int c = 0; c < cols; ++c) {
                const int x = pad + c * (colW + gap);
                QRect cellRect(x, y, colW, rowH);

                p.setPen(Qt::NoPen);
                p.setBrush(cellColor);
                if (glass) {
                    p.setPen(QPen(tm.color(this, m_enabled ? QStringLiteral("color.canon.lineHi")
                                                           : QStringLiteral("color.control.unavailable")), 1));
                    p.setBrush(!m_enabled ? QBrush(Qt::NoBrush)
                                          : tm.brush(this, m_current ? QStringLiteral("color.canon.keyOn")
                                                                     : QStringLiteral("color.canon.key"), cellRect));
                }
                p.drawRoundedRect(cellRect, 3, 3);

                // Letter label
                p.setPen(textColor);
                p.setFont(QFont("sans-serif", 14, QFont::Bold));
                if (letterIdx < 8)
                    p.drawText(cellRect, Qt::AlignCenter,
                               QString(QChar(kLetters[letterIdx++])));
            }
        }
    }

private:
    PanLayout m_layout;
    bool m_current;
    bool m_enabled;
};

// ── Dialog ───────────────────────────────────────────────────────────────────

PanLayoutDialog::PanLayoutDialog(int maxPans, const QString& currentLayout,
                                 QWidget* parent)
    : PersistentDialog("Panadapter Layout", /*geomKey*/ QString(), parent)
{
    theme::setContainer(this, QStringLiteral("dialog/panLayout"));
    AetherSDR::ThemeManager::instance().applyStyleSheet(this, "QDialog { background: {{color.canon.glass.clear|color.background.0}}; }"
                  "QLabel { color: {{color.text.primary}}; }");
    // Fixed body width keeps the 3-column thumbnail grid centred; the height is
    // left to the layout so the Cancel button always sits below the grid rather
    // than being clipped up over the bottom thumbnail row when the grid is tall.
    // Modal dialog; no geometry persist.
    bodyWidget()->setFixedWidth(560);
    buildUI(maxPans, currentLayout);
}

void PanLayoutDialog::buildUI(int maxPans, const QString& currentLayout)
{
    auto* vbox = new QVBoxLayout(bodyWidget());
    vbox->setSpacing(8);

    auto* title = new QLabel("Choose panadapter layout:");
    AetherSDR::ThemeManager::instance().applyStyleSheet(title, "QLabel { color: {{color.text.secondary}}; font-size: 13px; font-weight: bold; }");
    title->setAlignment(Qt::AlignCenter);
    vbox->addWidget(title);

    auto* grid = new QGridLayout;
    grid->setSpacing(8);

    int col = 0, row = 0;
    const int maxCols = 3;

    for (const auto& layout : kAllLayouts) {
        bool enabled = layout.panCount <= maxPans;
        bool isCurrent = layout.id == currentLayout;

        auto* thumb = new LayoutThumbnail(layout, isCurrent, enabled);

        auto* btn = new QPushButton;
        btn->setFixedSize(130, 115);
        AetherSDR::ThemeManager::instance().applyStyleSheet(btn, "QPushButton { background: transparent; border: none; }"
            "QPushButton:hover { background: rgba(0, 180, 216, 30); "
            "border: 1px solid {{color.accent}}; border-radius: 4px; }");

        auto* btnLayout = new QVBoxLayout(btn);
        btnLayout->setContentsMargins(4, 4, 4, 2);
        btnLayout->setSpacing(2);
        btnLayout->addWidget(thumb, 0, Qt::AlignCenter);

        auto* label = new QLabel(QString("%1 (%2 pan%3)")
            .arg(layout.label)
            .arg(layout.panCount)
            .arg(layout.panCount > 1 ? "s" : ""));
        label->setAlignment(Qt::AlignCenter);
        const auto styleCaption = [this, label, enabled] {
            const bool glass = GlassGround::active(this);
            const QString ink = glass
                ? (enabled ? QStringLiteral("{{color.canon.muted}}") : QStringLiteral("{{color.control.unavailable}}"))
                : (enabled ? QStringLiteral("{{color.status.value|#8aa8c0}}")
                           : QStringLiteral("{{color.status.unavailable|#404050}}"));
            label->setStyleSheet(ThemeManager::instance().resolveFor(this,
                QStringLiteral("QLabel { color: %1; font-size: 10px; }").arg(ink)));
        };
        styleCaption();
        connect(&ThemeManager::instance(), &ThemeManager::themeChanged, label, styleCaption);
        btnLayout->addWidget(label);

        btn->setEnabled(enabled);

        QString layoutId = layout.id;
        connect(btn, &QPushButton::clicked, this, [this, layoutId]() {
            m_selected = layoutId;
            accept();
        });

        grid->addWidget(btn, row, col);
        if (++col >= maxCols) { col = 0; ++row; }
    }

    vbox->addLayout(grid);

    auto* cancelBtn = new QPushButton("Cancel");
    cancelBtn->setFixedWidth(80);
    applyCanonSheet(cancelBtn, [] {
        return keySheet(QStringLiteral("QPushButton { background: {{color.canon.key|color.background.2}}; border: 1px solid {{color.background.2}}; "
        "border-radius: {{sizing.key.radius|3}}px; font-weight: {{style.keyWeight|400}}; color: {{color.text.primary}}; font-size: 11px; padding: 4px; }"
        "QPushButton:hover { background: {{color.canon.key|color.background.1}}; }"), 11, QStringLiteral("4px"));
    });
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    vbox->addWidget(cancelBtn, 0, Qt::AlignCenter);
}

} // namespace AetherSDR
