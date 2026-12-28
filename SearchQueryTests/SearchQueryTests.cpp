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

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "stdafx.h"
#include <psapi.h>
#include "CompactFileIndex.h"
#include "../ExplorerXP/Search/FileCollector.h"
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

namespace fs = std::filesystem;

struct TempTestDir {
  fs::path root;

  TempTestDir() {
    auto base = fs::temp_directory_path();
    auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    root = base / (L"ExplorerXP_FileCollectorTests_" + std::to_wstring(stamp));
    fs::create_directories(root);
  }

  ~TempTestDir() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

void WriteFileBytes(const fs::path& p, const std::string& content) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
}

bool EqualsIgnoreCase(const std::wstring& a, const std::wstring& b) {
  return a.size() == b.size() &&
         ::CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                b.c_str(), static_cast<int>(b.size()),
                                TRUE) == CSTR_EQUAL;
}

void RunFileCollectorPathAddAndModifyTests() {
  TempTestDir tmp;
  CFileCollector fc;

  const fs::path fileA = tmp.root / L"alpha.txt";
  const fs::path fileB = tmp.root / L"beta.log";
  WriteFileBytes(fileA, "hello");
  WriteFileBytes(fileB, "1234567890");

  ExpectTrue(!fc.isUsnMonitored(tmp.root.wstring()[0]),
             "fresh collector drive is not USN-monitored");

  ExpectTrue(fc.apply_path_added(fileA.wstring()),
             "apply_path_added succeeds for alpha.txt");
  ExpectTrue(fc.apply_path_added(fileB.wstring()),
             "apply_path_added succeeds for beta.log");
  ExpectTrue(fc.getCount() == 2, "count is 2 after adding two files");

  // Duplicate add should update in place, not duplicate
  ExpectTrue(fc.apply_path_added(fileA.wstring()),
             "duplicate apply_path_added succeeds");
  ExpectTrue(fc.getCount() == 2, "duplicate add does not increase count");

  // Verify match_string and metadata
  TMftFileInfofoVector matches;
  ExpectTrue(fc.match_string(L"alpha", matches), "match_string finds alpha");
  ExpectTrue(matches.size() == 1, "alpha returns 1 match");
  if (matches.size() == 1) {
    ExpectTrue(matches[0].fileSize == 5, "alpha.txt initial size is 5");
    ExpectTrue(matches[0].type == FileType::NormalFile,
               "alpha.txt type is NormalFile");
    ExpectTrue(EqualsIgnoreCase(fc.getFullPath(matches[0]), fileA.wstring()),
               "alpha.txt getFullPath matches disk path");
  }

  // Modify file size on disk and call apply_path_modified (mixed case)
  WriteFileBytes(fileA, "hello world from unified monitor!");
  std::wstring upperFileA = fileA.wstring();
  for (auto& ch : upperFileA) ch = static_cast<wchar_t>(::towupper(ch));
  ExpectTrue(fc.apply_path_modified(upperFileA),
             "apply_path_modified detects size change case-insensitively");
  ExpectTrue(!fc.apply_path_modified(fileA.wstring()),
             "apply_path_modified returns false when unchanged");

  fc.match_string(L"alpha", matches);
  ExpectTrue(matches.size() == 1 && matches[0].fileSize == 33,
             "alpha.txt updated size is 33");

  // System $-prefixed files should be ignored
  const fs::path sysFile = tmp.root / L"$RecycleTest.tmp";
  WriteFileBytes(sysFile, "x");
  ExpectTrue(!fc.apply_path_added(sysFile.wstring()),
             "apply_path_added ignores $-prefixed names");
  ExpectTrue(fc.getCount() == 2, "count remains 2 after ignored $ file");
}

void RunFileCollectorFolderSubtreeAndRenameTests() {
  TempTestDir tmp;
  CFileCollector fc;

  const fs::path dirA = tmp.root / L"ProjectA";
  const fs::path subA = dirA / L"src";
  const fs::path fileInSub = subA / L"engine.cpp";
  const fs::path siblingDir = tmp.root / L"KeepMe";
  const fs::path siblingFile = siblingDir / L"notes.txt";

  fs::create_directories(subA);
  fs::create_directories(siblingDir);
  WriteFileBytes(fileInSub, "int main() { return 0; }");
  WriteFileBytes(siblingFile, "keep");

  // Adding a folder should recursively index its subtree
  ExpectTrue(fc.apply_path_added(dirA.wstring()),
             "apply_path_added indexes folder ProjectA and subtree");
  ExpectTrue(fc.apply_path_added(siblingDir.wstring()),
             "apply_path_added indexes sibling folder KeepMe");
  ExpectTrue(fc.getCount() == 5,
             "count includes ProjectA, src, engine.cpp, KeepMe, notes.txt");

  // Rename file in place
  const fs::path fileRenamed = subA / L"core.cpp";
  fs::rename(fileInSub, fileRenamed);
  ExpectTrue(fc.apply_path_renamed(fileInSub.wstring(), fileRenamed.wstring()),
             "apply_path_renamed renames file in place");

  TMftFileInfofoVector matches;
  fc.match_string(L"engine.cpp", matches);
  ExpectTrue(matches.empty(), "old filename engine.cpp no longer matches");
  fc.match_string(L"core.cpp", matches);
  ExpectTrue(matches.size() == 1 &&
                 EqualsIgnoreCase(fc.getFullPath(matches[0]),
                                  fileRenamed.wstring()),
             "new filename core.cpp matches with updated path");

  // Rename parent folder ProjectA -> ProjectB
  const fs::path dirB = tmp.root / L"ProjectB";
  const fs::path movedFile = dirB / L"src" / L"core.cpp";
  fs::rename(dirA, dirB);
  ExpectTrue(fc.apply_path_renamed(dirA.wstring(), dirB.wstring()),
             "apply_path_renamed renames folder ProjectA to ProjectB");

  fc.match_string(L"core.cpp", matches);
  ExpectTrue(matches.size() == 1 &&
                 EqualsIgnoreCase(fc.getFullPath(matches[0]),
                                  movedFile.wstring()),
             "descendant path updated after parent folder rename");

  // Subsequent modify on moved descendant must still work via _pathToIndex
  WriteFileBytes(movedFile, "int main() { return 42; } // updated");
  ExpectTrue(fc.apply_path_modified(movedFile.wstring()),
             "apply_path_modified works on descendant after folder rename");
  fc.match_string(L"core.cpp", matches);
  ExpectTrue(matches.size() == 1 && matches[0].fileSize == 36,
             "descendant size updated to 36 after folder rename");

  // Remove folder ProjectB subtree; sibling KeepMe must remain intact
  ExpectTrue(fc.apply_path_removed(dirB.wstring()),
             "apply_path_removed removes ProjectB subtree");
  ExpectTrue(fc.getCount() == 2,
             "only KeepMe and notes.txt remain after subtree removal");
  fc.match_string(L"core.cpp", matches);
  ExpectTrue(matches.empty(), "core.cpp removed with parent subtree");
  fc.match_string(L"notes.txt", matches);
  ExpectTrue(matches.size() == 1, "sibling notes.txt remains indexed");
}

void RunFileCollectorSwapPopAndRemoveDriveTests() {
  TempTestDir tmp;
  CFileCollector fc;

  const fs::path f1 = tmp.root / L"first.txt";
  const fs::path f2 = tmp.root / L"second.txt";
  const fs::path f3 = tmp.root / L"third.txt";
  WriteFileBytes(f1, "a");
  WriteFileBytes(f2, "bb");
  WriteFileBytes(f3, "ccc");

  fc.apply_path_added(f1.wstring());
  fc.apply_path_added(f2.wstring());
  fc.apply_path_added(f3.wstring());
  ExpectTrue(fc.getCount() == 3, "three files added for swap-pop test");

  // Remove first item so third.txt is swapped into index 0
  ExpectTrue(fc.apply_path_removed(f1.wstring()),
             "remove first.txt succeeds");
  ExpectTrue(fc.getCount() == 2, "count is 2 after removing first.txt");

  // Modify the swapped item (third.txt) to verify _pathToIndex stayed consistent
  WriteFileBytes(f3, "ccccccc");
  ExpectTrue(fc.apply_path_modified(f3.wstring()),
             "swapped item third.txt is still addressable after swap-and-pop");

  TMftFileInfofoVector matches;
  fc.match_string(L"third.txt", matches);
  ExpectTrue(matches.size() == 1 && matches[0].fileSize == 7,
             "swapped item third.txt has updated size 7");

  // remove_drive clears all entries for that drive
  wchar_t driveLetter = tmp.root.wstring()[0];
  fc.remove_drive(driveLetter);
  ExpectTrue(fc.getCount() == 0, "remove_drive clears all entries on drive");
  fc.match_string(L"second.txt", matches);
  ExpectTrue(matches.empty(), "second.txt gone after remove_drive");
}

void RunFsChangeEventAndTrailingSlashTests() {
  TempTestDir tmp;
  CFileCollector fc;

  const fs::path dir = tmp.root / L"TrailDir";
  fs::create_directories(dir);
  std::wstring dirWithSlash = dir.wstring() + L"\\";

  ExpectTrue(fc.apply_path_added(dirWithSlash),
             "apply_path_added handles trailing backslash on directory");
  ExpectTrue(fc.getCount() == 1, "count is 1 after adding TrailDir");
  ExpectTrue(fc.apply_path_removed(dirWithSlash),
             "apply_path_removed handles trailing backslash on directory");
  ExpectTrue(fc.getCount() == 0, "count is 0 after removing TrailDir");

  // Verify FsChangeEvent default initialization
  FsChangeEvent ev;
  ExpectTrue(ev.type == FsChangeEvent::Type::Modified && ev.path.empty() &&
                 ev.newPath.empty(),
             "FsChangeEvent default state");

  // Verify .ts (TypeScript) is not classified as Video, while .mp4/.m2ts are
  const fs::path tsFile = tmp.root / L"app.ts";
  const fs::path mp4File = tmp.root / L"clip.mp4";
  const fs::path m2tsFile = tmp.root / L"stream.m2ts";
  WriteFileBytes(tsFile, "export const x = 1;");
  WriteFileBytes(mp4File, "video");
  WriteFileBytes(m2tsFile, "stream");
  fc.apply_path_added(tsFile.wstring());
  fc.apply_path_added(mp4File.wstring());
  fc.apply_path_added(m2tsFile.wstring());
  TMftFileInfofoVector videoMatches;
  fc.match_string(L"", videoMatches, SearchCategory::Video);
  ExpectTrue(videoMatches.size() == 2,
             "Video category matches .mp4 and .m2ts but excludes .ts");
}

void RunFileCollectorFolderSizeTests() {
  TempTestDir tmp;
  CFileCollector fc;

  const fs::path rootA = tmp.root / L"RootA";
  const fs::path sub1 = rootA / L"Sub1";
  const fs::path emptyDir = rootA / L"EmptySub";
  const fs::path rootB = tmp.root / L"RootB";
  const fs::path file1 = sub1 / L"one.bin";
  const fs::path file2 = rootA / L"two.bin";

  fs::create_directories(sub1);
  fs::create_directories(emptyDir);
  fs::create_directories(rootB);
  WriteFileBytes(file1, std::string(100, 'a'));   // 100 bytes -> 4096 on disk
  WriteFileBytes(file2, std::string(5000, 'b'));  // 5000 bytes -> 8192 on disk

  ExpectTrue(fc.apply_path_added(rootA.wstring()), "add RootA subtree");
  ExpectTrue(fc.apply_path_added(rootB.wstring()), "add RootB empty dir");

  ULONGLONG sz = 0, szDisk = 0;

  // Empty folders report 0/0 and return true
  ExpectTrue(fc.getFolderSize(emptyDir.wstring(), sz, szDisk) && sz == 0 &&
                 szDisk == 0,
             "EmptySub size is 0 / 0");
  ExpectTrue(fc.getFolderSize(rootB.wstring(), sz, szDisk) && sz == 0 &&
                 szDisk == 0,
             "RootB initial size is 0 / 0");

  // Sub1 and RootA roll up nested files
  ExpectTrue(fc.getFolderSize(sub1.wstring(), sz, szDisk) && sz == 100 &&
                 szDisk == 4096,
             "Sub1 size is 100 / 4096");
  ExpectTrue(fc.getFolderSize(rootA.wstring(), sz, szDisk) && sz == 5100 &&
                 szDisk == 12288,
             "RootA size is 5100 / 12288");

  // Modify file1: 100 -> 4500 bytes (4096 -> 8192 on disk)
  WriteFileBytes(file1, std::string(4500, 'a'));
  ExpectTrue(fc.apply_path_modified(file1.wstring()), "modify file1 to 4500");
  ExpectTrue(fc.getFolderSize(sub1.wstring(), sz, szDisk) && sz == 4500 &&
                 szDisk == 8192,
             "Sub1 updated size is 4500 / 8192");
  ExpectTrue(fc.getFolderSize(rootA.wstring(), sz, szDisk) && sz == 9500 &&
                 szDisk == 16384,
             "RootA updated size is 9500 / 16384");

  // Move file2 from RootA -> RootB
  const fs::path movedFile2 = rootB / L"two.bin";
  fs::rename(file2, movedFile2);
  ExpectTrue(fc.apply_path_renamed(file2.wstring(), movedFile2.wstring()),
             "move file2 from RootA to RootB");
  ExpectTrue(fc.getFolderSize(rootA.wstring(), sz, szDisk) && sz == 4500 &&
                 szDisk == 8192,
             "RootA shrunk to 4500 / 8192 after file2 move");
  ExpectTrue(fc.getFolderSize(rootB.wstring(), sz, szDisk) && sz == 5000 &&
                 szDisk == 8192,
             "RootB grew to 5000 / 8192 after file2 move");

  // Move folder Sub1 from RootA -> RootB/SubMoved
  const fs::path movedSub1 = rootB / L"SubMoved";
  fs::rename(sub1, movedSub1);
  ExpectTrue(fc.apply_path_renamed(sub1.wstring(), movedSub1.wstring()),
             "move folder Sub1 from RootA to RootB/SubMoved");
  ExpectTrue(fc.getFolderSize(rootA.wstring(), sz, szDisk) && sz == 0 &&
                 szDisk == 0,
             "RootA is 0 / 0 after Sub1 moved out");
  ExpectTrue(fc.getFolderSize(movedSub1.wstring(), sz, szDisk) && sz == 4500 &&
                 szDisk == 8192,
             "RootB/SubMoved keeps 4500 / 8192");
  ExpectTrue(fc.getFolderSize(rootB.wstring(), sz, szDisk) && sz == 9500 &&
                 szDisk == 16384,
             "RootB grew to 9500 / 16384 after Sub1 moved in");

  // Delete SubMoved subtree -> RootB should drop back to 5000 / 8192
  ExpectTrue(fc.apply_path_removed(movedSub1.wstring()),
             "remove RootB/SubMoved subtree");
  ExpectTrue(!fc.getFolderSize(movedSub1.wstring(), sz, szDisk),
             "deleted folder no longer in folder size cache");
  ExpectTrue(fc.getFolderSize(rootB.wstring(), sz, szDisk) && sz == 5000 &&
                 szDisk == 8192,
             "RootB dropped back to 5000 / 8192 after SubMoved deletion");

  // remove_drive clears folder size cache
  fc.remove_drive(tmp.root.wstring()[0]);
  ExpectTrue(!fc.getFolderSize(rootB.wstring(), sz, szDisk),
             "remove_drive clears folder sizes");
}

void RunCompactIndexCorrectnessTests() {
  using namespace compact_index;

  // 1. FlatU64U32Map insert / find / overwrite / erase / tombstone reuse
  compact_index::FlatU64U32Map map;
  for (uint32_t i = 1; i <= 5000; ++i) {
    map.insertOrAssign(static_cast<uint64_t>(i) * 17ULL, i);
  }
  ExpectTrue(map.size() == 5000, "FlatU64U32Map size is 5000");
  for (uint32_t i = 1; i <= 5000; ++i) {
    uint32_t v = 0;
    if (!map.find(static_cast<uint64_t>(i) * 17ULL, v) || v != i) {
      ExpectTrue(false, "FlatU64U32Map find mismatch");
      break;
    }
  }
  ++g_passed;
  for (uint32_t i = 1; i <= 2500; ++i) {
    map.erase(static_cast<uint64_t>(i) * 17ULL);
  }
  ExpectTrue(map.size() == 2500, "FlatU64U32Map size is 2500 after erases");
  for (uint32_t i = 1; i <= 2500; ++i) {
    map.insertOrAssign(static_cast<uint64_t>(i) * 17ULL, i + 10000);
  }
  uint32_t vCheck = 0;
  ExpectTrue(map.find(17ULL, vCheck) && vCheck == 10001,
             "FlatU64U32Map tombstone reuse works");

  // 2. CompactFileIndex hierarchy, Unicode names, folder sizes, live updates
  CompactFileIndex idx;
  constexpr uint8_t kDriveC = 2;  // 'C' - 'A'
  uint32_t pUsers = idx.addFolder(kDriveC, 100, 0, L"Users");
  uint32_t pDocs = idx.addFolder(kDriveC, 101, pUsers, L"Documents");
  uint32_t pEmpty = idx.addFolder(kDriveC, 102, pDocs, L"Empty");
  uint32_t pUnicode = idx.addFolder(kDriveC, 103, pDocs, L"\u041F\u0440\u043E\u0435\u043A\u0442");

  idx.addFileBulk(kDriveC, 200, pDocs, L"report_2026.pdf", 5000);
  uint32_t unicodeEntryIdx =
      idx.addFileBulk(kDriveC, 201, pUnicode, L"\u0444\u0430\u0439\u043B.txt", 100);
  idx.finalizeAfterBulkLoad();

  ExpectTrue(idx.fileCount() == 6, "CompactFileIndex has 6 entries (4 dirs + 2 files)");
  ExpectTrue(idx.folderCount() == 4, "CompactFileIndex has 4 folders");
  ExpectTrue(
      EqualsIgnoreCase(idx.getFullPath(unicodeEntryIdx),
                       L"C:\\Users\\Documents\\\u041F\u0440\u043E\u0435\u043A\u0442\\\u0444\u0430\u0439\u043B.txt"),
      "CompactFileIndex reconstructs Unicode full path");

  uint64_t sz = 0, szDisk = 0;
  ExpectTrue(idx.getFolderSize(L"C:\\Users\\Documents\\Empty", sz, szDisk) &&
                 sz == 0 && szDisk == 0,
             "CompactFileIndex empty folder size is 0/0");
  ExpectTrue(idx.getFolderSize(L"c:\\users\\documents\\", sz, szDisk) &&
                 sz == 5100 && szDisk == 12288,
             "CompactFileIndex Documents size is 5100 / 12288");
  ExpectTrue(idx.getFolderSize(L"C:\\Users", sz, szDisk) && sz == 5100 &&
                 szDisk == 12288,
             "CompactFileIndex Users rolled up to 5100 / 12288");
  ExpectTrue(idx.getFolderSize(L"C:\\", sz, szDisk) && sz == 5100 &&
                 szDisk == 12288,
             "CompactFileIndex root C:\\ rolled up to 5100 / 12288");

  // Live size delta update
  ExpectTrue(idx.updateFileSizeByFrn(kDriveC, 201, 4500),
             "CompactFileIndex live updateFileSizeByFrn succeeds");
  ExpectTrue(idx.getFolderSize(L"C:\\Users\\Documents", sz, szDisk) &&
                 sz == 9500 && szDisk == 16384,
             "CompactFileIndex Documents live size updated to 9500 / 16384");
  ExpectTrue(idx.getFolderSize(L"C:\\Users", sz, szDisk) && sz == 9500 &&
                 szDisk == 16384,
             "CompactFileIndex Users live size updated to 9500 / 16384");

  // Query test
  std::vector<uint32_t> hits;
  idx.matchQuery(L"report 2026", hits);
  ExpectTrue(hits.size() == 1, "CompactFileIndex matchQuery finds report_2026.pdf");
  (void)pEmpty;
}

void PrintProcessMemory(const char* label) {
  PROCESS_MEMORY_COUNTERS_EX pmc = {};
  pmc.cb = sizeof(pmc);
  if (::K32GetProcessMemoryInfo(::GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                sizeof(pmc))) {
    double wsMb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    double privMb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
    std::cout << std::fixed << std::setprecision(1) << "  [OS Memory - "
              << label << "] WorkingSet: " << wsMb
              << " MB | PrivateBytes: " << privMb << " MB\n";
  }
}

void RunCompactIndex8MSimulation() {
  using namespace compact_index;
  constexpr size_t kTotalEntries = 8'000'000;
  constexpr size_t kNumFolders = 800'000;
  constexpr size_t kNumFiles = kTotalEntries - kNumFolders;

  std::cout << "\n=== CompactFileIndex 8,000,000-Entry Simulation ===\n";
  PrintProcessMemory("Before");

  CompactFileIndex idx;
  idx.reserve(kTotalEntries, kNumFolders, kTotalEntries * 24);

  auto t0 = std::chrono::steady_clock::now();

  // Build realistic 4-level folder tree across 2 drives (C: and D:)
  uint64_t nextFrn = 100;
  char nameBuf[64];
  constexpr size_t kTopDirs = 40;
  constexpr size_t kLvl2PerTop = 25;
  constexpr size_t kLvl3PerLvl2 = 40;  // 40 * 25 * 40 = 40,000 lvl3 dirs
  // Remaining ~758,960 folders at lvl4 (~19 per lvl3)

  std::vector<uint32_t> lvl1, lvl2, lvl3;
  lvl1.reserve(kTopDirs);
  lvl2.reserve(kTopDirs * kLvl2PerTop);
  lvl3.reserve(kTopDirs * kLvl2PerTop * kLvl3PerLvl2);

  size_t foldersCreated = 0;
  for (size_t i = 0; i < kTopDirs && foldersCreated < kNumFolders; ++i) {
    uint8_t drv = (i < 20) ? 2 : 3;  // C: or D:
    int len = std::snprintf(nameBuf, sizeof(nameBuf), "TopFolder_%02zu", i);
    lvl1.push_back(idx.addFolderRawUtf8(drv, nextFrn++, 0,
                                        std::string_view(nameBuf, len)));
    ++foldersCreated;
  }
  for (size_t i = 0; i < lvl1.size() && foldersCreated < kNumFolders; ++i) {
    uint8_t drv = (i < 20) ? 2 : 3;
    for (size_t j = 0; j < kLvl2PerTop && foldersCreated < kNumFolders; ++j) {
      int len = std::snprintf(nameBuf, sizeof(nameBuf), "ProjectGroup_%02zu", j);
      lvl2.push_back(idx.addFolderRawUtf8(drv, nextFrn++, lvl1[i],
                                          std::string_view(nameBuf, len)));
      ++foldersCreated;
    }
  }
  for (size_t i = 0; i < lvl2.size() && foldersCreated < kNumFolders; ++i) {
    uint8_t drv = (i < lvl2.size() / 2) ? 2 : 3;
    for (size_t j = 0; j < kLvl3PerLvl2 && foldersCreated < kNumFolders; ++j) {
      int len = std::snprintf(nameBuf, sizeof(nameBuf), "Module_%03zu_src", j);
      lvl3.push_back(idx.addFolderRawUtf8(drv, nextFrn++, lvl2[i],
                                          std::string_view(nameBuf, len)));
      ++foldersCreated;
    }
  }
  size_t l3Count = lvl3.size();
  while (foldersCreated < kNumFolders) {
    size_t parentIdx = foldersCreated % l3Count;
    uint8_t drv = (parentIdx < l3Count / 2) ? 2 : 3;
    int len =
        std::snprintf(nameBuf, sizeof(nameBuf), "SubDir_%06zu", foldersCreated);
    idx.addFolderRawUtf8(drv, nextFrn++, lvl3[parentIdx],
                         std::string_view(nameBuf, len));
    ++foldersCreated;
  }

  // Free temporary tree vectors before measuring
  lvl1.clear();
  lvl1.shrink_to_fit();
  lvl2.clear();
  lvl2.shrink_to_fit();
  lvl3.clear();
  lvl3.shrink_to_fit();

  // Populate 7,200,000 files (~24-byte realistic names) across all 800,000 folders
  static const char* kExts[] = {".cpp", ".h", ".txt", ".png", ".jpg",
                                ".mp4", ".pdf", ".json", ".dll", ".log"};
  uint64_t sampleFileFrn = 0;
  uint8_t sampleFileDrv = 2;
  for (size_t i = 0; i < kNumFiles; ++i) {
    uint32_t pid = static_cast<uint32_t>((i % kNumFolders) + 1);
    uint8_t drv = (pid <= kNumFolders / 2) ? 2 : 3;
    int len = std::snprintf(nameBuf, sizeof(nameBuf), "asset_file_%07zu%s", i,
                            kExts[i % 10]);
    uint64_t frn = nextFrn++;
    if (i == 123456) {
      sampleFileFrn = frn;
      sampleFileDrv = drv;
    }
    uint64_t fsize = ((i * 2654435761ULL) & 0xFFFFFULL) + 128ULL;
    idx.addFileBulkRawUtf8(drv, frn, pid, std::string_view(nameBuf, len),
                           fsize);
  }
  idx.shrinkToFit();
  auto tPopulate = std::chrono::steady_clock::now();

  idx.finalizeAfterBulkLoad();
  auto tFinalize = std::chrono::steady_clock::now();

  // Measure 10,000 folder size lookups
  std::wstring sampleFolder;
  idx.reconstructFolderPath(100, sampleFolder);
  uint64_t sz = 0, szDisk = 0;
  auto tLookup0 = std::chrono::steady_clock::now();
  size_t hitsFound = 0;
  for (int i = 0; i < 10000; ++i) {
    if (idx.getFolderSize(sampleFolder, sz, szDisk)) {
      ++hitsFound;
    }
  }
  auto tLookup1 = std::chrono::steady_clock::now();

  // Measure 10,000 live incremental file size updates
  auto tDelta0 = std::chrono::steady_clock::now();
  for (uint64_t i = 0; i < 10000; ++i) {
    idx.updateFileSizeByFrn(sampleFileDrv, sampleFileFrn, 4096 + i * 17);
  }
  auto tDelta1 = std::chrono::steady_clock::now();

  // Measure full search across all 8,000,000 entries
  std::vector<uint32_t> searchHits;
  auto tSearch0 = std::chrono::steady_clock::now();
  idx.matchQuery(L"asset_file_00123 *.mp4", searchHits);
  auto tSearch1 = std::chrono::steady_clock::now();

  auto ms = [](auto a, auto b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
  };

  MemoryStats m = idx.getMemoryStats();
  auto toMb = [](size_t bytes) {
    return static_cast<double>(bytes) / (1024.0 * 1024.0);
  };

  std::cout << std::fixed << std::setprecision(1);
  std::cout << "  Entries: " << idx.fileCount()
            << " (" << idx.folderCount() << " folders)\n";
  std::cout << "  Memory Breakdown:\n";
  std::cout << "    _entries (40B/entry):     " << toMb(m.entriesBytes) << " MB\n";
  std::cout << "    _nameArena (UTF-8 flat):  " << toMb(m.nameArenaBytes) << " MB\n";
  std::cout << "    _frnToIndex (12B flat):   " << toMb(m.frnMapBytes) << " MB\n";
  std::cout << "    _folders (28B/folder):    " << toMb(m.foldersBytes) << " MB\n";
  std::cout << "    _folderFrnToPathId (12B): " << toMb(m.folderFrnMapBytes) << " MB\n";
  std::cout << "    _pathHashToPathId (12B):  " << toMb(m.pathHashMapBytes) << " MB\n";
  std::cout << "    TOTAL INDEX BYTES:        " << toMb(m.totalBytes())
            << " MB (" << (static_cast<double>(m.totalBytes()) / kTotalEntries)
            << " bytes/entry)\n";
  PrintProcessMemory("After 8M Load");

  std::cout << "  Timings:\n";
  std::cout << "    Populate 8M entries:      " << ms(t0, tPopulate) << " ms\n";
  std::cout << "    Finalize (sizes+hashes):  " << ms(tPopulate, tFinalize) << " ms\n";
  std::cout << "    10,000 getFolderSize():   " << ms(tLookup0, tLookup1)
            << " ms (hits=" << hitsFound << ", size=" << sz << ")\n";
  std::cout << "    10,000 live size deltas:  " << ms(tDelta0, tDelta1) << " ms\n";
  std::cout << "    Search 8M entries:        " << ms(tSearch0, tSearch1)
            << " ms (matches=" << searchHits.size() << ")\n";
}

}  // namespace

int main(int argc, char** argv) {
  RunEmptyAndPlainTests();
  RunAndOperatorTests();
  RunOrOperatorTests();
  RunPrecedenceAndGroupingTests();
  RunNotOperatorTests();
  RunExactPhraseTests();
  RunWildcardTests();
  RunCombinedAndEdgeCaseTests();
  RunHighlightTests();
  RunFileCollectorPathAddAndModifyTests();
  RunFileCollectorFolderSubtreeAndRenameTests();
  RunFileCollectorSwapPopAndRemoveDriveTests();
  RunFsChangeEventAndTrailingSlashTests();
  RunFileCollectorFolderSizeTests();
  RunCompactIndexCorrectnessTests();

  std::cout << "SearchQueryTests: " << g_passed << " passed, " << g_failed
            << " failed.\n";

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--bench-8m") == 0) {
      RunCompactIndex8MSimulation();
    }
  }
  return (g_failed == 0) ? 0 : 1;
}
