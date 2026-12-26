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

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <intrin.h>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "../ExplorerXP/Search/SearchQuery.h"

namespace compact_index {

inline uint64_t ComputeSizeOnDisk(uint64_t size) noexcept {
  return (size == 0) ? 0ULL : (((size + 4095ULL) / 4096ULL) * 4096ULL);
}

inline void ApplySignedDelta(uint64_t& target, int64_t delta) noexcept {
  if (delta >= 0) {
    target += static_cast<uint64_t>(delta);
  } else {
    uint64_t mag = static_cast<uint64_t>(-(delta + 1)) + 1ULL;
    target = (target > mag) ? (target - mag) : 0ULL;
  }
}

inline uint64_t MixHash64(uint64_t x) noexcept {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return x;
}

inline size_t FastRange(uint64_t hash, size_t range) noexcept {
#if defined(_M_X64)
  unsigned __int64 hi = 0;
  (void)_umul128(hash, static_cast<unsigned __int64>(range), &hi);
  return static_cast<size_t>(hi);
#else
  return static_cast<size_t>(hash % range);
#endif
}

// Case-insensitive FNV-1a 64-bit hash for normalized full paths (ASCII fast
// path; non-ASCII lowercased via CharLowerW).
inline uint64_t HashPathLower(std::wstring_view path) noexcept {
  while (path.size() > 3 && path.back() == L'\\') {
    path.remove_suffix(1);
  }
  uint64_t h = 14695981039346656037ULL;
  for (wchar_t ch : path) {
    wchar_t low = (ch >= L'A' && ch <= L'Z')
                      ? static_cast<wchar_t>(ch + (L'a' - L'A'))
                      : (ch < 128 ? ch
                                  : static_cast<wchar_t>(reinterpret_cast<uintptr_t>(
                                        ::CharLowerW(reinterpret_cast<LPWSTR>(
                                            static_cast<uintptr_t>(ch))))));
    h ^= static_cast<uint64_t>(static_cast<uint16_t>(low));
    h *= 1099511628211ULL;
  }
  return h;
}

// Flat open-addressing hash map (12 bytes/slot, zero per-entry heap allocs).
class FlatU64U32Map {
 public:
  static constexpr uint64_t kEmpty = (std::numeric_limits<uint64_t>::max)();
  static constexpr uint64_t kTombstone =
      (std::numeric_limits<uint64_t>::max)() - 1;

#pragma pack(push, 4)
  struct Slot {
    uint64_t key = kEmpty;
    uint32_t value = 0;
  };
#pragma pack(pop)
  static_assert(sizeof(Slot) == 12, "Slot must be 12 bytes");

  void reserve(size_t expectedItems) {
    if (expectedItems == 0)
      return;
    // Target ~70% load factor (non-power-of-2 via FastRange saves huge RAM)
    size_t targetCap = static_cast<size_t>(expectedItems * 10 / 7) + 16;
    if (targetCap > _slots.size()) {
      rehash(targetCap);
    }
  }

  void clear() {
    _slots.clear();
    _slots.shrink_to_fit();
    _size = 0;
    _tombstones = 0;
  }

  size_t size() const noexcept { return _size; }
  size_t capacity() const noexcept { return _slots.size(); }
  size_t memoryBytes() const noexcept { return _slots.capacity() * sizeof(Slot); }

  void insertOrAssign(uint64_t key, uint32_t value) {
    if ((_size + _tombstones + 1) * 10 >= _slots.size() * 7) {
      size_t newCap = _slots.empty() ? 64 : (_slots.size() * 3 / 2 + 16);
      if (_size * 2 < _slots.size() && _tombstones > _size / 4) {
        newCap = _slots.size();  // reclaim tombstones in place
      }
      rehash(newCap);
    }
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    size_t firstTombstone = cap;
    for (;;) {
      Slot& s = _slots[idx];
      if (s.key == key) {
        s.value = value;
        return;
      }
      if (s.key == kEmpty) {
        if (firstTombstone != cap) {
          _slots[firstTombstone] = {key, value};
          --_tombstones;
        } else {
          s = {key, value};
        }
        ++_size;
        return;
      }
      if (s.key == kTombstone && firstTombstone == cap) {
        firstTombstone = idx;
      }
      if (++idx == cap)
        idx = 0;
    }
  }

  bool find(uint64_t key, uint32_t& outValue) const noexcept {
    if (_slots.empty())
      return false;
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    for (;;) {
      const Slot& s = _slots[idx];
      if (s.key == key) {
        outValue = s.value;
        return true;
      }
      if (s.key == kEmpty) {
        return false;
      }
      if (++idx == cap)
        idx = 0;
    }
  }

  bool erase(uint64_t key) noexcept {
    if (_slots.empty())
      return false;
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    for (;;) {
      Slot& s = _slots[idx];
      if (s.key == key) {
        s.key = kTombstone;
        s.value = 0;
        --_size;
        ++_tombstones;
        return true;
      }
      if (s.key == kEmpty) {
        return false;
      }
      if (++idx == cap)
        idx = 0;
    }
  }

  // Multi-probe helper for path-hash collisions: invokes predicate(value) for
  // every slot matching `key` until predicate returns true.
  template <typename Pred>
  bool findMatching(uint64_t key, Pred&& pred) const {
    if (_slots.empty())
      return false;
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    for (;;) {
      const Slot& s = _slots[idx];
      if (s.key == key) {
        if (pred(s.value))
          return true;
      } else if (s.key == kEmpty) {
        return false;
      }
      if (++idx == cap)
        idx = 0;
    }
  }

 private:
  void rehash(size_t newCap) {
    std::vector<Slot> next(newCap);
    for (const auto& s : _slots) {
      if (s.key != kEmpty && s.key != kTombstone) {
        size_t idx = FastRange(MixHash64(s.key), newCap);
        while (next[idx].key != kEmpty) {
          if (++idx == newCap)
            idx = 0;
        }
        next[idx] = s;
      }
    }
    _slots.swap(next);
    _tombstones = 0;
  }

  std::vector<Slot> _slots;
  size_t _size = 0;
  size_t _tombstones = 0;
};

// Compact 40-byte file entry (zero heap allocations per file).
struct CompactFileEntry {
  uint64_t fileId = 0;
  uint64_t fileSize = 0;
  uint64_t lastWriteTime = 0;
  uint32_t nameOffset = 0;
  uint32_t pathId = 0;
  uint32_t attributes = 0;
  uint16_t nameLen = 0;
  uint8_t driveIdx = 0;  // 0..25 ('A'..'Z')
  uint8_t type = 0;      // 0 = NormalFile, 1 = Folder, 2 = SymbolicLink
};
static_assert(sizeof(CompactFileEntry) == 40,
              "CompactFileEntry must be 40 bytes");

// Compact 28-byte folder tree node + live precalculated folder size.
#pragma pack(push, 4)
struct CompactFolderNode {
  uint32_t parentPathId = 0;  // 0 = drive root
  uint32_t nameOffset = 0;    // offset into _nameArena (reuses folder's name)
  uint16_t nameLen = 0;
  uint8_t driveIdx = 0;
  uint8_t alive = 1;
  uint64_t size = 0;
  uint64_t sizeOnDisk = 0;
};
#pragma pack(pop)
static_assert(sizeof(CompactFolderNode) == 28,
              "CompactFolderNode must be 28 bytes");

struct MemoryStats {
  size_t entriesBytes = 0;
  size_t nameArenaBytes = 0;
  size_t frnMapBytes = 0;
  size_t foldersBytes = 0;
  size_t folderFrnMapBytes = 0;
  size_t pathHashMapBytes = 0;
  size_t totalBytes() const noexcept {
    return entriesBytes + nameArenaBytes + frnMapBytes + foldersBytes +
           folderFrnMapBytes + pathHashMapBytes;
  }
};

class CompactFileIndex {
 public:
  static constexpr uint8_t kTypeFile = 0;
  static constexpr uint8_t kTypeFolder = 1;

  CompactFileIndex() {
    // Reserve pathId 0 as sentinel/root
    _folders.push_back(CompactFolderNode{});
  }

  void reserve(size_t expectedFiles, size_t expectedFolders,
               size_t expectedNameBytes) {
    _entries.reserve(expectedFiles);
    _nameArena.reserve(expectedNameBytes);
    _frnToIndex.reserve(expectedFiles);
    _folders.reserve(expectedFolders + 1);
    _folderFrnToPathId.reserve(expectedFolders);
    _pathHashToPathId.reserve(expectedFolders);
  }

  void shrinkToFit() {
    _entries.shrink_to_fit();
    _nameArena.shrink_to_fit();
    _folders.shrink_to_fit();
  }

  size_t fileCount() const noexcept { return _entries.size(); }
  size_t folderCount() const noexcept {
    return _folders.empty() ? 0 : (_folders.size() - 1);
  }

  static uint64_t MakeVolumeFrnKey(uint8_t driveIdx, uint64_t frn) noexcept {
    return (static_cast<uint64_t>(driveIdx) << 48) | (frn & 0x0000FFFFFFFFFFFFULL);
  }

  // Append UTF-16 name into the flat UTF-8 arena (ASCII fast path).
  void appendNameUtf8(std::wstring_view wname, uint32_t& outOffset,
                      uint16_t& outLen) {
    outOffset = static_cast<uint32_t>(_nameArena.size());
    bool allAscii = true;
    for (wchar_t ch : wname) {
      if (ch >= 0x80) {
        allAscii = false;
        break;
      }
    }
    if (allAscii) {
      const size_t n = wname.size();
      const size_t oldSize = _nameArena.size();
      _nameArena.resize(oldSize + n);
      char* dst = _nameArena.data() + oldSize;
      for (size_t i = 0; i < n; ++i) {
        dst[i] = static_cast<char>(wname[i]);
      }
      outLen = static_cast<uint16_t>(n);
      return;
    }

    int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, wname.data(), static_cast<int>(wname.size()), nullptr, 0,
        nullptr, nullptr);
    if (needed <= 0) {
      outLen = 0;
      return;
    }
    const size_t oldSize = _nameArena.size();
    _nameArena.resize(oldSize + static_cast<size_t>(needed));
    ::WideCharToMultiByte(CP_UTF8, 0, wname.data(),
                          static_cast<int>(wname.size()),
                          _nameArena.data() + oldSize, needed, nullptr,
                          nullptr);
    outLen = static_cast<uint16_t>(needed);
  }

  // Append an already-UTF-8 name directly (used by fast bulk simulation).
  void appendNameRawUtf8(std::string_view utf8, uint32_t& outOffset,
                         uint16_t& outLen) {
    outOffset = static_cast<uint32_t>(_nameArena.size());
    const size_t oldSize = _nameArena.size();
    _nameArena.resize(oldSize + utf8.size());
    std::memcpy(_nameArena.data() + oldSize, utf8.data(), utf8.size());
    outLen = static_cast<uint16_t>(utf8.size());
  }

  void decodeName(uint32_t offset, uint16_t len, std::wstring& out) const {
    out.clear();
    if (len == 0)
      return;
    const char* src = _nameArena.data() + offset;
    bool allAscii = true;
    for (uint16_t i = 0; i < len; ++i) {
      if (static_cast<unsigned char>(src[i]) >= 0x80) {
        allAscii = false;
        break;
      }
    }
    if (allAscii) {
      out.resize(len);
      for (uint16_t i = 0; i < len; ++i) {
        out[i] = static_cast<wchar_t>(static_cast<unsigned char>(src[i]));
      }
      return;
    }
    int needed = ::MultiByteToWideChar(CP_UTF8, 0, src, len, nullptr, 0);
    if (needed > 0) {
      out.resize(static_cast<size_t>(needed));
      ::MultiByteToWideChar(CP_UTF8, 0, src, len, out.data(), needed);
    }
  }

  // Add a folder node and return its pathId.
  uint32_t addFolder(uint8_t driveIdx, uint64_t frn, uint32_t parentPathId,
                     std::wstring_view name, uint64_t lastWriteTime = 0,
                     uint32_t attrs = FILE_ATTRIBUTE_DIRECTORY) {
    uint32_t nameOff = 0;
    uint16_t nameLen = 0;
    appendNameUtf8(name, nameOff, nameLen);
    return addFolderWithName(driveIdx, frn, parentPathId, nameOff, nameLen,
                             lastWriteTime, attrs);
  }

  uint32_t addFolderRawUtf8(uint8_t driveIdx, uint64_t frn,
                            uint32_t parentPathId, std::string_view utf8Name,
                            uint64_t lastWriteTime = 0,
                            uint32_t attrs = FILE_ATTRIBUTE_DIRECTORY) {
    uint32_t nameOff = 0;
    uint16_t nameLen = 0;
    appendNameRawUtf8(utf8Name, nameOff, nameLen);
    return addFolderWithName(driveIdx, frn, parentPathId, nameOff, nameLen,
                             lastWriteTime, attrs);
  }

  // Add a file entry (bulk load — call rebuildFolderSizes() after bulk load).
  uint32_t addFileBulk(uint8_t driveIdx, uint64_t frn, uint32_t parentPathId,
                       std::wstring_view name, uint64_t fileSize,
                       uint64_t lastWriteTime = 0,
                       uint32_t attrs = FILE_ATTRIBUTE_ARCHIVE) {
    uint32_t nameOff = 0;
    uint16_t nameLen = 0;
    appendNameUtf8(name, nameOff, nameLen);
    return pushFileEntry(driveIdx, frn, parentPathId, nameOff, nameLen,
                         fileSize, lastWriteTime, attrs);
  }

  uint32_t addFileBulkRawUtf8(uint8_t driveIdx, uint64_t frn,
                              uint32_t parentPathId, std::string_view utf8Name,
                              uint64_t fileSize, uint64_t lastWriteTime = 0,
                              uint32_t attrs = FILE_ATTRIBUTE_ARCHIVE) {
    uint32_t nameOff = 0;
    uint16_t nameLen = 0;
    appendNameRawUtf8(utf8Name, nameOff, nameLen);
    return pushFileEntry(driveIdx, frn, parentPathId, nameOff, nameLen,
                         fileSize, lastWriteTime, attrs);
  }

  // O(N) single-pass folder size roll-up + path-hash index build.
  void finalizeAfterBulkLoad() {
    // 1. Reset folder sizes
    for (auto& f : _folders) {
      f.size = 0;
      f.sizeOnDisk = 0;
    }
    for (auto& r : _rootSizes) {
      r = {0, 0};
    }

    // 2. Accumulate direct file sizes into their immediate parent folder
    for (const auto& e : _entries) {
      if (e.type == kTypeFolder)
        continue;
      uint64_t sz = e.fileSize;
      uint64_t szDisk = ComputeSizeOnDisk(sz);
      if (e.pathId > 0 && e.pathId < _folders.size()) {
        _folders[e.pathId].size += sz;
        _folders[e.pathId].sizeOnDisk += szDisk;
      } else if (e.driveIdx < 26) {
        _rootSizes[e.driveIdx].size += sz;
        _rootSizes[e.driveIdx].sizeOnDisk += szDisk;
      }
    }

    // 3. Roll up direct sizes along parentPathId chains (pure integer loop!)
    std::vector<uint64_t> directSize(_folders.size(), 0);
    std::vector<uint64_t> directDisk(_folders.size(), 0);
    for (size_t i = 1; i < _folders.size(); ++i) {
      directSize[i] = _folders[i].size;
      directDisk[i] = _folders[i].sizeOnDisk;
    }
    for (size_t i = 1; i < _folders.size(); ++i) {
      uint64_t ds = directSize[i];
      uint64_t dd = directDisk[i];
      if (ds == 0 && dd == 0)
        continue;
      uint32_t cur = _folders[i].parentPathId;
      while (cur != 0 && cur < _folders.size()) {
        _folders[cur].size += ds;
        _folders[cur].sizeOnDisk += dd;
        cur = _folders[cur].parentPathId;
      }
      if (_folders[i].driveIdx < 26) {
        _rootSizes[_folders[i].driveIdx].size += ds;
        _rootSizes[_folders[i].driveIdx].sizeOnDisk += dd;
      }
    }

    // 4. Build path-hash -> pathId lookup table for O(1) getFolderSize(path)
    _pathHashToPathId.clear();
    _pathHashToPathId.reserve(_folders.size());
    std::wstring pathBuf;
    pathBuf.reserve(260);
    for (uint32_t pid = 1; pid < static_cast<uint32_t>(_folders.size());
         ++pid) {
      if (!_folders[pid].alive)
        continue;
      reconstructFolderPath(pid, pathBuf);
      _pathHashToPathId.insertOrAssign(HashPathLower(pathBuf), pid);
    }
  }

  // Reconstruct full folder path by walking parentPathId (only on demand).
  void reconstructFolderPath(uint32_t pathId, std::wstring& out) const {
    out.clear();
    if (pathId == 0 || pathId >= _folders.size())
      return;

    uint32_t chain[64];
    size_t depth = 0;
    uint32_t cur = pathId;
    while (cur != 0 && cur < _folders.size() && depth < 64) {
      chain[depth++] = cur;
      cur = _folders[cur].parentPathId;
    }

    out.push_back(static_cast<wchar_t>(L'A' + _folders[pathId].driveIdx));
    out.push_back(L':');

    std::wstring seg;
    for (size_t i = depth; i > 0; --i) {
      const auto& node = _folders[chain[i - 1]];
      out.push_back(L'\\');
      decodeName(node.nameOffset, node.nameLen, seg);
      out.append(seg);
    }
  }

  std::wstring getFullPath(uint32_t entryIdx) const {
    const auto& e = _entries[entryIdx];
    std::wstring full;
    if (e.pathId != 0) {
      reconstructFolderPath(e.pathId, full);
    } else {
      full.push_back(static_cast<wchar_t>(L'A' + e.driveIdx));
      full.append(L":");
    }
    full.push_back(L'\\');
    std::wstring name;
    decodeName(e.nameOffset, e.nameLen, name);
    full.append(name);
    return full;
  }

  // O(1) folder size lookup by full path!
  bool getFolderSize(std::wstring_view fullFolderPath, uint64_t& outSize,
                     uint64_t& outSizeOnDisk) const {
    while (fullFolderPath.size() > 3 && fullFolderPath.back() == L'\\') {
      fullFolderPath.remove_suffix(1);
    }
    if (fullFolderPath.size() == 3 && fullFolderPath[1] == L':' &&
        fullFolderPath[2] == L'\\') {
      wchar_t up = static_cast<wchar_t>(::towupper(fullFolderPath[0]));
      if (up >= L'A' && up <= L'Z') {
        outSize = _rootSizes[up - L'A'].size;
        outSizeOnDisk = _rootSizes[up - L'A'].sizeOnDisk;
        return true;
      }
      return false;
    }

    const uint64_t h = HashPathLower(fullFolderPath);
    std::wstring candidate;
    bool found = false;
    _pathHashToPathId.findMatching(h, [&](uint32_t pid) -> bool {
      if (pid == 0 || pid >= _folders.size() || !_folders[pid].alive)
        return false;
      reconstructFolderPath(pid, candidate);
      if (candidate.size() == fullFolderPath.size() &&
          ::CompareStringOrdinal(candidate.c_str(),
                                 static_cast<int>(candidate.size()),
                                 fullFolderPath.data(),
                                 static_cast<int>(fullFolderPath.size()),
                                 TRUE) == CSTR_EQUAL) {
        outSize = _folders[pid].size;
        outSizeOnDisk = _folders[pid].sizeOnDisk;
        found = true;
        return true;
      }
      return false;
    });
    return found;
  }

  // O(depth) live incremental size update (pure integer parentPathId walk!).
  bool updateFileSizeByFrn(uint8_t driveIdx, uint64_t frn, uint64_t newSize) {
    uint32_t idx = 0;
    if (!_frnToIndex.find(MakeVolumeFrnKey(driveIdx, frn), idx))
      return false;
    auto& e = _entries[idx];
    if (e.type == kTypeFolder || e.fileSize == newSize)
      return false;

    int64_t deltaSize =
        static_cast<int64_t>(newSize) - static_cast<int64_t>(e.fileSize);
    int64_t deltaDisk =
        static_cast<int64_t>(ComputeSizeOnDisk(newSize)) -
        static_cast<int64_t>(ComputeSizeOnDisk(e.fileSize));
    e.fileSize = newSize;

    applyFolderDelta(e.driveIdx, e.pathId, deltaSize, deltaDisk);
    return true;
  }

  // O(N) contiguous search across the compact entry array + UTF-8 name arena.
  size_t matchQuery(std::wstring_view queryStr,
                    std::vector<uint32_t>& outIndices) const {
    outIndices.clear();
    SearchQuery q(queryStr);
    if (q.empty())
      return 0;

    std::wstring nameBuf;
    nameBuf.reserve(260);
    const size_t n = _entries.size();
    for (size_t i = 0; i < n; ++i) {
      const auto& e = _entries[i];
      decodeName(e.nameOffset, e.nameLen, nameBuf);
      if (q.matches(nameBuf)) {
        outIndices.push_back(static_cast<uint32_t>(i));
      }
    }
    return outIndices.size();
  }

  MemoryStats getMemoryStats() const noexcept {
    MemoryStats s;
    s.entriesBytes = _entries.capacity() * sizeof(CompactFileEntry);
    s.nameArenaBytes = _nameArena.capacity() * sizeof(char);
    s.frnMapBytes = _frnToIndex.memoryBytes();
    s.foldersBytes = _folders.capacity() * sizeof(CompactFolderNode);
    s.folderFrnMapBytes = _folderFrnToPathId.memoryBytes();
    s.pathHashMapBytes = _pathHashToPathId.memoryBytes();
    return s;
  }

 private:
  struct RootSize {
    uint64_t size = 0;
    uint64_t sizeOnDisk = 0;
  };

  uint32_t addFolderWithName(uint8_t driveIdx, uint64_t frn,
                             uint32_t parentPathId, uint32_t nameOff,
                             uint16_t nameLen, uint64_t lastWriteTime,
                             uint32_t attrs) {
    uint32_t pathId = static_cast<uint32_t>(_folders.size());
    CompactFolderNode node;
    node.parentPathId = parentPathId;
    node.nameOffset = nameOff;
    node.nameLen = nameLen;
    node.driveIdx = driveIdx;
    node.alive = 1;
    _folders.push_back(node);

    uint64_t key = MakeVolumeFrnKey(driveIdx, frn);
    _folderFrnToPathId.insertOrAssign(key, pathId);

    CompactFileEntry e;
    e.fileId = frn;
    e.fileSize = 0;
    e.lastWriteTime = lastWriteTime;
    e.nameOffset = nameOff;
    e.pathId = parentPathId;
    e.attributes = attrs;
    e.nameLen = nameLen;
    e.driveIdx = driveIdx;
    e.type = kTypeFolder;

    uint32_t idx = static_cast<uint32_t>(_entries.size());
    _entries.push_back(e);
    _frnToIndex.insertOrAssign(key, idx);
    return pathId;
  }

  uint32_t pushFileEntry(uint8_t driveIdx, uint64_t frn, uint32_t parentPathId,
                         uint32_t nameOff, uint16_t nameLen, uint64_t fileSize,
                         uint64_t lastWriteTime, uint32_t attrs) {
    CompactFileEntry e;
    e.fileId = frn;
    e.fileSize = fileSize;
    e.lastWriteTime = lastWriteTime;
    e.nameOffset = nameOff;
    e.pathId = parentPathId;
    e.attributes = attrs;
    e.nameLen = nameLen;
    e.driveIdx = driveIdx;
    e.type = kTypeFile;

    uint32_t idx = static_cast<uint32_t>(_entries.size());
    _entries.push_back(e);
    _frnToIndex.insertOrAssign(MakeVolumeFrnKey(driveIdx, frn), idx);
    return idx;
  }

  void applyFolderDelta(uint8_t driveIdx, uint32_t pathId, int64_t deltaSize,
                        int64_t deltaDisk) noexcept {
    uint32_t cur = pathId;
    while (cur != 0 && cur < _folders.size()) {
      ApplySignedDelta(_folders[cur].size, deltaSize);
      ApplySignedDelta(_folders[cur].sizeOnDisk, deltaDisk);
      cur = _folders[cur].parentPathId;
    }
    if (driveIdx < 26) {
      ApplySignedDelta(_rootSizes[driveIdx].size, deltaSize);
      ApplySignedDelta(_rootSizes[driveIdx].sizeOnDisk, deltaDisk);
    }
  }

  std::vector<CompactFileEntry> _entries;
  std::vector<char> _nameArena;
  FlatU64U32Map _frnToIndex;
  std::vector<CompactFolderNode> _folders;
  FlatU64U32Map _folderFrnToPathId;
  FlatU64U32Map _pathHashToPathId;
  RootSize _rootSizes[26] = {};
};

}  // namespace compact_index
