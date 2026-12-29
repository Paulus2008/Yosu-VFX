#pragma once

#include <QString>
#include <QWidget>

#include <functional>
#include <set>
#include <vector>

class EffectDefinition;
class QGridLayout;

// Generic editor for the parameters of one catalog effect: a slider and a
// spin box per Number, a combo box per Choice, a swatch with three channel
// fields per Color, a line edit (words: a text field) for the Text parameter, the
// fonts of the system for the Font parameter. Used by the Effects
// page (node parameters); the Color page has its own controls
// (App/Color/Controls). Number and Color rows carry a keyframe diamond
// (setKeyStates; a colour keys its three floats together). Rows with
// EffectParameter::visibleIf only show for their choice; those of a section
// also only while it is open. A double-click on the name or the slider of a row
// puts it back to its default.
//
// What it shows is one flat State. setEffect() compares it with the one on
// screen and touches only the rows whose numbers differ, with their signals
// blocked: showing the same again costs a comparison, and nothing it shows
// comes back as an edit.
class EffectParameterEditor final : public QWidget {
public:
    using ChangedHandler = std::function<void(const std::vector<float>&)>;
    using TextHandler = std::function<void(const QString&)>;
    // Keyframes of a Number value (index into the values): none, keys but
    // none at the current frame, a key at the current frame.
    enum class KeyState { Static, Animated, Keyed };
    // The floats a diamond keys: `count` from `firstIndex` (1, Color 3).
    using KeyHandler = std::function<void(int firstIndex, int count)>;

    // Per float of `values`; shorter lists count as empty from there on.
    struct State {
        std::vector<float> values; // as in EffectDefinition::build()
        QString text;
        QString font;
        std::vector<KeyState> keys;
        std::vector<QString> links; // what drives the value, empty: nothing
        std::vector<QString> notes; // a word that says the value in another way
        int inputs = 0; // EffectStack::slotsOf(): controls of those beyond are not made
        // Of several things edited at once: they differ in this value. Shown as
        // a dash, until one is set for all of them.
        std::vector<char> mixed;
    };

    explicit EffectParameterEditor(QWidget* parent = nullptr);

    // Rebuilds the controls only when the effect or its
    // slots change; otherwise the existing ones take the values (drags keep going).
    void setEffect(const EffectDefinition* effect, State state);
    void clear() { setEffect(nullptr, {}); }
    const std::vector<float>& values() const noexcept { return state_.values; }
    const EffectDefinition* effect() const noexcept { return effect_; }
    void setChangedHandler(ChangedHandler handler);
    // The Text parameter was edited (each keystroke).
    void setTextHandler(TextHandler handler);
    const QString& text() const noexcept { return state_.text; }
    // The Font parameter: the family chosen, empty for that of the system.
    void setFontHandler(TextHandler handler);
    // The diamond before each Number control shows its KeyState; a click
    // asks to set or delete the key at the current frame.
    void setKeyHandler(KeyHandler handler);
    KeyState keyState(int valueIndex) const;
    bool isMixed(int valueIndex) const noexcept {
        return valueIndex >= 0 && valueIndex < static_cast<int>(state_.mixed.size()) && state_.mixed[static_cast<std::size_t>(valueIndex)] != 0;
    }
    // The "f" button of each Number (State::links); a click asks to edit it.
    void setLinkHandler(std::function<void(int valueIndex)> handler);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // One control and the floats it shows; Words and Font instead of a first
    // float: the text parameters.
    static constexpr int Words = -1;
    static constexpr int Font = -2;
    struct Row {
        int first;
        int count;
        std::function<void()> show; // state_ -> control, signals blocked
    };
    void rebuild();
    // The text of the node, or one line of it (EffectParameter::line).
    QString wordsAt(int line) const;
    void setWords(int line, const QString& words);
    void setValue(int index, float value);
    void resetValues(int index, int count);
    // The rows that show one of these floats; all of them.
    void showRows(int first, int count);
    void showAll();
    static bool differs(const State& a, const State& b, const Row& row);

    const EffectDefinition* effect_ = nullptr;
    State state_;
    TextHandler textHandler_;
    TextHandler fontHandler_;
    QWidget* content_ = nullptr;
    std::vector<Row> rows_;
    ChangedHandler changedHandler_;
    KeyHandler keyHandler_;
    std::set<QString> closed_; // sections
    struct Reset {
        const QObject* widget;
        int index;
        int count;
    };
    std::vector<Reset> resets_;
    std::function<void(int)> linkHandler_;
};
