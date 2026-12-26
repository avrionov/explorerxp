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

#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "../ExplorerXP/Search/SearchQuery.h"

namespace {

int g_passed = 0;
int g_failed = 0;

void ExpectMatch(std::wstring_view queryStr, std::wstring_view filename,
                 bool expected, const char* label) {
  SearchQuery q(queryStr);
  bool actual = q.matches(filename);
  if (actual == expected) {
    ++g_passed;
  } else {
    ++g_failed;
    std::wcerr << L"[FAIL] " << label << L": query=\"" << queryStr
               << L"\" file=\"" << filename << L"\" expected="
               << (expected ? L"true" : L"false")
               << L" actual=" << (actual ? L"true" : L"false") << L"\n";
  }
}

void ExpectHighlights(std::wstring_view queryStr,
                      const std::vector<std::wstring>& expected,
                      const char* label) {
  SearchQuery q(queryStr);
  std::vector<std::wstring> actual;
  q.extractHighlightTerms(actual);
  if (actual == expected) {
    ++g_passed;
  } else {
    ++g_failed;
    std::wcerr << L"[FAIL] " << label << L": query=\"" << queryStr
               << L"\" expected highlights=[";
    for (size_t i = 0; i < expected.size(); ++i) {
      if (i) std::wcerr << L", ";
      std::wcerr << L"\"" << expected[i] << L"\"";
    }
    std::wcerr << L"] actual=[";
    for (size_t i = 0; i < actual.size(); ++i) {
      if (i) std::wcerr << L", ";
      std::wcerr << L"\"" << actual[i] << L"\"";
    }
    std::wcerr << L"]\n";
  }
}

void ExpectTrue(bool cond, const char* label) {
  if (cond) {
    ++g_passed;
  } else {
    ++g_failed;
    std::wcerr << L"[FAIL] " << label << L"\n";
  }
}

void RunEmptyAndPlainTests() {
  ExpectTrue(SearchQuery(L"").empty(), "empty query");
  ExpectTrue(SearchQuery(L"   \t  ").empty(), "whitespace query");
  ExpectMatch(L"", L"anything.txt", true, "empty matches all");
  ExpectMatch(L"   ", L"anything.txt", true, "spaces match all");

  ExpectMatch(L"main", L"MainFrm.cpp", true, "case-insensitive substring");
  ExpectMatch(L"MAINFRM", L"mainfrm.h", true, "uppercase query");
  ExpectMatch(L"frm", L"MainFrm.cpp", true, "middle substring");
  ExpectMatch(L"xyz", L"MainFrm.cpp", false, "non-matching substring");
}

void RunAndOperatorTests() {
  ExpectMatch(L"main cpp", L"MainFrm.cpp", true, "AND both present");
  ExpectMatch(L"cpp main", L"MainFrm.cpp", true, "AND reverse order");
  ExpectMatch(L"main frm cpp", L"MainFrm.cpp", true, "AND three terms");
  ExpectMatch(L"main hpp", L"MainFrm.cpp", false, "AND one missing");
  ExpectMatch(L"main\tcpp", L"MainFrm.cpp", true, "AND tab separated");
}

void RunOrOperatorTests() {
  ExpectMatch(L"cpp | h", L"MainFrm.cpp", true, "OR left matches");
  ExpectMatch(L"cpp | h", L"MainFrm.h", true, "OR right matches");
  ExpectMatch(L"cpp | h", L"readme.md", false, "OR neither matches");
  ExpectMatch(L"cpp|h", L"MainFrm.cpp", true, "OR without spaces");
  ExpectMatch(L"a | b | c", L"file_c.txt", true, "OR three branches");
  ExpectMatch(L"a || b", L"file_b.txt", true, "consecutive pipes");
}

void RunPrecedenceAndGroupingTests() {
  // OR binds tighter than space (AND):
  // "report 2025 | 2026" == "report <2025 | 2026>"
  ExpectMatch(L"report 2025 | 2026", L"report_2025.pdf", true,
              "OR>AND left branch");
  ExpectMatch(L"report 2025 | 2026", L"report_2026.pdf", true,
              "OR>AND right branch");
  ExpectMatch(L"report 2025 | 2026", L"notes_2026.pdf", false,
              "OR>AND requires left AND term");
  ExpectMatch(L"*.jpg | *.png vacation", L"vacation_01.png", true,
              "OR>AND extension filter");
  ExpectMatch(L"*.jpg | *.png vacation", L"work_01.png", false,
              "OR>AND extension filter rejects non-vacation");

  // Explicit grouping with < >
  ExpectMatch(L"<foo bar> | <baz qux>", L"foo_bar.txt", true,
              "group AND inside OR left");
  ExpectMatch(L"<foo bar> | <baz qux>", L"baz_qux.txt", true,
              "group AND inside OR right");
  ExpectMatch(L"<foo bar> | <baz qux>", L"foo_qux.txt", false,
              "group AND inside OR mismatch");
  ExpectMatch(L"<<a | b> !c> | <d e>", L"a_only.txt", true,
              "nested groups left");
  ExpectMatch(L"<<a | b> !c> | <d e>", L"a_and_c.txt", false,
              "nested groups negated");
  ExpectMatch(L"<<a | b> !c> | <d e>", L"d_and_e.txt", true,
              "nested groups right");
  ExpectMatch(L"<foo | bar", L"bar.txt", true,
              "unclosed group handled gracefully");
}

void RunNotOperatorTests() {
  ExpectMatch(L"!tmp", L"readme.txt", true, "NOT allows non-matching");
  ExpectMatch(L"!tmp", L"file.tmp", false, "NOT excludes matching");
  ExpectMatch(L"main !test", L"MainFrm.cpp", true, "AND with NOT");
  ExpectMatch(L"main !test", L"MainTest.cpp", false, "AND with NOT excludes");
  ExpectMatch(L"!<foo | bar>", L"baz.txt", true, "NOT group allows");
  ExpectMatch(L"!<foo | bar>", L"foo.txt", false, "NOT group excludes left");
  ExpectMatch(L"!<foo | bar>", L"bar.txt", false, "NOT group excludes right");
  ExpectMatch(L"!!main", L"MainFrm.cpp", true, "double NOT true");
  ExpectMatch(L"!!main", L"other.cpp", false, "double NOT false");
  ExpectMatch(L"!*.log", L"app.txt", true, "NOT wildcard allows");
  ExpectMatch(L"!*.log", L"app.log", false, "NOT wildcard excludes");
}

void RunExactPhraseTests() {
  ExpectMatch(L"\"my file\"", L"copy of my file (1).txt", true,
              "exact phrase with space");
  ExpectMatch(L"\"my file\"", L"my_file.txt", false,
              "exact phrase requires space");
  ExpectMatch(L"\"my file\"", L"file my.txt", false,
              "exact phrase requires order");
  ExpectMatch(L"\"a | b\"", L"a | b.txt", true,
              "pipe inside quotes is literal");
  ExpectMatch(L"\"a | b\"", L"a.txt", false,
              "pipe inside quotes does not OR");
  ExpectMatch(L"\"!readme\"", L"!readme.txt", true,
              "bang inside quotes is literal");
  ExpectMatch(L"\"!readme\"", L"other.txt", false,
              "bang inside quotes does not negate");
  ExpectMatch(L"\"*.txt\"", L"*.txt", true,
              "star inside quotes is literal");
  ExpectMatch(L"\"*.txt\"", L"hello.txt", false,
              "star inside quotes is not wildcard");
  ExpectMatch(L"\"<tag>\"", L"my_<tag>_file.txt", true,
              "angle brackets inside quotes are literal");
  ExpectMatch(L"!\"old backup\"", L"new backup.zip", true,
              "NOT exact phrase allows");
  ExpectMatch(L"!\"old backup\"", L"old backup.zip", false,
              "NOT exact phrase excludes");
  ExpectMatch(L"\"unclosed phrase", L"my unclosed phrase.txt", true,
              "unclosed quote handled gracefully");
}

void RunWildcardTests() {
  ExpectMatch(L"*.ts", L"index.ts", true, "star extension match");
  ExpectMatch(L"*.ts", L"batcher.d.ts", true, "star compound extension match");
  ExpectMatch(L"*.ts", L"index.ts.bak", false, "star wildcard is anchored");
  ExpectMatch(L"*.d.ts", L"batcher.d.ts", true, "star .d.ts match");
  ExpectMatch(L"*.d.ts", L"index.ts", false, "star .d.ts rejects .ts");

  ExpectMatch(L"test?.cpp", L"test1.cpp", true, "question mark matches 1 char");
  ExpectMatch(L"test?.cpp", L"test.cpp", false, "question mark rejects 0 chars");
  ExpectMatch(L"test?.cpp", L"test12.cpp", false, "question mark rejects 2 chars");
  ExpectMatch(L"test?.cpp", L"my_test1.cpp", false, "question mark is anchored");

  ExpectMatch(L"*test*", L"my_test_file.cpp", true, "leading and trailing star");
  ExpectMatch(L"a*b*c", L"aXXbYYc", true, "multiple stars");
  ExpectMatch(L"a*b*c", L"abc", true, "multiple stars zero-length");
  ExpectMatch(L"a*b*c", L"aXXbYYd", false, "multiple stars mismatch");
  ExpectMatch(L"*", L"anything.txt", true, "single star matches all");
  ExpectMatch(L"???", L"abc", true, "three question marks");
  ExpectMatch(L"???", L"ab", false, "three question marks too short");

  // Pathological wildcard must complete in linear/fast time (no exponential blowup)
  auto t0 = std::chrono::steady_clock::now();
  ExpectMatch(L"a*a*a*a*a*a*a*a*a*b",
              L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
              false, "pathological wildcard non-match");
  auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
  ExpectTrue(elapsedMs < 100, "pathological wildcard finishes in <100ms");
}

void RunCombinedAndEdgeCaseTests() {
  ExpectMatch(L"<*.cpp | *.h> !test !mock", L"MainFrm.cpp", true,
              "combined source filter match");
  ExpectMatch(L"<*.cpp | *.h> !test !mock", L"MainFrm.h", true,
              "combined source filter header match");
  ExpectMatch(L"<*.cpp | *.h> !test !mock", L"MainFrmTest.cpp", false,
              "combined source filter excludes test");
  ExpectMatch(L"<*.cpp | *.h> !test !mock", L"MockView.h", false,
              "combined source filter excludes mock");
  ExpectMatch(L"<*.cpp | *.h> !test !mock", L"readme.md", false,
              "combined source filter excludes md");

  // Malformed / partial queries while user is typing
  ExpectMatch(L"!", L"anything.txt", true, "dangling bang");
  ExpectMatch(L"|", L"anything.txt", true, "dangling pipe");
  ExpectMatch(L"| foo", L"foo.txt", true, "leading pipe");
  ExpectMatch(L"foo |", L"foo.txt", true, "trailing pipe");
  ExpectMatch(L"foo !", L"foo.txt", true, "trailing bang");
  ExpectMatch(L"<>", L"anything.txt", true, "empty group");
  ExpectMatch(L">", L"anything.txt", true, "stray close group");
  ExpectMatch(L"\"\"", L"anything.txt", true, "empty quotes");
}

void RunHighlightTests() {
  ExpectHighlights(L"main cpp", {L"main", L"cpp"}, "highlight AND terms");
  ExpectHighlights(L"main !test", {L"main"}, "highlight skips NOT term");
  ExpectHighlights(L"!<foo | bar> baz", {L"baz"},
                   "highlight skips negated group");
  ExpectHighlights(L"\"my file\" | *.cpp", {L"my file", L".cpp"},
                   "highlight phrase and wildcard literal");
  ExpectHighlights(L"test?.d.ts", {L"test", L".d.ts"},
                   "highlight splits wildcard chars");
}

}  // namespace

int main() {
  RunEmptyAndPlainTests();
  RunAndOperatorTests();
  RunOrOperatorTests();
  RunPrecedenceAndGroupingTests();
  RunNotOperatorTests();
  RunExactPhraseTests();
  RunWildcardTests();
  RunCombinedAndEdgeCaseTests();
  RunHighlightTests();

  std::cout << "SearchQueryTests: " << g_passed << " passed, " << g_failed
            << " failed.\n";
  return (g_failed == 0) ? 0 : 1;
}
