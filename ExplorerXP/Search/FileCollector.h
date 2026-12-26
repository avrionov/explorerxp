#pragma once

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <shared_mutex>
#include <string>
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

enum class FileType { NormalFile, Folder, SymbolicLink };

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

struct FolderNode {
  std::wstring name;
  DWORDLONG parentFileId;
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
  // If activeQuery / activeCategory are provided, sets outAffectsQuery to true
  // only when at least one changed item matches the active filter.
  // If pOutFsChanges is non-null, appends filesystem change notifications for
  // CDirSize / CExplorerXPView.
  size_t poll_usn_changes(const std::wstring& activeQuery,
                          SearchCategory activeCategory,
                          bool& outAffectsQuery,
                          std::vector<FsChangeEvent>* pOutFsChanges = nullptr);

  void buildPathPool(
      wchar_t driveLetter,
      const std::unordered_map<DWORDLONG, FolderNode>& folderMap,
      size_t startFileIdx);
  std::wstring ResolveFolderPath(
      DWORDLONG folderFrn,
      const std::unordered_map<DWORDLONG, FolderNode>& folderMap,
      std::unordered_map<DWORDLONG, std::wstring>& resolvedCache) const;

  std::wstring getPath(const MftFileInfo& file) const;
  std::wstring getFullPath(const MftFileInfo& file) const;
  bool EnumerateMftDataRuns(wchar_t driveLetter);

 private:
  static uint64_t MakeVolumeFrnKey(wchar_t driveLetter, DWORDLONG frn);
  static std::wstring NormalizePathKey(const std::wstring& path);
  static bool SplitFullPath(const std::wstring& fullPath, wchar_t& driveLetter,
                            std::wstring& relDir, std::wstring& name);
  std::wstring getPathUnlocked(const MftFileInfo& file) const;
  std::wstring getFullPathUnlocked(const MftFileInfo& file) const;
  DWORD EnsureFolderPathIdUnlocked(wchar_t driveLetter, DWORDLONG folderFrn,
                                   DWORDLONG parentFrn,
                                   const std::wstring& folderName);
  DWORD EnsurePathIdUnlocked(wchar_t driveLetter, const std::wstring& relPath);
  void ScanSubtreeFastUnlocked(wchar_t driveLetter, const std::wstring& dirPath);
  void UpdateSubfolderPathsUnlocked(wchar_t driveLetter,
                                    const std::wstring& oldRelPath,
                                    const std::wstring& newRelPath);
  void RemoveSubtreeUnlocked(wchar_t driveLetter,
                             const std::wstring& folderRelPath);
  void RemoveAtIndexUnlocked(size_t idx);
  void RemoveByKeyUnlocked(uint64_t key);
  void RebuildFolderSizesUnlocked();
  void AdjustAncestorFolderSizesUnlocked(const std::wstring& fullPath,
                                         LONGLONG deltaSize,
                                         LONGLONG deltaSizeOnDisk,
                                         bool includeSelf = false);
  void RemoveFolderSizeSubtreeUnlocked(const std::wstring& fullFolderPath);
  void RenameFolderSizeSubtreeUnlocked(const std::wstring& oldFullFolderPath,
                                       const std::wstring& newFullFolderPath,
                                       bool parentChanged);

  mutable std::shared_mutex m_mutex;
  struct MatchPool;
  mutable std::unique_ptr<MatchPool> m_matchPool;
  TMftFileInfofoVector _fileList;
  std::vector<std::wstring> _paths;
  std::unordered_map<uint64_t, size_t> _frnToIndex;
  std::unordered_map<uint64_t, DWORD> _folderFrnToPathId;
  std::unordered_map<std::wstring, size_t> _pathToIndex;
  std::unordered_map<std::wstring, DWORD> _pathToPathId;
  std::unordered_map<std::wstring, FolderSizeInfo> _folderSizes;
  std::unordered_set<wchar_t> _indexedDriveSet;
  std::vector<VolumeJournalState> _journals;

  void ProcessMftRun(HANDLE hVolume, ULONGLONG startLcn, ULONGLONG clusterCount,
                     DWORD bytesPerCluster, DWORD bytesPerRecord,
                     wchar_t driveLetter, ULONGLONG& currentRecordIndex,
                     std::unordered_map<DWORDLONG, FolderNode>& folderMap,
                     std::unordered_map<DWORDLONG, ExtRecordMeta>& extMetaMap);

  size_t count;
  int m_indexedDrives;
  int m_failedDrives;
};
