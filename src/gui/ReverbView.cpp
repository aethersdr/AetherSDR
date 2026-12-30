#include "ReverbView.h"

#include <QLinearGradient>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace AetherSDR {

using namespace stagelight;

namespace {

constexpr double kHopS = ReverbLive::kHopMs / 1000.0;
constexpr float kSilentDb = -120.0f;
constexpr float kVoiceDb = -50.0f;       // quieter is a pause, not a voice
constexpr double kDarkDb = -66.0;        // a wall without light
constexpr double kLitDb = -22.0;         // and with all of it
constexpr double kHalfwayS = 0.35;       // drawn at half the size of the opening
constexpr double kWallGap = 3.0;         // px; closer echoes share a wall
constexpr double kEndDb = 60.0;          // what Decay counts to
constexpr double kNumeralWidth = 104.0;
constexpr double kMemory = 0.995;        // per hop: one second
constexpr qint64 kFlowHoldMs = 300;

double lightOf(double db)
{
    return std::clamp((db - kDarkDb) / (kLitDb - kDarkDb), 0.0, 1.0);
}

}  // namespace

ReverbView::ReverbView(QWidget* parent)
    : StageView(parent)
{
    m_voice.fill(kSilentDb);
    setAccessibleName(tr("Your voice in the room"));
    setToolTip(tr("A look into the room: your voice starts at the opening and travels inward, wall "
                  "by wall, until it has faded. The times on the floor say how long after you "
                  "spoke."));
}

void ReverbView::setReverb(ClientReverb* reverb)
{
    m_reverb = reverb;
    settle();
    takeSettingsChange();
    invalidateStill();
}

// ── Geometry ────────────────────────────────────────────────────────────

QRectF ReverbView::field() const
{
    return {1.0, kTopInset, width() - 2.0, std::max(1.0, height() - kTopInset - 1.0)};
}

QRectF ReverbView::room() const
{
    const QRectF f = field();
    return f.width() > 300.0 && f.height() > 60.0 ? f.adjusted(kNumeralWidth, 0.0, 0.0, 0.0) : f;
}

QRectF ReverbView::wallAt(double seconds) const
{
    const QRectF r = room();
    const double size = 1.0 / (1.0 + seconds / kHalfwayS);
    const QPointF deep(r.center().x(), r.top() + 0.44 * r.height());
    return {deep + (r.topLeft() - deep) * size, deep + (r.bottomRight() - deep) * size};
}

double ReverbView::endS() const
{
    return static_cast<double>(m_set.firstMs) / 1000.0 + static_cast<double>(m_set.decayS);
}

void ReverbView::placeWalls()
{
    m_walls.clear();
    const double spacing = static_cast<double>(m_set.spacingMs) / 1000.0;
    if (spacing <= 0.0) {
        return;
    }
    double last = room().bottom();
    for (double t = static_cast<double>(m_set.firstMs) / 1000.0; t < endS(); t += spacing) {
        const double floor = wallAt(t).bottom();
        if (last - floor >= kWallGap) {
            m_walls.push_back(t);
            last = floor;
        }
    }
}

void ReverbView::resizeEvent(QResizeEvent* event)
{
    StageView::resizeEvent(event);
    placeWalls();
    invalidateStill();
}

// ── Readings ────────────────────────────────────────────────────────────

void ReverbView::settle()
{
    m_voice.fill(kSilentDb);
    m_level = m_percent = 0.0f;
    m_steadyDb = kSilentDb;
    m_voiceSq = m_reverbSq = 0.0;
}

bool ReverbView::takeSettingsChange()
{
    const Settings now = m_reverb
        ? Settings{m_reverb->firstEchoMs(), m_reverb->echoSpacingMs(), m_reverb->decayS(),
                   m_reverb->damping(), m_reverb->mix()}
        : Settings{};
    if (now == m_set) {
        return false;
    }
    m_set = now;
    placeWalls();
    return true;
}

bool ReverbView::advance(qint64 nowMs)
{
    ReverbLive live;
    if (!m_reverb || !m_reverb->readLive(live)) {
        return false;
    }
    float voice = kSilentDb;
    if (live.hops != m_hops) {
        const quint32 missed = live.hops - m_hops;
        const quint32 fresh = std::min({missed, live.hops, quint32{ReverbLive::kHops}});
        const auto put = [this](float db) {
            m_newest = (m_newest + 1) % kHistory;
            m_voice[static_cast<std::size_t>(m_newest)] = db;
        };
        for (quint32 i = fresh; i < std::min(missed, quint32{kHistory}); ++i) {
            put(kSilentDb);  // nobody looked
        }
        for (quint32 i = live.hops - fresh; i != live.hops; ++i) {
            const ReverbLive::Hop& hop = live.recent[i % ReverbLive::kHops];
            put(hop.voiceDb);
            voice = std::max(voice, hop.voiceDb);
            if (hop.voiceDb > kVoiceDb) {
                m_voiceSq = kMemory * m_voiceSq + std::pow(10.0, 0.1 * static_cast<double>(hop.voiceDb));
                m_reverbSq = kMemory * m_reverbSq + std::pow(10.0, 0.1 * static_cast<double>(hop.reverbDb));
            }
        }
        if (m_voiceSq > 0.0) {
            m_percent = static_cast<float>(100.0 * std::sqrt(m_reverbSq / m_voiceSq));
        }
        m_hops = live.hops;
        m_flowMs = nowMs;
    } else if (nowMs - m_flowMs > kFlowHoldMs) {
        return false;
    } else {
        voice = voiceDb(0.0, 0.03);
    }
    m_level = toward(m_level, static_cast<float>(lightOf(static_cast<double>(voice))), 0.7f, 0.25f);
    m_steadyDb = voiceDb(0.0, 1.0);

    // Until the last sound has faded.
    return m_level > 0.01f
        || std::any_of(m_walls.begin(), m_walls.end(), [this](double t) {
               return ringingDb(t) > kDarkDb;
           });
}

float ReverbView::voiceDb(double fromS, double toS) const
{
    const int from = std::clamp(static_cast<int>(std::floor(fromS / kHopS)), 0, kHistory - 1);
    const int to = std::clamp(static_cast<int>(std::ceil(toS / kHopS)), from + 1, kHistory);
    float most = kSilentDb;
    for (int ago = from; ago < to; ++ago) {
        most = std::max(most, m_voice[static_cast<std::size_t>((m_newest - ago + kHistory) % kHistory)]);
    }
    return most;
}

double ReverbView::lostDb(double seconds) const
{
    const double ringing = std::max(0.0, seconds - static_cast<double>(m_set.firstMs) / 1000.0);
    return kEndDb * ringing / std::max(0.05, static_cast<double>(m_set.decayS));
}

double ReverbView::ringingDb(double seconds) const
{
    const double mix = 20.0 * std::log10(std::max(1e-4, static_cast<double>(m_set.mix)));
    const float then = isMotionReduced()
        ? m_steadyDb
        : voiceDb(seconds, seconds + static_cast<double>(m_set.spacingMs) / 1000.0);
    return static_cast<double>(then) + mix - lostDb(seconds);
}

QString ReverbView::spokenState() const
{
    if (!isRunning()) {
        return tr("Reverb off");
    }
    if (!isHearing()) {
        return tr("No audio");
    }
    return tr("Reverb at %1 % of your voice, gone after %2 s")
        .arg(qRound(m_percent)).arg(endS(), 0, 'f', 1);
}

// ── Drawing ─────────────────────────────────────────────────────────────

void ReverbView::paintStill(QPainter& p, const Palette& c)
{
    const QRectF r = room();
    const QRectF back = wallAt(endS());
    const bool lit = isRunning();
    drawField(p, c, r, back.center());

    // The room, unlit: its edges, its walls, and the end of it.
    p.setPen(QPen(withAlpha(c.lineHi, 0.55), 1.0));
    p.drawLine(r.topLeft(), back.topLeft());
    p.drawLine(r.topRight(), back.topRight());
    p.drawLine(r.bottomLeft(), back.bottomLeft());
    p.drawLine(r.bottomRight(), back.bottomRight());
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(withAlpha(c.lineHi, 0.30), 1.0));
    for (const double t : m_walls) {
        p.drawRect(wallAt(t));
    }
    p.setPen(QPen(c.lineHi, 1.0));
    p.setBrush(withAlpha(c.ground, 0.85));
    p.drawRect(back);

    drawKeys(p, c, {r.left(), 0.0, r.width(), kTopInset - 3.0},
             {{tr("Your voice"), tr("Voice"), c.accent, 3.0},
              {tr("Reverb"), tr("Reverb"), c.bright, 3.0}});
}

void ReverbView::paintLive(QPainter& p, const Palette& c)
{
    const QRectF r = room();
    const bool lit = isRunning();
    p.setRenderHint(QPainter::Antialiasing, false);

    // A frame of light between two rectangles.
    const auto frame = [&p](const QRectF& outer, const QRectF& inner, const QColor& color) {
        p.fillRect(QRectF(outer.topLeft(), QPointF(outer.right(), inner.top())), color);
        p.fillRect(QRectF(QPointF(outer.left(), inner.bottom()), outer.bottomRight()), color);
        p.fillRect(QRectF(QPointF(outer.left(), inner.top()), inner.bottomLeft()), color);
        p.fillRect(QRectF(inner.topRight(), QPointF(outer.right(), inner.bottom())), color);
    };
    const QColor clear = mixed(c.bright, c.hot, 0.45);
    const QColor dull = mixed(c.bright, c.ground, 0.35);
    // Damp takes the highs: what a 2.5 kHz tone loses at every echo.
    const double keep = 0.4 * static_cast<double>(m_set.damping);
    const double around = 2.0 * 3.14159265358979 * 2500.0
        / (m_reverb ? m_reverb->sampleRate() : 48000.0);
    const double highs = (1.0 - keep) / std::sqrt(1.0 - 2.0 * keep * std::cos(around) + keep * keep);
    for (std::size_t i = 0; lit && isHearing() && i < m_walls.size(); ++i) {
        const double t = m_walls[i];
        const double light = lightOf(ringingDb(t));
        if (light <= 0.0) {
            continue;
        }
        const QRectF wall = wallAt(t);
        const QRectF next = wallAt(i + 1 < m_walls.size() ? m_walls[i + 1] : endS());
        const double echoes = (t * 1000.0 - static_cast<double>(m_set.firstMs))
            / std::max(1.0, static_cast<double>(m_set.spacingMs));
        const QColor color = mixed(dull, clear, std::pow(highs, echoes));
        frame(wall, next, withAlpha(color, 0.30 * light));
        const double edge = std::clamp(2.6 * wall.width() / r.width(), 1.0, 2.6);
        frame(wall, wall.adjusted(edge, edge, -edge, -edge), withAlpha(color, 0.12 + 0.88 * light));
    }

    // The opening, where the voice is.
    if (lit) {
        const double level = static_cast<double>(m_level);
        frame(r, r.adjusted(7.0, 7.0, -7.0, -7.0), withAlpha(c.accent, 0.30 * level));
        frame(r, r.adjusted(2.5, 2.5, -2.5, -2.5), withAlpha(c.accent, 0.35 + 0.65 * level));
    } else {
        frame(r, r.adjusted(1.5, 1.5, -1.5, -1.5), withAlpha(c.muted, 0.6));
    }
    p.setRenderHint(QPainter::Antialiasing, true);

    // How long after, on the floor.
    QFont small = font();
    small.setPixelSize(10);
    p.setFont(small);
    const QFontMetricsF metrics(small);
    double last = r.bottom();
    bool first = true;
    for (const double t : {0.1, 0.2, 0.5, 1.0, 2.0, 4.0}) {
        const QRectF wall = wallAt(t);
        if (t > endS() || last - wall.bottom() < 13.0) {
            continue;
        }
        const QString text = first ? tr("%1 s later").arg(t) : tr("%1 s").arg(t);
        const double w = metrics.horizontalAdvance(text) + 8.0;
        const QRectF box(wall.center().x() - 0.5 * w, wall.bottom() - 6.5, w, 13.0);
        p.setPen(Qt::NoPen);
        p.setBrush(withAlpha(c.ground, 0.88));
        p.drawRoundedRect(box, 4.0, 4.0);
        p.setPen(lit ? c.soft : c.muted);
        p.drawText(box, Qt::AlignCenter, text);
        last = wall.bottom();
        first = false;
    }

    if (r.left() > field().left() + 1.0) {
        drawNumeral(p, c, {field().left() + 6.0, field().center().y() - 26.0, kNumeralWidth - 14.0, 48.0},
                    QString::number(qRound(m_percent)), QStringLiteral("%"), tr("reverb"));
    }
}

}  // namespace AetherSDR
