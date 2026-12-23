#pragma once

#include <string>
#include <string_view>

// The name patterns of the viewer's filters and searches: text matches the
// names containing it; with '*' or '?', it's a glob over the whole name.
// Case-insensitive (ASCII) unless asked. An empty pattern matches every
// name. protocol.py's name_pattern() follows the same rules.
class NamePattern {
  public:
    explicit NamePattern(std::string pattern, bool caseSensitive = false):
        pattern_(std::move(pattern)), caseSensitive_(caseSensitive),
        glob_(pattern_.find_first_of("*?") != std::string::npos) {
      for (char& c : pattern_) c = fold(c);
    }

    bool matches(std::string_view name) const {
      return glob_ ? matchesGlob(name) : contains(name);
    }
    // The whole name is the pattern's text (never for a glob).
    bool isExactly(std::string_view name) const {
      return !glob_ && name.size() == pattern_.size() && contains(name);
    }

  private:
    std::string pattern_;
    bool        caseSensitive_;
    bool        glob_;

    char fold(char c) const {
      return !caseSensitive_ && c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    }

    bool contains(std::string_view name) const {
      const size_t size = pattern_.size();
      for (size_t at = 0; at + size <= name.size(); ++at) {
        size_t i = 0;
        while (i < size && fold(name[at + i]) == pattern_[i]) ++i;
        if (i == size) return true;
      }
      return false;
    }

    // The classic greedy match, backtracking to the last '*'.
    bool matchesGlob(std::string_view name) const {
      size_t n = 0, p = 0, star = std::string::npos, mark = 0;
      while (n < name.size()) {
        if (p < pattern_.size() && pattern_[p] == '*') {
          star = p++;
          mark = n;
        } else if (p < pattern_.size() && (pattern_[p] == '?' || pattern_[p] == fold(name[n]))) {
          ++n; ++p;
        } else if (star != std::string::npos) {
          p = star + 1;
          n = ++mark;
        } else {
          return false;
        }
      }
      while (p < pattern_.size() && pattern_[p] == '*') ++p;
      return p == pattern_.size();
    }
};
