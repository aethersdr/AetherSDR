// A Radio Setup field that shows a radio-owned value must not write an old
// value back over a newer one. The Frequency Offset box did: Start passed it
// focus, the calibration result then failed to show, and leaving the box sent
// the pre-calibration offset to the radio.

#include "TestWindowActivation.h"
#include "gui/RadioEchoField.h"

#include <QApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QTest>
#include <QVBoxLayout>
#include <QWidget>

using namespace AetherSDR;

class RadioEchoFieldTest : public QObject {
    Q_OBJECT

private:
    struct Fixture {
        // First, so it outlives the window: destroying a focused field that
        // holds an edit still emits editingFinished.
        QStringList sent;
        QWidget window;
        QLineEdit* field{nullptr};
        QPushButton* other{nullptr};

        explicit Fixture(const QString& initial)
        {
            auto* layout = new QVBoxLayout(&window);
            field = new QLineEdit(initial, &window);
            other = new QPushButton(QStringLiteral("Other"), &window);
            layout->addWidget(field);
            layout->addWidget(other);
            QObject::connect(field, &QLineEdit::editingFinished, field, [this] {
                if (const auto typed = RadioEchoField::takeOperatorEdit(field)) {
                    sent.append(*typed);
                }
            });
            window.show();
            activateForTest(window);
        }

        void focusField()
        {
            field->setFocus();
            QVERIFY2(field->hasFocus(), "the fixture could not give the field focus");
        }
    };

private slots:
    void focusedUntouchedFieldShowsTheRadiosNewValue()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        RadioEchoField::showRadioValue(f.field, QStringLiteral("-3170"));
        QCOMPARE(f.field->text(), QStringLiteral("-3170"));
    }

    // The reported failure, step for step.
    void leavingAnUntouchedFieldSendsNothing()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        RadioEchoField::showRadioValue(f.field, QStringLiteral("0"));
        RadioEchoField::showRadioValue(f.field, QStringLiteral("-3170"));
        f.other->setFocus();
        QVERIFY(!f.field->hasFocus());
        QCOMPARE(f.sent, QStringList());
        QCOMPARE(f.field->text(), QStringLiteral("-3170"));
    }

    void enterInAnUntouchedFieldSendsNothing()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        QTest::keyClick(f.field, Qt::Key_Return);
        QCOMPARE(f.sent, QStringList());
    }

    void aTypedValueIsSentOnce()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        f.field->selectAll();
        QTest::keyClicks(f.field, QStringLiteral("63"));
        QTest::keyClick(f.field, Qt::Key_Return);
        QCOMPARE(f.sent, QStringList{QStringLiteral("63")});
        // The edit is submitted, so the still focused field follows the radio.
        RadioEchoField::showRadioValue(f.field, QStringLiteral("60"));
        QCOMPARE(f.field->text(), QStringLiteral("60"));
        f.other->setFocus();
        QCOMPARE(f.sent, QStringList{QStringLiteral("63")});
    }

    void aTypedValueIsSentOnLeavingTheField()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        f.field->selectAll();
        QTest::keyClicks(f.field, QStringLiteral("63"));
        f.other->setFocus();
        QCOMPARE(f.sent, QStringList{QStringLiteral("63")});
    }

    void aHalfTypedValueIsNotOverwritten()
    {
        Fixture f(QStringLiteral("-2010"));
        f.focusField();
        f.field->selectAll();
        QTest::keyClicks(f.field, QStringLiteral("6"));
        RadioEchoField::showRadioValue(f.field, QStringLiteral("-3170"));
        QCOMPARE(f.field->text(), QStringLiteral("6"));
    }

    void anUnfocusedFieldFollowsTheRadio()
    {
        Fixture f(QStringLiteral("-2010"));
        f.other->setFocus();
        RadioEchoField::showRadioValue(f.field, QStringLiteral("305"));
        QCOMPARE(f.field->text(), QStringLiteral("305"));
        QCOMPARE(f.sent, QStringList());
    }
};

QTEST_MAIN(RadioEchoFieldTest)
#include "radio_echo_field_test.moc"
