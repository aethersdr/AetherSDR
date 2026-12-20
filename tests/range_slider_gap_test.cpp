#include "gui/RangeSlider.h"

#include <QApplication>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointF>

#include <cstdio>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* description)
{
    std::printf("[%s] %s\n", condition ? "PASS" : "FAIL", description);
    if (!condition) {
        ++g_failures;
    }
}

bool is(const RangeSlider& slider, int low, int high)
{
    return slider.low() == low && slider.high() == high;
}

void sendMouse(RangeSlider& slider, QEvent::Type type, int x, Qt::MouseButton button,
               Qt::MouseButtons buttons)
{
    const QPointF pos(x, slider.height() / 2);
    QMouseEvent event(type, pos, slider.mapToGlobal(pos), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(&slider, &event);
}

// Presses at one end of the widget and drags to the other. Each end maps to
// that end of the span, so the press picks the handle nearer that end.
void drag(RangeSlider& slider, bool fromLeft)
{
    const int left = 1;
    const int right = slider.width() - 1;
    sendMouse(slider, QEvent::MouseButtonPress, fromLeft ? left : right, Qt::LeftButton,
              Qt::LeftButton);
    sendMouse(slider, QEvent::MouseMove, fromLeft ? right : left, Qt::NoButton, Qt::LeftButton);
    sendMouse(slider, QEvent::MouseButtonRelease, fromLeft ? right : left, Qt::LeftButton,
              Qt::NoButton);
}

void pressKey(RangeSlider& slider, int key)
{
    QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier);
    QCoreApplication::sendEvent(&slider, &event);
}

} // namespace

int main(int argc, char** argv)
{
    QApplication app(argc, argv);

    {
        RangeSlider pitch(300, 1200, 500, 700, QStringLiteral("Pitch"));
        pitch.resize(395, 20);
        pitch.setMinimumGap(50);
        std::vector<std::pair<int, int>> emitted;
        QObject::connect(&pitch, &RangeSlider::rangeChanged,
                         [&emitted](int low, int high) { emitted.emplace_back(low, high); });

        pitch.setLow(680);
        check(is(pitch, 680, 730), "Low moved into the gap pushes high to keep 50 Hz");
        pitch.setHigh(690);
        check(is(pitch, 640, 690), "High moved into the gap pushes low to keep 50 Hz");
        pitch.setLow(1190);
        check(is(pitch, 1150, 1200), "Low stops 50 Hz below the top with high at the top");
        pitch.setHigh(310);
        check(is(pitch, 300, 350), "High stops 50 Hz above the bottom with low at the bottom");
        pitch.setHigh(900);
        check(is(pitch, 300, 900), "High moved away from low leaves low alone");

        pitch.setLow(640);
        pitch.setHigh(690);
        pressKey(pitch, Qt::Key_Right);
        check(is(pitch, 641, 691), "The arrow key on low pushes high at the gap");

        drag(pitch, true);
        check(is(pitch, 1150, 1200), "Dragging low to the right end pushes high ahead of it");
        drag(pitch, false);
        check(is(pitch, 300, 350), "Dragging high to the left end pushes low ahead of it");

        bool allWide = !emitted.empty();
        for (const auto& [low, high] : emitted) {
            allWide = allWide && high - low >= 50;
        }
        check(allWide, "Every emitted pitch range is at least 50 Hz wide");
    }

    {
        RangeSlider equal(300, 1200, 600, 600, QStringLiteral("Pitch"));
        equal.setMinimumGap(50);
        check(is(equal, 600, 650), "Setting the gap widens an equal range upward");
        RangeSlider top(300, 1200, 1200, 1200, QStringLiteral("Pitch"));
        top.setMinimumGap(50);
        check(is(top, 1150, 1200), "Setting the gap widens an equal range at the top downward");
    }

    {
        RangeSlider speed(5, 60, 15, 40, QStringLiteral("WPM"));
        speed.resize(395, 20);
        check(speed.minimumGap() == 0, "A slider has no minimum gap unless one is set");
        speed.setLow(50);
        check(is(speed, 40, 40), "Without a gap, low stops at high and does not push it");
        speed.setLow(15);
        drag(speed, true);
        check(is(speed, 40, 40), "Without a gap, dragging low stops at high");
        speed.setLow(15);
        speed.setHigh(10);
        check(is(speed, 15, 15), "Without a gap, high stops at low and does not push it");
    }

    return g_failures == 0 ? 0 : 1;
}
