/* Copyright 2002-2026 Nikolay Avrionov. All Rights Reserved.
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 * http://www.apache.org/licenses/LICENSE-2.0
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#pragma once

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <string>
#include <string_view>
#include <vector>

// Unified search query parser and matcher shared by Global Search and the
// Pattern Match Bar.
//
// Supported syntax:
//   Operators:
//     space   AND
//     |       OR  (binds tighter than space/AND, e.g. "foo a | b" == "foo <a | b>")
//     !       NOT (prefix unary, e.g. "!tmp", "!<a | b>", "!"foo bar"")
//     < >     Grouping (e.g. "<a b> | <c d>")
//     " "     Exact literal phrase (spaces and operators inside quotes are literal)
//
//   Wildcards (outside quotes):
//     *       Matches zero or more characters (anchored whole-name match)
//     ?       Matches exactly one character (anchored whole-name match)
//
// Plain terms without wildcards perform a case-insensitive substring match.
// Terms containing * or ? perform a case-insensitive whole-name wildcard match.
class SearchQuery {
 public:
  SearchQuery() = default;
  explicit SearchQuery(std::wstring_view query) { parse(query); }

  void parse(std::wstring_view query) {
    m_nodes.clear();
    m_root = kInvalidNode;

    std::vector<Token> tokens = tokenize(query);
    if (tokens.empty())
      return;

    size_t pos = 0;
    m_root = parseAndExpr(tokens, pos, false);
  }

  bool empty() const noexcept { return m_root == kInvalidNode; }

  bool matches(std::wstring_view text) const noexcept {
    if (m_root == kInvalidNode)
      return true;
    return evalNode(m_root, text);
  }

  // Extracts positive (non-negated) literal fragments for UI text highlighting.
  void extractHighlightTerms(std::vector<std::wstring>& outTerms) const {
    outTerms.clear();
    if (m_root == kInvalidNode)
      return;
    collectHighlights(m_root, false, outTerms);
  }

  static wchar_t foldChar(wchar_t ch) noexcept {
    if (ch >= L'A' && ch <= L'Z')
      return static_cast<wchar_t>(ch + (L'a' - L'A'));
    if (ch < 128)
      return ch;
    return static_cast<wchar_t>(std::towlower(static_cast<wint_t>(ch)));
  }

  static bool containsCaseInsensitive(std::wstring_view text,
                                      std::wstring_view foldedNeedle) noexcept {
    const size_t nLen = foldedNeedle.length();
    if (nLen == 0)
      return true;
    if (text.length() < nLen)
      return false;

    const size_t maxOffset = text.length() - nLen;
    const wchar_t first = foldedNeedle[0];

    for (size_t i = 0; i <= maxOffset; ++i) {
      if (foldChar(text[i]) != first)
        continue;
      size_t j = 1;
      while (j < nLen && foldChar(text[i + j]) == foldedNeedle[j]) {
        ++j;
      }
      if (j == nLen)
        return true;
    }
    return false;
  }

  // Iterative two-pointer wildcard matcher (* = 0+ chars, ? = 1 char).
  // Linear/polynomial time with zero exponential backtracking.
  static bool matchWildcard(std::wstring_view text,
                            std::wstring_view foldedPattern) noexcept {
    size_t t = 0;
    size_t p = 0;
    size_t starIdx = std::wstring_view::npos;
    size_t matchIdx = 0;

    while (t < text.length()) {
      if (p < foldedPattern.length() &&
          (foldedPattern[p] == L'?' ||
           foldedPattern[p] == foldChar(text[t]))) {
        ++t;
        ++p;
      } else if (p < foldedPattern.length() && foldedPattern[p] == L'*') {
        starIdx = p++;
        matchIdx = t;
      } else if (starIdx != std::wstring_view::npos) {
        p = starIdx + 1;
        t = ++matchIdx;
      } else {
        return false;
      }
    }

    while (p < foldedPattern.length() && foldedPattern[p] == L'*') {
      ++p;
    }
    return p == foldedPattern.length();
  }

 private:
  static constexpr uint32_t kInvalidNode = UINT32_MAX;

  enum class TokenType { Term, Phrase, Pipe, Bang, GroupOpen, GroupClose };

  struct Token {
    TokenType type;
    std::wstring text;  // original text for Term/Phrase
    bool hasWildcard = false;
  };

  enum class NodeType { Substring, Wildcard, Not, And, Or };

  struct Node {
    NodeType type = NodeType::Substring;
    uint32_t left = kInvalidNode;
    uint32_t right = kInvalidNode;
    std::wstring folded;  // pre-lowercased text for Substring/Wildcard
    std::wstring raw;     // original text for highlight extraction
  };

  std::vector<Node> m_nodes;
  uint32_t m_root = kInvalidNode;

  static std::wstring foldString(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.length());
    for (wchar_t ch : s) {
      out.push_back(foldChar(ch));
    }
    return out;
  }

  static std::vector<Token> tokenize(std::wstring_view q) {
    std::vector<Token> tokens;
    size_t i = 0;
    const size_t n = q.length();

    while (i < n) {
      while (i < n && (q[i] == L' ' || q[i] == L'\t')) {
        ++i;
      }
      if (i >= n)
        break;

      const wchar_t ch = q[i];
      if (ch == L'|') {
        tokens.push_back({TokenType::Pipe, {}, false});
        ++i;
      } else if (ch == L'!') {
        tokens.push_back({TokenType::Bang, {}, false});
        ++i;
      } else if (ch == L'<') {
        tokens.push_back({TokenType::GroupOpen, {}, false});
        ++i;
      } else if (ch == L'>') {
        tokens.push_back({TokenType::GroupClose, {}, false});
        ++i;
      } else if (ch == L'"') {
        ++i;  // skip opening quote
        std::wstring phrase;
        while (i < n) {
          if (q[i] == L'"') {
            if (i + 1 < n && q[i + 1] == L'"') {
              // Escaped double quote ("") inside phrase
              phrase.push_back(L'"');
              i += 2;
            } else {
              ++i;  // closing quote
              break;
            }
          } else {
            phrase.push_back(q[i++]);
          }
        }
        if (!phrase.empty()) {
          tokens.push_back({TokenType::Phrase, std::move(phrase), false});
        }
      } else {
        size_t start = i;
        bool hasWild = false;
        while (i < n) {
          wchar_t c = q[i];
          if (c == L' ' || c == L'\t' || c == L'|' || c == L'<' || c == L'>' ||
              c == L'"') {
            break;
          }
          if (c == L'*' || c == L'?') {
            hasWild = true;
          }
          ++i;
        }
        if (i > start) {
          tokens.push_back(
              {TokenType::Term, std::wstring(q.substr(start, i - start)),
               hasWild});
        }
      }
    }

    return tokens;
  }

  uint32_t addNode(Node node) {
    uint32_t idx = static_cast<uint32_t>(m_nodes.size());
    m_nodes.push_back(std::move(node));
    return idx;
  }

  // Grammar (OR binds tighter than space/AND, matching Everything's default):
  //   AndExpr := OrExpr (OrExpr)*
  //   OrExpr  := NotExpr ('|' NotExpr)*
  //   NotExpr := '!' NotExpr | Primary
  //   Primary := '<' AndExpr '>' | Term | Phrase
  uint32_t parseAndExpr(const std::vector<Token>& tokens, size_t& pos,
                        bool stopAtGroupClose) {
    uint32_t left = kInvalidNode;

    while (pos < tokens.size()) {
      if (tokens[pos].type == TokenType::GroupClose) {
        if (stopAtGroupClose)
          break;
        // Stray unmatched '>' at top level: skip gracefully
        ++pos;
        continue;
      }

      if (tokens[pos].type == TokenType::Pipe) {
        // Leading/stray '|' with no left-hand operand: skip gracefully
        ++pos;
        continue;
      }

      uint32_t right = parseOrExpr(tokens, pos, stopAtGroupClose);
      if (right == kInvalidNode)
        continue;

      if (left == kInvalidNode) {
        left = right;
      } else {
        Node n;
        n.type = NodeType::And;
        n.left = left;
        n.right = right;
        left = addNode(std::move(n));
      }
    }

    return left;
  }

  uint32_t parseOrExpr(const std::vector<Token>& tokens, size_t& pos,
                       bool stopAtGroupClose) {
    uint32_t left = parseNotExpr(tokens, pos, stopAtGroupClose);
    if (left == kInvalidNode)
      return kInvalidNode;

    while (pos < tokens.size() && tokens[pos].type == TokenType::Pipe) {
      ++pos;  // consume '|'
      // Skip consecutive pipes like "a || b"
      while (pos < tokens.size() && tokens[pos].type == TokenType::Pipe) {
        ++pos;
      }
      if (pos >= tokens.size() ||
          (stopAtGroupClose && tokens[pos].type == TokenType::GroupClose)) {
        // Trailing '|' with no right operand: keep left operand
        break;
      }
      uint32_t right = parseNotExpr(tokens, pos, stopAtGroupClose);
      if (right == kInvalidNode)
        break;

      Node n;
      n.type = NodeType::Or;
      n.left = left;
      n.right = right;
      left = addNode(std::move(n));
    }

    return left;
  }

  uint32_t parseNotExpr(const std::vector<Token>& tokens, size_t& pos,
                        bool stopAtGroupClose) {
    if (pos < tokens.size() && tokens[pos].type == TokenType::Bang) {
      ++pos;
      if (pos >= tokens.size() ||
          (stopAtGroupClose && tokens[pos].type == TokenType::GroupClose) ||
          tokens[pos].type == TokenType::Pipe) {
        // Standalone/trailing '!' without operand: ignore gracefully
        return kInvalidNode;
      }
      uint32_t operand = parseNotExpr(tokens, pos, stopAtGroupClose);
      if (operand == kInvalidNode)
        return kInvalidNode;
      Node n;
      n.type = NodeType::Not;
      n.left = operand;
      return addNode(std::move(n));
    }

    return parsePrimary(tokens, pos);
  }

  uint32_t parsePrimary(const std::vector<Token>& tokens, size_t& pos) {
    if (pos >= tokens.size())
      return kInvalidNode;

    const Token& tok = tokens[pos];
    if (tok.type == TokenType::GroupOpen) {
      ++pos;  // consume '<'
      uint32_t inner = parseAndExpr(tokens, pos, true);
      if (pos < tokens.size() && tokens[pos].type == TokenType::GroupClose) {
        ++pos;  // consume '>'
      }
      return inner;
    }

    if (tok.type == TokenType::Phrase) {
      Node n;
      n.type = NodeType::Substring;
      n.raw = tok.text;
      n.folded = foldString(tok.text);
      ++pos;
      return addNode(std::move(n));
    }

    if (tok.type == TokenType::Term) {
      Node n;
      n.type = tok.hasWildcard ? NodeType::Wildcard : NodeType::Substring;
      n.raw = tok.text;
      n.folded = foldString(tok.text);
      ++pos;
      return addNode(std::move(n));
    }

    return kInvalidNode;
  }

  bool evalNode(uint32_t idx, std::wstring_view text) const noexcept {
    const Node& node = m_nodes[idx];
    switch (node.type) {
      case NodeType::Substring:
        return containsCaseInsensitive(text, node.folded);
      case NodeType::Wildcard:
        return matchWildcard(text, node.folded);
      case NodeType::Not:
        return !evalNode(node.left, text);
      case NodeType::And:
        return evalNode(node.left, text) && evalNode(node.right, text);
      case NodeType::Or:
        return evalNode(node.left, text) || evalNode(node.right, text);
    }
    return true;
  }

  void collectHighlights(uint32_t idx, bool negated,
                         std::vector<std::wstring>& outTerms) const {
    const Node& node = m_nodes[idx];
    switch (node.type) {
      case NodeType::Substring:
        if (!negated && !node.raw.empty()) {
          outTerms.push_back(node.raw);
        }
        break;
      case NodeType::Wildcard:
        if (!negated && !node.raw.empty()) {
          // Split wildcard pattern on '*' and '?' to highlight literal parts
          size_t i = 0;
          while (i < node.raw.length()) {
            while (i < node.raw.length() &&
                   (node.raw[i] == L'*' || node.raw[i] == L'?')) {
              ++i;
            }
            size_t start = i;
            while (i < node.raw.length() && node.raw[i] != L'*' &&
                   node.raw[i] != L'?') {
              ++i;
            }
            if (i > start) {
              outTerms.emplace_back(node.raw.substr(start, i - start));
            }
          }
        }
        break;
      case NodeType::Not:
        collectHighlights(node.left, !negated, outTerms);
        break;
      case NodeType::And:
      case NodeType::Or:
        collectHighlights(node.left, negated, outTerms);
        collectHighlights(node.right, negated, outTerms);
        break;
    }
  }
};
