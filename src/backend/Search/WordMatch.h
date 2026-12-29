#pragma once

#include <QString>

#include <vector>

// How the words of a query are found in names. Shared by NodeSearch and SoundSearch.
namespace WordMatch {

// Lower case, letters and digits only, words separated by one space.
// *positions: where each character of the result is in `text`.
QString normalized(const QString& text, std::vector<int>* positions = nullptr);
// "ibk" for "image based keyer".
QString initialsOf(const QString& normalizedName);
// Position of the first word of `text` that starts with `word`, or -1; *whole: the word is
// matched completely.
qsizetype wordStart(const QString& text, const QString& word, bool* whole);
// 0..100: the letters of `word` in order somewhere in `text`, more for letters next to
// each other and at word starts; -1 if they are not.
int lettersInOrder(const QString& text, const QString& word);
// How many letters are wrong, missing, too many or swapped with their neighbour; more than
// `most` counts as most + 1.
int typos(const QString& a, const QString& b, int most);

} // namespace WordMatch
