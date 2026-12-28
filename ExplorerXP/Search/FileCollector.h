#pragma once

#include <atomic>
#include <cstdint>
#include <intrin.h>
#include <limits>
#include <list>
#include <memory>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "fast_array.h"

struct FileDataEx {
  DWORD dwFileAttributes;
  FILETIME ftLastWriteTime;
  DWORD nFileSizeHigh;
  DWORD nFileSizeLow;
  DWORD dwReserved0;
  CString cFileName;
};

#pragma pack(push, 1)

// Standard 1024-byte MFT Record Header
struct FILE_RECORD_HEADER {
  DWORD Type;                // Magic number: "FILE" (0x454C4946)
  WORD UsaOffset;            // Offset to Update Sequence Array
  WORD UsaCount;             // Size in words of Update Sequence Array
  ULONGLONG Lsn;             // Logfile Sequence Number
  WORD SequenceNumber;       // Sequence number
  WORD HardLinkCount;        // Hard link count
  WORD AttributeOffset;      // Offset to the first attribute
  WORD Flags;                // 0x01 = InUse, 0x02 = Directory
  DWORD BytesReal;           // Real size of FILE record
  DWORD BytesAllocated;      // Allocated size of FILE record
  ULONGLONG BaseFileRecord;  // Base FILE record segment
  WORD NextAttributeId;      // Next attribute ID
  WORD Padding;              // Align to 4 bytes
  DWORD RecordNumber;        // MFT Record Number (Lower 32 bits)
};

// Common Attribute Header
struct ATTRIBUTE_HEADER {
  DWORD AttributeType;  // e.g., 0x30 = $FILE_NAME, 0x80 = $DATA
  DWORD Length;         // Length of entire attribute record
  BYTE NonResident;     // 0 = Resident, 1 = Non-resident
  BYTE NameLength;      // Length of attribute name (if named stream)
  WORD NameOffset;      // Offset to attribute name
  WORD Flags;           // Compressed, Encrypted, Sparse
  WORD AttributeId;
};

// Resident Attribute Header
struct RESIDENT_ATTRIBUTE {
  ATTRIBUTE_HEADER Header;
  DWORD ValueLength;  // Length of attribute value
  WORD ValueOffset;   // Offset to attribute value
  BYTE ResidentFlags;
  BYTE Reserved;
};

// Non-Resident Attribute Header (Contains File Sizes)
struct NON_RESIDENT_ATTRIBUTE {
  ATTRIBUTE_HEADER Header;
  ULONGLONG StartingVcn;
  ULONGLONG EndingVcn;
  WORD RunArrayOffset;
  WORD CompressionUnit;
  BYTE Padding[4];
  ULONGLONG AllocatedSize;
  ULONGLONG RealSize;  // Actual file size in bytes
  ULONGLONG StreamDataSize;
};

// $STANDARD_INFORMATION Attribute Payload (0x10)
struct STANDARD_INFORMATION_ATTRIBUTE {
  ULONGLONG CreationTime;         // File creation time
  ULONGLONG LastModificationTime; // Last data modification time
  ULONGLONG LastMftChangeTime;    // Last MFT record change time
  ULONGLONG LastAccessTime;       // Last access time
  DWORD     FileAttributes;       // DOS file attributes
  DWORD     MaxVersions;          // Maximum number of file versions
  DWORD     Version;              // File version number
  DWORD     ClassId;              // Class ID
  // Extended fields (NTFS 3.1+, only present when attribute size >= 72)
  DWORD     OwnerId;
  DWORD     SecurityId;
  ULONGLONG QuotaCharged;
  ULONGLONG UpdateSequenceNumber;
};

// $FILE_NAME Attribute Payload (0x30)
struct FILE_NAME_ATTRIBUTE {
  DWORDLONG ParentDirectory;  // FRN of parent directory
  ULONGLONG CreationTime;
  ULONGLONG LastModificationTime;
  ULONGLONG LastMftChangeTime;
  ULONGLONG LastAccessTime;
  ULONGLONG AllocatedSize;
  ULONGLONG RealSize;
  DWORD Flags;
  DWORD ReparsePoint;
  BYTE FileNameLength;  // Length of string in characters
  BYTE FileNameType;    // 0x01 = POSIX, 0x02 = Win32, 0x03 = DOS
  wchar_t FileName[1];  // Start of wide character buffer
};

#pragma pack(pop)

enum class FileType : uint8_t { NormalFile = 0, Folder = 1, SymbolicLink = 2 };

enum class SearchCategory {
  Everything = 0,
  Video,
  Audio,
  Folders,
  Documents,
  Compressed,
  Executable,
  Pictures
};

// Materialized result entry returned by match_string() for UI display.
struct MftFileInfo {
  std::wstring name;
  DWORDLONG fileId;
  DWORDLONG parentFileId;
  ULONGLONG fileSize;
  DWORD attributes;
  FileType type;
  wchar_t driveLetter;
  FILETIME lastWriteTime;
  DWORD pathId;
};

typedef std::vector<MftFileInfo> TMftFileInfofoVector;

// Temporary folder record used only during MFT scan (zero heap strings).
struct FolderNode {
  uint32_t nameOffset = 0;
  uint16_t nameLen = 0;
  DWORDLONG parentFileId = 0;
};

struct ExtRecordMeta {
  ULONGLONG fileSize = 0;
  FILETIME lastWriteTime = {};
  bool hasSize = false;
  bool hasTime = false;
};

struct VolumeJournalState {
  wchar_t driveLetter;
  DWORDLONG journalId;
  USN nextUsn;
};

struct FsChangeEvent {
  enum class Type { Added, Removed, Modified, Renamed };
  Type type = Type::Modified;
  std::wstring path;
  std::wstring newPath;
};

struct FolderSizeInfo {
  ULONGLONG size = 0;
  ULONGLONG sizeOnDisk = 0;
};

// Compact 40-byte internal file entry (zero per-file heap allocations).
struct CompactFileEntry {
  uint64_t fileId = 0;
  uint64_t fileSize = 0;
  uint64_t lastWriteTime = 0;
  uint32_t nameOffset = 0;
  uint32_t pathId = 0;
  uint32_t attributes = 0;
  uint16_t nameLen = 0;
  uint8_t driveIdx = 0;  // 0..25 ('A'..'Z')
  uint8_t type = 0;      // FileType
};
static_assert(sizeof(CompactFileEntry) == 40,
              "CompactFileEntry must be 40 bytes");

// Compact 28-byte folder tree node + live precalculated folder size.
#pragma pack(push, 4)
struct CompactFolderNode {
  uint32_t parentPathId = 0;  // 0 = drive root
  uint32_t nameOffset = 0;    // offset into _nameArena
  uint16_t nameLen = 0;
  uint8_t driveIdx = 0;
  uint8_t alive = 1;
  uint64_t size = 0;
  uint64_t sizeOnDisk = 0;
};
#pragma pack(pop)
static_assert(sizeof(CompactFolderNode) == 28,
              "CompactFolderNode must be 28 bytes");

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

  static inline uint64_t MixHash64(uint64_t x) noexcept {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
  }

  static inline size_t FastRange(uint64_t hash, size_t range) noexcept {
#if defined(_M_X64)
    unsigned __int64 hi = 0;
    (void)_umul128(hash, static_cast<unsigned __int64>(range), &hi);
    return static_cast<size_t>(hi);
#else
    return static_cast<size_t>(hash % range);
#endif
  }

  void reserve(size_t expectedItems) {
    if (expectedItems == 0)
      return;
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

  void insertOrAssign(uint64_t key, uint32_t value) {
    ensureCapacity();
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

  // Allows duplicate keys (used for path-hash -> pathId lookup with collision
  // verification). Skips exact (key, value) duplicates.
  void insertMulti(uint64_t key, uint32_t value) {
    ensureCapacity();
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    size_t firstTombstone = cap;
    for (;;) {
      Slot& s = _slots[idx];
      if (s.key == key && s.value == value) {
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

  bool eraseMatching(uint64_t key, uint32_t value) noexcept {
    if (_slots.empty())
      return false;
    const size_t cap = _slots.size();
    size_t idx = FastRange(MixHash64(key), cap);
    for (;;) {
      Slot& s = _slots[idx];
      if (s.key == key && s.value == value) {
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

  template <typename Pred>
  void eraseIf(Pred&& pred) {
    for (auto& s : _slots) {
      if (s.key != kEmpty && s.key != kTombstone && pred(s.key, s.value)) {
        s.key = kTombstone;
        s.value = 0;
        --_size;
        ++_tombstones;
      }
    }
  }

 private:
  void ensureCapacity() {
    if ((_size + _tombstones + 1) * 10 >= _slots.size() * 7) {
      size_t newCap = _slots.empty() ? 64 : (_slots.size() * 3 / 2 + 16);
      if (_size * 2 < _slots.size() && _tombstones > _size / 4) {
        newCap = _slots.size();
      }
      rehash(newCap);
    }
  }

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

class CFileCollector {
 public:
  CFileCollector();
  ~CFileCollector();

  CFileCollector(const CFileCollector&) = delete;
  CFileCollector& operator=(const CFileCollector&) = delete;

  void scan_fast(const TCHAR* path, CWnd* pWnd);
  bool match_string(
      const TCHAR* string, TMftFileInfofoVector& result,
      SearchCategory category = SearchCategory::Everything,
      const std::atomic<uint64_t>* pCancelGen = nullptr,
      uint64_t expectedGen = 0) const;
  bool sort_matches(
      TMftFileInfofoVector& matches, int sortCol, bool sortAsc,
      const std::atomic<uint64_t>* pCancelGen = nullptr,
      uint64_t expectedGen = 0) const;
  size_t getCount() const;
  int getIndexedDriveCount() const { return m_indexedDrives; }
  int getFailedDriveCount() const { return m_failedDrives; }
  void scan_all();
  void scan_all_journals();
  bool scan_drive_fast(wchar_t driveLetter);
  void remove_drive(wchar_t driveLetter);
  bool isUsnMonitored(wchar_t driveLetter) const;
  bool isDriveIndexed(wchar_t driveLetter) const;
  bool getFolderSize(const std::wstring& fullFolderPath, ULONGLONG& outSize,
                     ULONGLONG& outSizeOnDisk) const;
  void clear();

  // Path-based incremental updates for non-USN drives (FAT32/exFAT/non-elevated)
  bool apply_path_added(const std::wstring& fullPath);
  bool apply_path_removed(const std::wstring& fullPath);
  bool apply_path_modified(const std::wstring& fullPath);
  bool apply_path_renamed(const std::wstring& oldFullPath,
                          const std::wstring& newFullPath);

  // Polls all indexed NTFS volumes for USN journal changes and applies them
  // incrementally. Returns the number of applied index changes.
  size_t poll_usn_changes(const std::wstring& activeQuery,
                          SearchCategory activeCategory,
                          bool& outAffectsQuery,
                          std::vector<FsChangeEvent>* pOutFsChanges = nullptr);

  std::wstring getPath(const MftFileInfo& file) const;
  std::wstring getFullPath(const MftFileInfo& file) const;
  bool EnumerateMftDataRuns(wchar_t driveLetter, bool deferFrnIndex = false);

 private:
  static uint8_t DriveLetterToIdx(wchar_t driveLetter) noexcept;
  static wchar_t DriveIdxToLetter(uint8_t driveIdx) noexcept;
  static uint64_t MakeVolumeFrnKey(wchar_t driveLetter, DWORDLONG frn) noexcept;
  static uint64_t MakeVolumeFrnKey(uint8_t driveIdx, DWORDLONG frn) noexcept;
  static std::wstring NormalizePathKey(const std::wstring& path);
  static uint64_t HashPathLower(std::wstring_view path) noexcept;
  static bool SplitFullPath(const std::wstring& fullPath, wchar_t& driveLetter,
                            std::wstring& relDir, std::wstring& name);

  void AppendNameUtf8Unlocked(std::wstring_view wname, uint32_t& outOffset,
                              uint16_t& outLen);
  void DecodeNameUnlocked(uint32_t offset, uint16_t len,
                          std::wstring& out) const;
  std::string_view GetNameUtf8ViewUnlocked(uint32_t offset,
                                           uint16_t len) const noexcept;
  MftFileInfo MaterializeEntryUnlocked(const CompactFileEntry& e) const;

  void ReconstructFolderPathUnlocked(uint32_t pathId, std::wstring& out) const;
  std::wstring GetPathUnlocked(uint8_t driveIdx, uint32_t pathId) const;
  std::wstring GetFullPathUnlocked(const CompactFileEntry& e) const;
  uint32_t FindFolderPathIdUnlocked(std::wstring_view fullFolderPath) const;

  void BuildPathPoolUnlocked(
      wchar_t driveLetter,
      const std::unordered_map<DWORDLONG, FolderNode>& folderMap,
      const std::vector<DWORDLONG>& parentFrns, size_t startFileIdx,
      bool deferFrnIndex);
  uint32_t EnsureFolderNodeForUsnUnlocked(uint8_t driveIdx, DWORDLONG folderFrn,
                                          uint32_t parentPathId,
                                          uint32_t nameOffset,
                                          uint16_t nameLen);
  uint32_t EnsurePathIdUnlocked(uint8_t driveIdx, const std::wstring& relPath);
  void ScanSubtreeFastUnlocked(uint8_t driveIdx, const std::wstring& dirPath);

  bool IsFolderDescendantUnlocked(uint32_t candidatePid,
                                  uint32_t ancestorPid) const noexcept;
  void CollectFolderSubtreeUnlocked(uint32_t rootPid,
                                    std::vector<uint32_t>& outPids) const;
  void RemoveAtIndexUnlocked(size_t idx);
  void RemoveByKeyUnlocked(uint64_t key);
  void RemoveFolderSubtreeByPathIdUnlocked(uint32_t rootPid);
  void RenameOrMoveFolderByPathIdUnlocked(uint32_t folderPid,
                                          uint8_t newDriveIdx,
                                          uint32_t newParentPathId,
                                          uint32_t newNameOffset,
                                          uint16_t newNameLen);

  void RebuildFolderSizesUnlocked();
  void ApplyFolderDeltaUnlocked(uint8_t driveIdx, uint32_t pathId,
                                int64_t deltaSize,
                                int64_t deltaSizeOnDisk) noexcept;

  mutable std::shared_mutex m_mutex;
  struct MatchPool;
  mutable std::unique_ptr<MatchPool> m_matchPool;

  // Compact contiguous storage (~84 bytes/entry total)
  std::vector<CompactFileEntry> _entries;
  std::vector<char> _nameArena;
  FlatU64U32Map _frnToIndex;
  std::vector<CompactFolderNode> _folders;
  FlatU64U32Map _folderFrnToPathId;
  FlatU64U32Map _pathHashToPathId;
  FolderSizeInfo _rootSizes[26] = {};

  // Only populated for non-USN drives (0 bytes on elevated NTFS drives)
  std::unordered_map<std::wstring, uint32_t> _pathToIndex;
  std::unordered_set<wchar_t> _indexedDriveSet;
  std::vector<VolumeJournalState> _journals;

  void ProcessMftRun(HANDLE hVolume, ULONGLONG startLcn, ULONGLONG clusterCount,
                     DWORD bytesPerCluster, DWORD bytesPerRecord,
                     wchar_t driveLetter, ULONGLONG& currentRecordIndex,
                     std::unordered_map<DWORDLONG, FolderNode>& folderMap,
                     std::unordered_map<DWORDLONG, ExtRecordMeta>& extMetaMap,
                     std::vector<DWORDLONG>& parentFrns);

  size_t count;
  int m_indexedDrives;
  int m_failedDrives;
};
