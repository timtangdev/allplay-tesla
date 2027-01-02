#pragma once

// Names and lyrics as text: characters, comparisons and the LRC format.

#include "lyrics.h"

#include <string>
#include <vector>

namespace allplay::lyrics {

// For comparisons only: simplified, lower case, without spaces and punctuation.
std::string normalize(const std::string& text);
// Simplified Chinese. Japanese and Korean text stays as it is.
std::string simplify(const std::string& text);

void append(std::string& s, char32_t c); // as UTF-8
std::string trim(const std::string& s);
// "Song (Live)" and "Song【伴奏】" without the part in brackets.
std::string bare(const std::string& title);
std::vector<std::string> artists(const std::string& artist);
// "song · artist". `certain` needs spaces: names such as 迈克尔·杰克逊 have a dot, too.
bool split(const std::string& text, std::string& left, std::string& right, bool& certain);
// "作词 : 某某", "Produced by: ...". A colon alone is no proof, people sing those.
bool credit(const std::string& line);

// Without the lines that name the people who made the song. Also takes lines
// with a time for each word, "[start,length]<0,210,0>word", in milliseconds.
std::vector<Line> parseLrc(const std::string& lrc);

} // namespace allplay::lyrics
