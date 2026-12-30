#pragma once

#include <QLineEdit>
#include <QString>
#include <QVariant>

#include <optional>

// A line edit that both shows a value the radio owns and lets the operator
// change it. Two rules keep the two directions apart:
//
//   - The radio's value is shown unless a focused field holds an edit that is
//     not yet submitted. Keyboard focus alone does not hold a stale value:
//     focus can arrive without the operator asking (a neighbouring button being
//     disabled passes it on), and a value the radio has just changed must show.
//   - Only an edit is sent. Leaving the field, or pressing Enter in it, with
//     nothing changed sends nothing, so the field can never write an old value
//     back over a newer one from the radio.
//
// An edit is typed text (QLineEdit::isModified()) or text that differs from the
// value last shown. The second covers assistive technology and the automation
// bridge, which use setText(), and setText() clears isModified().
namespace AetherSDR::RadioEchoField {

inline constexpr char kShownValueProperty[] = "aetherRadioShownValue";

inline bool hasOperatorEdit(const QLineEdit* edit)
{
    const QVariant shown = edit->property(kShownValueProperty);
    return edit->isModified() || (shown.isValid() && edit->text() != shown.toString());
}

// Shows a value the operator did not enter, whatever the field holds now. The
// text is read back because a maximum length may shorten it.
inline void setShownValue(QLineEdit* edit, const QString& value)
{
    if (edit->text() != value) {
        edit->setText(value);
    }
    edit->setProperty(kShownValueProperty, edit->text());
}

inline void showRadioValue(QLineEdit* edit, const QString& value)
{
    if (!edit || (edit->hasFocus() && hasOperatorEdit(edit))) {
        return;
    }
    setShownValue(edit, value);
}

// Call from editingFinished. Returns the text to send, once per edit.
inline std::optional<QString> takeOperatorEdit(QLineEdit* edit)
{
    if (!edit || !hasOperatorEdit(edit)) {
        return std::nullopt;
    }
    edit->setModified(false);
    edit->setProperty(kShownValueProperty, edit->text());
    return edit->text();
}

} // namespace AetherSDR::RadioEchoField
