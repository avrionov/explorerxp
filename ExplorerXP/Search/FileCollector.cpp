#include "stdafx.h"
#include "FileCollector.h"
#include "SearchQuery.h"
#include "globals.h"
#include "InOut.h"
#include "tchar.h"
#include <Shlwapi.h>

#include <algorithm>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>
#include <windows.h>
#include <winioctl.h>

namespace {

// --- Sector Fixup Helper ---
void ApplyUsafixup(BYTE *pRecordBytes, DWORD bytesPerRecord) {
  FILE_RECORD_HEADER *pHeader =
      reinterpret_cast<FILE_RECORD_HEADER *>(pRecordBytes);

  WORD usaOffset = pHeader->UsaOffset;
  WORD usaCount = pHeader->UsaCount;

  if (usaOffset + (usaCount * sizeof(WORD)) > bytesPerRecord)
    return;

  WORD *pUsa = reinterpret_cast<WORD *>(pRecordBytes + usaOffset);
  WORD updateSequenceNumber = pUsa[0];

  for (WORD i = 1; i < usaCount; ++i) {
    DWORD sectorEndOffset = (i * 512) - 2;
    if (sectorEndOffset + 2 <= bytesPerRecord) {
      WORD *pSectorEnd =
          reinterpret_cast<WORD *>(pRecordBytes + sectorEndOffset);
      if (*pSectorEnd == updateSequenceNumber) {
        *pSectorEnd = pUsa[i];
      }
    }
  }
}

// --- Relative Run Offset Decoder ---
LONGLONG DecodeRunOffset(const BYTE *pBuffer, BYTE length) {
  LONGLONG offset = 0;
  for (BYTE i = 0; i < length; ++i) {
    offset |= (static_cast<LONGLONG>(pBuffer[i]) << (i * 8));
  }
  if (length > 0 && (pBuffer[length - 1] & 0x80)) {
    for (BYTE i = length; i < sizeof(LONGLONG); ++i) {
      offset |= (0xFFULL << (i * 8));
    }
  }
  return offset;
}

inline DWORDLONG GetMftRecordIndex(DWORDLONG frn) {
  return frn & 0x0000FFFFFFFFFFFFULL;
}

bool ExtensionInList(std::wstring_view ext,
                     std::initializer_list<std::wstring_view> list) noexcept {
  for (std::wstring_view candidate : list) {
    if (ext.length() == candidate.length() &&
        ::CompareStringOrdinal(ext.data(), static_cast<int>(ext.length()),
                               candidate.data(),
                               static_cast<int>(candidate.length()),
                               TRUE) == CSTR_EQUAL) {
      return true;
    }
  }
  return false;
}

bool MatchesCategory(const MftFileInfo &info,
                     SearchCategory category) noexcept {
  if (category == SearchCategory::Everything)
    return true;

  if (category == SearchCategory::Folders)
    return info.type == FileType::Folder;

  if (info.type == FileType::Folder)
    return false;

  const size_t dotPos = info.name.rfind(L'.');
  if (dotPos == std::wstring::npos || dotPos + 1 >= info.name.length())
    return false;

  const std::wstring_view ext(info.name.data() + dotPos + 1,
                              info.name.length() - dotPos - 1);

  switch (category) {
    case SearchCategory::Video:
      return ExtensionInList(
          ext, {L"mp4",  L"mkv",  L"avi",  L"mov",  L"wmv",  L"flv",
                L"webm", L"m4v",  L"mpg",  L"mpeg", L"ts",   L"vob",
                L"3gp"});
    case SearchCategory::Audio:
      return ExtensionInList(
          ext, {L"mp3", L"wav",  L"flac", L"aac", L"ogg", L"wma",
                L"m4a", L"opus", L"aiff", L"mid", L"midi"});
    case SearchCategory::Documents:
      return ExtensionInList(
          ext, {L"doc",  L"docx", L"pdf",  L"txt",  L"rtf",  L"odt",
                L"xls",  L"xlsx", L"ods",  L"csv",  L"ppt",  L"pptx",
                L"odp",  L"md",   L"epub", L"xps",  L"one",  L"pages",
                L"numbers", L"key"});
    case SearchCategory::Compressed:
      return ExtensionInList(
          ext, {L"zip", L"rar", L"7z",   L"tar", L"gz",  L"bz2",
                L"xz",  L"tgz", L"cab",  L"iso", L"lz",  L"lzma",
                L"zst", L"jar", L"war",  L"apk"});
    case SearchCategory::Executable:
      return ExtensionInList(
          ext, {L"exe", L"msi", L"bat", L"cmd",  L"com",  L"ps1",
                L"vbs", L"wsf", L"scr", L"dll",  L"sys",  L"cpl",
                L"msc", L"lnk", L"appx", L"msix"});
    case SearchCategory::Pictures:
      return ExtensionInList(
          ext, {L"jpg",  L"jpeg", L"png",  L"gif",  L"bmp",  L"webp",
                L"tif",  L"tiff", L"ico",  L"svg",  L"heic", L"heif",
                L"avif", L"psd",  L"raw",  L"cr2",  L"nef",  L"arw",
                L"dng",  L"tga",  L"jfif"});
    default:
      return true;
  }
}

} // namespace

void CFileCollector::ProcessMftRun(
    HANDLE hVolume, ULONGLONG startLcn, ULONGLONG clusterCount,
    DWORD bytesPerCluster, DWORD bytesPerRecord, wchar_t driveLetter,
    ULONGLONG &currentRecordIndex,
    std::unordered_map<DWORDLONG, FolderNode> &folderMap,
    std::unordered_map<DWORDLONG, ExtRecordMeta> &extMetaMap) {
  const DWORD recordsPerChunk = 64;
  const DWORD chunkSize = bytesPerRecord * recordsPerChunk;
  std::vector<BYTE> buffer(chunkSize);

  LARGE_INTEGER runByteOffset;
  runByteOffset.QuadPart = startLcn * bytesPerCluster;
  ULONGLONG bytesRemainingInRun = clusterCount * bytesPerCluster;

  if (!::SetFilePointerEx(hVolume, runByteOffset, NULL, FILE_BEGIN))
    return;

  while (bytesRemainingInRun > 0) {
    DWORD bytesToRead = static_cast<DWORD>(
        (std::min)(static_cast<ULONGLONG>(chunkSize), bytesRemainingInRun));
    DWORD bytesRead = 0;

    if (!::ReadFile(hVolume, buffer.data(), bytesToRead, &bytesRead, NULL) ||
        bytesRead == 0)
      break;

    const DWORD recordsRead = bytesRead / bytesPerRecord;

    for (DWORD i = 0; i < recordsRead; ++i) {
      BYTE *pRecordBytes = &buffer[i * bytesPerRecord];
      FILE_RECORD_HEADER *pHeader =
          reinterpret_cast<FILE_RECORD_HEADER *>(pRecordBytes);

      if (pHeader->Type == 0x454C4946 && (pHeader->Flags & 0x01)) {
        ApplyUsafixup(pRecordBytes, bytesPerRecord);

        MftFileInfo info;
        info.driveLetter = driveLetter;
        info.fileId = currentRecordIndex |
                      (static_cast<DWORDLONG>(pHeader->SequenceNumber) << 48);
        info.parentFileId = 0;
        info.fileSize = 0;
        info.attributes = 0;
        info.type = FileType::NormalFile;
        info.lastWriteTime = {};
        info.pathId = 0;

        bool hasFileName = false;
        bool hasStdInfoTime = false;
        bool foundDataAttribute = false;
        bool hasAttributeList = false;
        ULONGLONG fnFileSize = 0;
        ULONGLONG fnLastWriteTime = 0;

        DWORD dwAttrOffset = pHeader->AttributeOffset;

        while (dwAttrOffset + sizeof(ATTRIBUTE_HEADER) <= bytesPerRecord) {
          ATTRIBUTE_HEADER *pAttrHeader =
              reinterpret_cast<ATTRIBUTE_HEADER *>(&pRecordBytes[dwAttrOffset]);
          if (pAttrHeader->AttributeType == 0xFFFFFFFF ||
              pAttrHeader->Length == 0)
            break;

          if (pAttrHeader->AttributeType == 0x10 && !pAttrHeader->NonResident) {
            RESIDENT_ATTRIBUTE *pResAttr =
                reinterpret_cast<RESIDENT_ATTRIBUTE *>(pAttrHeader);
            if (pResAttr->ValueLength >= 48) {
              const BYTE *pSiData =
                  pRecordBytes + dwAttrOffset + pResAttr->ValueOffset;
              STANDARD_INFORMATION_ATTRIBUTE *pSi =
                  reinterpret_cast<STANDARD_INFORMATION_ATTRIBUTE *>(
                      const_cast<BYTE *>(pSiData));
              info.lastWriteTime.dwLowDateTime =
                  static_cast<DWORD>(pSi->LastModificationTime & 0xFFFFFFFF);
              info.lastWriteTime.dwHighDateTime =
                  static_cast<DWORD>(pSi->LastModificationTime >> 32);
              hasStdInfoTime = true;
            }
          }

          if (pAttrHeader->AttributeType == 0x20) {
            hasAttributeList = true;
          }

          if (pAttrHeader->AttributeType == 0x30 && !pAttrHeader->NonResident) {
            RESIDENT_ATTRIBUTE *pResAttr =
                reinterpret_cast<RESIDENT_ATTRIBUTE *>(pAttrHeader);
            FILE_NAME_ATTRIBUTE *pFn = reinterpret_cast<FILE_NAME_ATTRIBUTE *>(
                &pRecordBytes[dwAttrOffset + pResAttr->ValueOffset]);

            // Always skip DOS-only 8.3 alias (0x02); NTFS always has a matching
            // Win32 (0x01) or Win32+DOS (0x03) attribute (possibly in an
            // extension MFT record for large/fragmented files).
            if (pFn->FileNameType == 0x02) {
              if (fnFileSize == 0)
                fnFileSize = pFn->RealSize;
              if (fnLastWriteTime == 0)
                fnLastWriteTime = pFn->LastModificationTime;
            } else {
              info.name.assign(pFn->FileName, pFn->FileNameLength);
              info.parentFileId = GetMftRecordIndex(pFn->ParentDirectory);
              info.attributes = pFn->Flags;

              if ((pHeader->Flags & 0x02) ||
                  (pFn->Flags & FILE_ATTRIBUTE_DIRECTORY)) {
                info.type = FileType::Folder;
              } else {
                info.type = FileType::NormalFile;
              }

              hasFileName = true;
              fnFileSize = pFn->RealSize;
              fnLastWriteTime = pFn->LastModificationTime;
            }
          } else if (pAttrHeader->AttributeType == 0x80) {
            // Only unnamed stream ($DATA) represents the main file content
            if (pAttrHeader->NameLength == 0) {
              if (pAttrHeader->NonResident) {
                NON_RESIDENT_ATTRIBUTE *pNonResAttr =
                    reinterpret_cast<NON_RESIDENT_ATTRIBUTE *>(pAttrHeader);
                if (pNonResAttr->StartingVcn == 0) {
                  info.fileSize = pNonResAttr->RealSize;
                  foundDataAttribute = true;
                }
              } else {
                RESIDENT_ATTRIBUTE *pResAttr =
                    reinterpret_cast<RESIDENT_ATTRIBUTE *>(pAttrHeader);
                info.fileSize = pResAttr->ValueLength;
                foundDataAttribute = true;
              }
            }
          }

          dwAttrOffset += pAttrHeader->Length;
        }

        // Record $DATA size and $STANDARD_INFORMATION timestamp for multi-record
        // files ($ATTRIBUTE_LIST / extension records) keyed by base FRN so base
        // and extension records can be merged regardless of MFT order.
        if (hasAttributeList || pHeader->BaseFileRecord != 0) {
          DWORDLONG baseFrn = (pHeader->BaseFileRecord != 0)
                                  ? GetMftRecordIndex(pHeader->BaseFileRecord)
                                  : currentRecordIndex;
          if (foundDataAttribute && info.type != FileType::Folder) {
            auto &meta = extMetaMap[baseFrn];
            meta.fileSize = info.fileSize;
            meta.hasSize = true;
          }
          if (hasStdInfoTime) {
            auto &meta = extMetaMap[baseFrn];
            meta.lastWriteTime = info.lastWriteTime;
            meta.hasTime = true;
          }
        }

        if (info.type == FileType::Folder) {
          info.fileSize = 0;
        } else {
          if (info.fileSize == 0 && fnFileSize > 0) {
            info.fileSize = fnFileSize;
          } else if ((info.attributes & (FILE_ATTRIBUTE_REPARSE_POINT |
                                         FILE_ATTRIBUTE_OFFLINE)) &&
                     fnFileSize > info.fileSize) {
            info.fileSize = fnFileSize;
          }
        }

        // Fallback timestamp from $FILE_NAME when $STANDARD_INFORMATION (0x10)
        // is not in this MFT record (e.g., NTFS extension records for large/
        // fragmented video files).
        if (info.lastWriteTime.dwLowDateTime == 0 &&
            info.lastWriteTime.dwHighDateTime == 0 && fnLastWriteTime != 0) {
          info.lastWriteTime.dwLowDateTime =
              static_cast<DWORD>(fnLastWriteTime & 0xFFFFFFFF);
          info.lastWriteTime.dwHighDateTime =
              static_cast<DWORD>(fnLastWriteTime >> 32);
        }

        if (hasFileName && !info.name.empty() && info.name[0] != L'$') {
          if (pHeader->BaseFileRecord != 0) {
            info.fileId = pHeader->BaseFileRecord;
          }

          if (info.type == FileType::Folder) {
            FolderNode node;
            node.name = info.name;
            node.parentFileId = GetMftRecordIndex(info.parentFileId);

            DWORDLONG cleanFrn = GetMftRecordIndex(info.fileId);
            folderMap[cleanFrn] = node;

            if (pHeader->BaseFileRecord != 0) {
              DWORDLONG baseFrn = GetMftRecordIndex(pHeader->BaseFileRecord);
              folderMap[baseFrn] = node;
            }
          }

          _fileList.push_back(std::move(info));
        }
      }

      currentRecordIndex++;
    }

    bytesRemainingInRun -= bytesRead;
  }
}

bool CFileCollector::EnumerateMftDataRuns(wchar_t driveLetter) {
  wchar_t volumePath[] = L"\\\\.\\C:";
  volumePath[4] = driveLetter;

  HANDLE hVolume =
      ::CreateFileW(volumePath, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, 0, NULL);

  if (hVolume == INVALID_HANDLE_VALUE)
    return false;

  // Query USN journal state BEFORE scanning MFT so no changes during/after
  // the scan are missed by incremental USN polling.
  VolumeJournalState journalState = {};
  bool hasJournal = false;
  USN_JOURNAL_DATA_V0 journalData = {};
  DWORD journalBytes = 0;
  if (::DeviceIoControl(hVolume, FSCTL_QUERY_USN_JOURNAL, NULL, 0, &journalData,
                        sizeof(journalData), &journalBytes, NULL)) {
    journalState.driveLetter = driveLetter;
    journalState.journalId = journalData.UsnJournalID;
    journalState.nextUsn = journalData.NextUsn;
    hasJournal = true;
  }

  NTFS_VOLUME_DATA_BUFFER volumeData = {0};
  DWORD bytesReturned = 0;

  if (!::DeviceIoControl(hVolume, FSCTL_GET_NTFS_VOLUME_DATA, NULL, 0,
                         &volumeData, sizeof(volumeData), &bytesReturned,
                         NULL)) {
    ::CloseHandle(hVolume);
    return false;
  }

  const size_t startFileIdx = _fileList.size();

  const DWORD bytesPerCluster = volumeData.BytesPerCluster;
  const DWORD bytesPerRecord = volumeData.BytesPerFileRecordSegment;

  LARGE_INTEGER mftStartOffset;
  mftStartOffset.QuadPart = volumeData.MftStartLcn.QuadPart * bytesPerCluster;
  ::SetFilePointerEx(hVolume, mftStartOffset, NULL, FILE_BEGIN);

  std::vector<BYTE> recordZero(bytesPerRecord);
  DWORD bytesRead = 0;
  if (!::ReadFile(hVolume, recordZero.data(), bytesPerRecord, &bytesRead,
                  NULL) ||
      bytesRead == 0) {
    ::CloseHandle(hVolume);
    return false;
  }

  ApplyUsafixup(recordZero.data(), bytesPerRecord);

  FILE_RECORD_HEADER *pHeader =
      reinterpret_cast<FILE_RECORD_HEADER *>(recordZero.data());
  if (pHeader->Type != 0x454C4946) {
    ::CloseHandle(hVolume);
    return false;
  }

  DWORD dwAttrOffset = pHeader->AttributeOffset;
  const BYTE *pRunList = nullptr;

  while (dwAttrOffset + sizeof(ATTRIBUTE_HEADER) <= bytesPerRecord) {
    ATTRIBUTE_HEADER *pAttrHeader =
        reinterpret_cast<ATTRIBUTE_HEADER *>(&recordZero[dwAttrOffset]);
    if (pAttrHeader->AttributeType == 0xFFFFFFFF || pAttrHeader->Length == 0)
      break;

    if (pAttrHeader->AttributeType == 0x80 && pAttrHeader->NonResident) {
      NON_RESIDENT_ATTRIBUTE *pNonResAttr =
          reinterpret_cast<NON_RESIDENT_ATTRIBUTE *>(pAttrHeader);
      pRunList = reinterpret_cast<const BYTE *>(pAttrHeader) +
                 pNonResAttr->RunArrayOffset;
      break;
    }

    dwAttrOffset += pAttrHeader->Length;
  }

  if (!pRunList) {
    ::CloseHandle(hVolume);
    return false;
  }

  std::unordered_map<DWORDLONG, FolderNode> folderMap;
  std::unordered_map<DWORDLONG, ExtRecordMeta> extMetaMap;
  ULONGLONG currentLcn = 0;
  ULONGLONG currentRecordIndex = 0;
  const BYTE *pRun = pRunList;

  while (*pRun != 0x00) {
    BYTE lenBytes = *pRun & 0x0F;
    BYTE offsetBytes = (*pRun >> 4) & 0x0F;
    pRun++;

    ULONGLONG runLength = 0;
    for (BYTE i = 0; i < lenBytes; ++i) {
      runLength |= (static_cast<ULONGLONG>(*pRun++) << (i * 8));
    }

    LONGLONG runOffset = DecodeRunOffset(pRun, offsetBytes);
    pRun += offsetBytes;
    currentLcn += runOffset;

    ProcessMftRun(hVolume, currentLcn, runLength, bytesPerCluster,
                  bytesPerRecord, driveLetter, currentRecordIndex, folderMap,
                  extMetaMap);
  }

  // Merge $DATA size and $STANDARD_INFORMATION timestamps collected from
  // base/extension MFT records for multi-record ($ATTRIBUTE_LIST) files.
  if (!extMetaMap.empty()) {
    const size_t totalFiles = _fileList.size();
    for (size_t i = startFileIdx; i < totalFiles; ++i) {
      auto &file = _fileList[i];
      DWORDLONG baseFrn = GetMftRecordIndex(file.fileId);
      auto it = extMetaMap.find(baseFrn);
      if (it != extMetaMap.end()) {
        if (file.type != FileType::Folder && it->second.hasSize &&
            it->second.fileSize > 0) {
          file.fileSize = it->second.fileSize;
        }
        if (it->second.hasTime) {
          file.lastWriteTime = it->second.lastWriteTime;
        }
      }
    }
  }

  buildPathPool(driveLetter, folderMap, startFileIdx);
  if (hasJournal) {
    _journals.push_back(journalState);
  } else {
    // NTFS volume without an active USN journal: convert its entries to
    // path-indexed mode so ReadDirectoryChangesW can maintain them.
    const size_t totalFiles = _fileList.size();
    for (size_t i = startFileIdx; i < totalFiles; ++i) {
      auto &file = _fileList[i];
      uint64_t frnKey = MakeVolumeFrnKey(file.driveLetter, file.fileId);
      _frnToIndex.erase(frnKey);
      if (file.type == FileType::Folder) {
        auto fIt = _folderFrnToPathId.find(frnKey);
        if (fIt != _folderFrnToPathId.end()) {
          if (fIt->second < _paths.size()) {
            std::wstring folderFull =
                std::wstring(1, driveLetter) + L":" + _paths[fIt->second];
            _pathToPathId[NormalizePathKey(folderFull)] = fIt->second;
          }
          _folderFrnToPathId.erase(fIt);
        }
      }
      file.fileId = 0;
      file.parentFileId = 0;
      _pathToIndex[NormalizePathKey(getFullPathUnlocked(file))] = i;
    }
  }
  ::CloseHandle(hVolume);
  return true;
}

struct CFileCollector::MatchPool {
  unsigned int numWorkers = 0;  // helper threads (calling thread runs slot 0)
  std::vector<std::thread> threads;
  std::mutex runMutex;
  std::mutex mtx;
  std::condition_variable cvStart;
  std::condition_variable cvDone;
  const std::function<void(unsigned int)> *currentTask = nullptr;
  uint64_t generation = 0;
  unsigned int activeWorkers = 0;
  bool stop = false;

  explicit MatchPool(unsigned int totalThreads) {
    numWorkers = (totalThreads > 1) ? (totalThreads - 1) : 0;
    threads.reserve(numWorkers);
    for (unsigned int i = 0; i < numWorkers; ++i) {
      const unsigned int workerSlot = i + 1;
      threads.emplace_back([this, workerSlot]() {
        uint64_t seenGen = 0;
        for (;;) {
          const std::function<void(unsigned int)> *task = nullptr;
          {
            std::unique_lock<std::mutex> lock(mtx);
            cvStart.wait(lock, [this, seenGen]() {
              return stop || generation != seenGen;
            });
            if (stop)
              return;
            seenGen = generation;
            task = currentTask;
          }
          if (task) {
            (*task)(workerSlot);
          }
          {
            std::lock_guard<std::mutex> lock(mtx);
            if (--activeWorkers == 0) {
              cvDone.notify_one();
            }
          }
        }
      });
    }
  }

  ~MatchPool() {
    {
      std::lock_guard<std::mutex> lock(mtx);
      stop = true;
    }
    cvStart.notify_all();
    for (auto &t : threads) {
      if (t.joinable())
        t.join();
    }
  }

  unsigned int totalSlots() const noexcept { return numWorkers + 1; }

  void run(const std::function<void(unsigned int)> &task) {
    if (numWorkers == 0) {
      task(0);
      return;
    }
    std::lock_guard<std::mutex> runLock(runMutex);
    {
      std::lock_guard<std::mutex> lock(mtx);
      currentTask = &task;
      activeWorkers = numWorkers;
      ++generation;
    }
    cvStart.notify_all();

    // Execute slot 0 on the calling thread
    task(0);

    std::unique_lock<std::mutex> lock(mtx);
    cvDone.wait(lock, [this]() { return activeWorkers == 0; });
    currentTask = nullptr;
  }
};

CFileCollector::CFileCollector()
    : count(0), m_indexedDrives(0), m_failedDrives(0) {}

CFileCollector::~CFileCollector() = default;

size_t CFileCollector::getCount() const {
  std::shared_lock lock(m_mutex);
  return count;
}

uint64_t CFileCollector::MakeVolumeFrnKey(wchar_t driveLetter, DWORDLONG frn) {
  uint64_t driveIdx = static_cast<uint64_t>(
      (driveLetter >= L'a' && driveLetter <= L'z') ? (driveLetter - L'a')
                                                   : (driveLetter - L'A'));
  return (driveIdx << 48) | GetMftRecordIndex(frn);
}

void CFileCollector::clear() {
  std::unique_lock lock(m_mutex);
  _fileList.clear();
  _paths.clear();
  _frnToIndex.clear();
  _folderFrnToPathId.clear();
  _pathToIndex.clear();
  _pathToPathId.clear();
  _folderSizes.clear();
  _indexedDriveSet.clear();
  _journals.clear();
  count = 0;
  m_indexedDrives = 0;
  m_failedDrives = 0;
}

namespace {
inline ULONGLONG ComputeSizeOnDisk(ULONGLONG size) noexcept {
  return (size == 0) ? 0ULL : (((size + 4095ULL) / 4096ULL) * 4096ULL);
}

inline void ApplySignedDelta(ULONGLONG &target, LONGLONG delta) noexcept {
  if (delta >= 0) {
    target += static_cast<ULONGLONG>(delta);
  } else {
    ULONGLONG mag = static_cast<ULONGLONG>(-(delta + 1)) + 1ULL;
    target = (target > mag) ? (target - mag) : 0ULL;
  }
}
}  // namespace

std::wstring CFileCollector::NormalizePathKey(const std::wstring &path) {
  std::wstring key = path;
  while (key.size() > 3 && key.back() == L'\\') {
    key.pop_back();
  }
  if (!key.empty()) {
    ::CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
  }
  return key;
}

bool CFileCollector::SplitFullPath(const std::wstring &fullPath,
                                   wchar_t &driveLetter, std::wstring &relDir,
                                   std::wstring &name) {
  std::wstring clean = fullPath;
  while (clean.size() > 3 && clean.back() == L'\\') {
    clean.pop_back();
  }
  if (clean.size() < 4 || clean[1] != L':' || clean[2] != L'\\') {
    return false;
  }
  driveLetter = static_cast<wchar_t>(::towupper(clean[0]));
  size_t lastSlash = clean.find_last_of(L'\\');
  if (lastSlash == std::wstring::npos || lastSlash + 1 >= clean.size()) {
    return false;
  }
  name = clean.substr(lastSlash + 1);
  if (lastSlash > 2) {
    relDir = clean.substr(2, lastSlash - 2);
  } else {
    relDir.clear();
  }
  return true;
}

bool CFileCollector::isUsnMonitored(wchar_t driveLetter) const {
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  std::shared_lock lock(m_mutex);
  for (const auto &j : _journals) {
    if (static_cast<wchar_t>(::towupper(j.driveLetter)) == up) {
      return true;
    }
  }
  return false;
}

bool CFileCollector::isDriveIndexed(wchar_t driveLetter) const {
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  std::shared_lock lock(m_mutex);
  return _indexedDriveSet.count(up) > 0;
}

bool CFileCollector::getFolderSize(const std::wstring &fullFolderPath,
                                   ULONGLONG &outSize,
                                   ULONGLONG &outSizeOnDisk) const {
  if (fullFolderPath.empty())
    return false;
  std::wstring key = NormalizePathKey(fullFolderPath);
  std::shared_lock lock(m_mutex);
  auto it = _folderSizes.find(key);
  if (it == _folderSizes.end())
    return false;
  outSize = it->second.size;
  outSizeOnDisk = it->second.sizeOnDisk;
  return true;
}

void CFileCollector::RebuildFolderSizesUnlocked() {
  _folderSizes.clear();
  if (_fileList.empty())
    return;

  std::vector<FolderSizeInfo> pathDirect(_paths.size());
  std::vector<wchar_t> pathDrive(_paths.size(), 0);
  FolderSizeInfo rootDirect[26] = {};

  for (const auto &file : _fileList) {
    if (file.type == FileType::Folder) {
      _folderSizes.emplace(NormalizePathKey(getFullPathUnlocked(file)),
                           FolderSizeInfo{});
    } else {
      ULONGLONG sz = file.fileSize;
      ULONGLONG szDisk = ComputeSizeOnDisk(sz);
      if (file.pathId > 0 && file.pathId < _paths.size()) {
        pathDirect[file.pathId].size += sz;
        pathDirect[file.pathId].sizeOnDisk += szDisk;
        if (pathDrive[file.pathId] == 0) {
          pathDrive[file.pathId] = file.driveLetter;
        }
      } else {
        wchar_t up = static_cast<wchar_t>(::towupper(file.driveLetter));
        if (up >= L'A' && up <= L'Z') {
          rootDirect[up - L'A'].size += sz;
          rootDirect[up - L'A'].sizeOnDisk += szDisk;
        }
      }
    }
  }

  // Roll up direct folder sizes along ancestor chains
  for (size_t pid = 1; pid < _paths.size(); ++pid) {
    const auto &direct = pathDirect[pid];
    if ((direct.size == 0 && direct.sizeOnDisk == 0) || pathDrive[pid] == 0)
      continue;

    std::wstring cur =
        NormalizePathKey(std::wstring(1, pathDrive[pid]) + L":" + _paths[pid]);
    for (;;) {
      auto &entry = _folderSizes[cur];
      entry.size += direct.size;
      entry.sizeOnDisk += direct.sizeOnDisk;

      if (cur.size() <= 3)
        break;
      size_t pos = cur.find_last_of(L'\\');
      if (pos == std::wstring::npos)
        break;
      if (pos <= 2) {
        cur.resize(3);
      } else {
        cur.resize(pos);
      }
    }
  }

  for (int d = 0; d < 26; ++d) {
    if (rootDirect[d].size > 0 || rootDirect[d].sizeOnDisk > 0) {
      std::wstring rootKey;
      rootKey.push_back(static_cast<wchar_t>(L'a' + d));
      rootKey.append(L":\\");
      auto &entry = _folderSizes[rootKey];
      entry.size += rootDirect[d].size;
      entry.sizeOnDisk += rootDirect[d].sizeOnDisk;
    }
  }
}

void CFileCollector::AdjustAncestorFolderSizesUnlocked(
    const std::wstring &fullPath, LONGLONG deltaSize, LONGLONG deltaSizeOnDisk,
    bool includeSelf) {
  if (deltaSize == 0 && deltaSizeOnDisk == 0)
    return;

  std::wstring cur = NormalizePathKey(fullPath);
  if (cur.size() < 3 || cur[1] != L':' || cur[2] != L'\\')
    return;

  if (!includeSelf) {
    if (cur.size() <= 3)
      return;
    size_t pos = cur.find_last_of(L'\\');
    if (pos == std::wstring::npos)
      return;
    if (pos <= 2) {
      cur.resize(3);
    } else {
      cur.resize(pos);
    }
  }

  for (;;) {
    auto &entry = _folderSizes[cur];
    ApplySignedDelta(entry.size, deltaSize);
    ApplySignedDelta(entry.sizeOnDisk, deltaSizeOnDisk);

    if (cur.size() <= 3)
      break;
    size_t pos = cur.find_last_of(L'\\');
    if (pos == std::wstring::npos)
      break;
    if (pos <= 2) {
      cur.resize(3);
    } else {
      cur.resize(pos);
    }
  }
}

void CFileCollector::RemoveFolderSizeSubtreeUnlocked(
    const std::wstring &fullFolderPath) {
  std::wstring key = NormalizePathKey(fullFolderPath);
  if (key.empty())
    return;

  auto it = _folderSizes.find(key);
  if (it != _folderSizes.end()) {
    ULONGLONG sz = it->second.size;
    ULONGLONG szDisk = it->second.sizeOnDisk;
    if (sz > 0 || szDisk > 0) {
      AdjustAncestorFolderSizesUnlocked(fullFolderPath,
                                        -static_cast<LONGLONG>(sz),
                                        -static_cast<LONGLONG>(szDisk), false);
    }
  }

  std::wstring prefix = key + L"\\";
  for (auto fIt = _folderSizes.begin(); fIt != _folderSizes.end();) {
    if (fIt->first == key ||
        (fIt->first.size() > prefix.size() &&
         fIt->first.compare(0, prefix.size(), prefix) == 0)) {
      fIt = _folderSizes.erase(fIt);
    } else {
      ++fIt;
    }
  }
}

void CFileCollector::RenameFolderSizeSubtreeUnlocked(
    const std::wstring &oldFullFolderPath,
    const std::wstring &newFullFolderPath, bool parentChanged) {
  std::wstring oldKey = NormalizePathKey(oldFullFolderPath);
  std::wstring newKey = NormalizePathKey(newFullFolderPath);
  if (oldKey.empty() || newKey.empty() || oldKey == newKey)
    return;

  if (parentChanged) {
    auto it = _folderSizes.find(oldKey);
    if (it != _folderSizes.end()) {
      ULONGLONG sz = it->second.size;
      ULONGLONG szDisk = it->second.sizeOnDisk;
      if (sz > 0 || szDisk > 0) {
        AdjustAncestorFolderSizesUnlocked(oldFullFolderPath,
                                          -static_cast<LONGLONG>(sz),
                                          -static_cast<LONGLONG>(szDisk), false);
        AdjustAncestorFolderSizesUnlocked(newFullFolderPath,
                                          static_cast<LONGLONG>(sz),
                                          static_cast<LONGLONG>(szDisk), false);
      }
    }
  }

  std::wstring oldPrefix = oldKey + L"\\";
  std::vector<std::pair<std::wstring, FolderSizeInfo>> moved;
  for (auto fIt = _folderSizes.begin(); fIt != _folderSizes.end();) {
    if (fIt->first == oldKey) {
      moved.emplace_back(newKey, fIt->second);
      fIt = _folderSizes.erase(fIt);
    } else if (fIt->first.size() > oldPrefix.size() &&
               fIt->first.compare(0, oldPrefix.size(), oldPrefix) == 0) {
      moved.emplace_back(newKey + fIt->first.substr(oldKey.size()),
                         fIt->second);
      fIt = _folderSizes.erase(fIt);
    } else {
      ++fIt;
    }
  }

  for (auto &kv : moved) {
    _folderSizes[std::move(kv.first)] = kv.second;
  }
}

DWORD CFileCollector::EnsurePathIdUnlocked(wchar_t driveLetter,
                                           const std::wstring &relPath) {
  if (_paths.empty()) {
    _paths.push_back(L"");
  }
  if (relPath.empty()) {
    return 0;
  }
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  std::wstring fullDir = std::wstring(1, up) + L":" + relPath;
  std::wstring key = NormalizePathKey(fullDir);
  auto it = _pathToPathId.find(key);
  if (it != _pathToPathId.end()) {
    return it->second;
  }
  DWORD newId = static_cast<DWORD>(_paths.size());
  _paths.push_back(relPath);
  _pathToPathId[std::move(key)] = newId;
  return newId;
}

void CFileCollector::ScanSubtreeFastUnlocked(wchar_t driveLetter,
                                             const std::wstring &dirPath) {
  std::wstring cleanDir = dirPath;
  while (cleanDir.size() > 3 && cleanDir.back() == L'\\') {
    cleanDir.pop_back();
  }

  std::wstring searchMask = cleanDir;
  if (!searchMask.empty() && searchMask.back() != L'\\') {
    searchMask.push_back(L'\\');
  }
  if (searchMask.compare(0, 4, L"\\\\?\\") != 0) {
    searchMask = L"\\\\?\\" + searchMask;
  }
  searchMask += L"*.*";

  WIN32_FIND_DATAW fileData = {};
  HANDLE hFind = ::FindFirstFileExW(searchMask.c_str(), FindExInfoBasic,
                                    &fileData, FindExSearchNameMatch, NULL,
                                    FIND_FIRST_EX_LARGE_FETCH);
  if (hFind == INVALID_HANDLE_VALUE) {
    return;
  }

  std::wstring relPath;
  if (cleanDir.size() > 3) {
    relPath = cleanDir.substr(2);
  }
  DWORD currentPathId = EnsurePathIdUnlocked(driveLetter, relPath);

  std::vector<std::wstring> subs;
  do {
    if (!IsDots(fileData.cFileName)) {
      const bool bDir = (fileData.dwFileAttributes &
                         FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY;
      if (fileData.cFileName[0] == L'$') {
        continue;
      }

      MftFileInfo info;
      info.name = fileData.cFileName;
      info.fileId = 0;
      info.parentFileId = 0;
      info.fileSize =
          bDir ? 0
               : ((static_cast<ULONGLONG>(fileData.nFileSizeHigh) << 32) |
                  fileData.nFileSizeLow);
      info.attributes = fileData.dwFileAttributes;
      info.type = bDir ? FileType::Folder : FileType::NormalFile;
      info.driveLetter = driveLetter;
      info.lastWriteTime = fileData.ftLastWriteTime;
      info.pathId = currentPathId;

      std::wstring itemFull = getFullPathUnlocked(info);
      std::wstring itemKey = NormalizePathKey(itemFull);
      auto existing = _pathToIndex.find(itemKey);
      if (existing != _pathToIndex.end()) {
        if (!bDir) {
          ULONGLONG oldSz = _fileList[existing->second].fileSize;
          ULONGLONG newSz = info.fileSize;
          if (newSz != oldSz) {
            AdjustAncestorFolderSizesUnlocked(
                itemFull,
                static_cast<LONGLONG>(newSz) - static_cast<LONGLONG>(oldSz),
                static_cast<LONGLONG>(ComputeSizeOnDisk(newSz)) -
                    static_cast<LONGLONG>(ComputeSizeOnDisk(oldSz)),
                false);
          }
        }
        _fileList[existing->second] = std::move(info);
      } else {
        if (bDir) {
          _folderSizes.emplace(itemKey, FolderSizeInfo{});
        } else {
          AdjustAncestorFolderSizesUnlocked(
              itemFull, static_cast<LONGLONG>(info.fileSize),
              static_cast<LONGLONG>(ComputeSizeOnDisk(info.fileSize)), false);
        }
        size_t newIdx = _fileList.size();
        _fileList.push_back(std::move(info));
        _pathToIndex[std::move(itemKey)] = newIdx;
      }

      if (bDir && ifNotJunctionPoint(fileData.dwFileAttributes)) {
        subs.emplace_back(fileData.cFileName);
      }
    }
  } while (::FindNextFileW(hFind, &fileData));

  ::FindClose(hFind);

  for (const auto &sub : subs) {
    std::wstring nextPath = cleanDir;
    if (!nextPath.empty() && nextPath.back() != L'\\') {
      nextPath.push_back(L'\\');
    }
    nextPath += sub;
    ScanSubtreeFastUnlocked(driveLetter, nextPath);
  }
}

bool CFileCollector::scan_drive_fast(wchar_t driveLetter) {
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  std::wstring root = std::wstring(1, up) + L":\\";
  if (::GetFileAttributesW(root.c_str()) == INVALID_FILE_ATTRIBUTES) {
    return false;
  }

  std::unique_lock lock(m_mutex);
  _indexedDriveSet.insert(up);
  ScanSubtreeFastUnlocked(up, root);
  count = _fileList.size();
  return true;
}

void CFileCollector::remove_drive(wchar_t driveLetter) {
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  wchar_t low = static_cast<wchar_t>(::towlower(driveLetter));
  std::unique_lock lock(m_mutex);

  _indexedDriveSet.erase(up);

  size_t i = 0;
  while (i < _fileList.size()) {
    if (static_cast<wchar_t>(::towupper(_fileList[i].driveLetter)) == up) {
      RemoveAtIndexUnlocked(i);
    } else {
      ++i;
    }
  }

  uint64_t drivePrefix = MakeVolumeFrnKey(up, 0);
  uint64_t driveMask = 0xFFFF000000000000ULL;
  for (auto it = _folderFrnToPathId.begin(); it != _folderFrnToPathId.end();) {
    if ((it->first & driveMask) == drivePrefix) {
      it = _folderFrnToPathId.erase(it);
    } else {
      ++it;
    }
  }

  for (auto it = _pathToPathId.begin(); it != _pathToPathId.end();) {
    if (!it->first.empty() && it->first[0] == low) {
      it = _pathToPathId.erase(it);
    } else {
      ++it;
    }
  }

  for (auto it = _folderSizes.begin(); it != _folderSizes.end();) {
    if (!it->first.empty() && it->first[0] == low) {
      it = _folderSizes.erase(it);
    } else {
      ++it;
    }
  }

  _journals.erase(
      std::remove_if(_journals.begin(), _journals.end(),
                     [up](const VolumeJournalState &j) {
                       return static_cast<wchar_t>(::towupper(j.driveLetter)) ==
                              up;
                     }),
      _journals.end());

  count = _fileList.size();
}

void CFileCollector::scan_fast(const TCHAR *path, CWnd *pWnd) {
  CString searchMask = path;
  SureBackSlash(searchMask);

  if (searchMask.Left(4) != _T("\\\\?\\")) {
    searchMask = _T("\\\\?\\") + searchMask;
  }
  searchMask += _T("*.*");

  WIN32_FIND_DATA fileData;

  HANDLE hFind =
      ::FindFirstFileEx(searchMask, FindExInfoBasic, &fileData,
                        FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);

  if (hFind == INVALID_HANDLE_VALUE)
    return;

  CString dirPath = path;
  while (dirPath.GetLength() > 2 && dirPath[dirPath.GetLength() - 1] == _T('\\')) {
    dirPath.Delete(dirPath.GetLength() - 1);
  }

  wchar_t driveLetter = dirPath.GetLength() >= 1 ? dirPath[0] : L'C';
  std::wstring relPath;
  if (dirPath.GetLength() > 2) {
    relPath = static_cast<const wchar_t *>(dirPath) + 2;
  }

  if (_paths.empty()) {
    _paths.push_back(L"");
  }
  DWORD currentPathId = static_cast<DWORD>(_paths.size());
  _paths.push_back(std::move(relPath));

  std::vector<CString> subs;

  do {
    if (!IsDots(fileData.cFileName)) {
      const bool bDir = (fileData.dwFileAttributes &
                         FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY;

      MftFileInfo info;
      info.name = fileData.cFileName;
      info.fileId = 0;
      info.parentFileId = 0;
      info.fileSize = bDir ? 0 : ((static_cast<ULONGLONG>(fileData.nFileSizeHigh) << 32) |
                                   fileData.nFileSizeLow);
      info.attributes = fileData.dwFileAttributes;
      info.type = bDir ? FileType::Folder : FileType::NormalFile;
      info.driveLetter = driveLetter;
      info.lastWriteTime = fileData.ftLastWriteTime;
      info.pathId = currentPathId;

      _fileList.push_back(std::move(info));
      count++;

      if (bDir && ifNotJunctionPoint(fileData.dwFileAttributes)) {
        subs.push_back(fileData.cFileName);
      }
    }
  } while (::FindNextFile(hFind, &fileData));

  ::FindClose(hFind);

  for (const auto &subDir : subs) {
    CString nextPath = path;
    SureBackSlash(nextPath);
    nextPath += subDir;
    scan_fast(nextPath, pWnd);
  }
}

void CFileCollector::scan_all_journals() {
  clear();
  _fileList.reserve(500000);

  DWORD dwDrives = ::GetLogicalDrives();
  DWORD dwMask = 1;

  for (int i = 0; i < 26; i++) {
    if (dwDrives & dwMask) {
      wchar_t driveLetter = static_cast<wchar_t>(L'A' + i);

      CString strDrive;
      strDrive.Format(_T("%c:\\"), driveLetter);

      UINT nDriveType = ::GetDriveType(strDrive);

      if (nDriveType == DRIVE_FIXED || nDriveType == DRIVE_RAMDISK) {
        if (EnumerateMftDataRuns(driveLetter)) {
          _indexedDriveSet.insert(static_cast<wchar_t>(::towupper(driveLetter)));
          m_indexedDrives++;
        } else if (scan_drive_fast(driveLetter)) {
          m_indexedDrives++;
        } else {
          m_failedDrives++;
        }
      }
    }
    dwMask <<= 1;
  }

  RebuildFolderSizesUnlocked();
  count = _fileList.size();
}

bool CFileCollector::match_string(
    const wchar_t *searchPattern, TMftFileInfofoVector &result,
    SearchCategory category, const std::atomic<uint64_t> *pCancelGen,
    uint64_t expectedGen) const {
  auto isCanceled = [pCancelGen, expectedGen]() noexcept {
    return pCancelGen != nullptr &&
           pCancelGen->load(std::memory_order_relaxed) != expectedGen;
  };

  std::shared_lock lock(m_mutex);
  result.clear();

  if (_fileList.empty() || isCanceled())
    return !isCanceled();

  const SearchQuery parsedQuery(
      searchPattern ? std::wstring_view(searchPattern) : std::wstring_view());

  if (parsedQuery.empty() && category == SearchCategory::Everything)
    return true;

  const size_t totalFiles = _fileList.size();

  const unsigned int hwThreads =
      (std::max)(1u, std::thread::hardware_concurrency());
  const unsigned int targetThreads = (std::min)(hwThreads, 8u);
  const bool usePool = (totalFiles >= 32768 && targetThreads > 1);

  unsigned int numThreads = 1;
  if (usePool) {
    if (!m_matchPool) {
      m_matchPool = std::make_unique<MatchPool>(targetThreads);
    }
    numThreads = m_matchPool->totalSlots();
  }

  const size_t chunkSize = (totalFiles + numThreads - 1) / numThreads;
  std::vector<TMftFileInfofoVector> threadResults(numThreads);

  auto runChunk = [this, &parsedQuery, category, chunkSize, totalFiles,
                   &threadResults, isCanceled](unsigned int t) {
    const size_t startIdx = static_cast<size_t>(t) * chunkSize;
    if (startIdx >= totalFiles)
      return;
    const size_t endIdx = (std::min)(startIdx + chunkSize, totalFiles);

    auto &localList = threadResults[t];
    localList.reserve(2048);

    const MftFileInfo *pData = _fileList.data();

    if (parsedQuery.empty()) {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        if (MatchesCategory(pData[i], category)) {
          localList.push_back(pData[i]);
        }
      }
    } else {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        if (MatchesCategory(pData[i], category) &&
            parsedQuery.matches(pData[i].name)) {
          localList.push_back(pData[i]);
        }
      }
    }
  };

  if (usePool) {
    m_matchPool->run(runChunk);
  } else {
    runChunk(0);
  }

  if (isCanceled())
    return false;

  size_t totalMatches = 0;
  for (const auto &localList : threadResults) {
    totalMatches += localList.size();
  }

  result.reserve(totalMatches);
  for (auto &localList : threadResults) {
    if (isCanceled()) {
      result.clear();
      return false;
    }
    result.insert(result.end(), std::make_move_iterator(localList.begin()),
                  std::make_move_iterator(localList.end()));
  }
  return true;
}

bool CFileCollector::sort_matches(
    TMftFileInfofoVector &matches, int sortCol, bool sortAsc,
    const std::atomic<uint64_t> *pCancelGen, uint64_t expectedGen) const {
  if (pCancelGen != nullptr &&
      pCancelGen->load(std::memory_order_relaxed) != expectedGen) {
    return false;
  }

  switch (sortCol) {
    case 0:
      std::sort(matches.begin(), matches.end(),
                [sortAsc](const MftFileInfo &a, const MftFileInfo &b) {
                  int cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
                  return sortAsc ? (cmp < 0) : (cmp > 0);
                });
      break;
    case 1: {
      // Hold shared lock once and compare directly against _paths (zero heap
      // allocations and zero per-comparison mutex locks).
      std::shared_lock lock(m_mutex);
      const size_t pathsSize = _paths.size();
      const auto &paths = _paths;
      std::sort(matches.begin(), matches.end(),
                [&paths, pathsSize, sortAsc](const MftFileInfo &a,
                                             const MftFileInfo &b) {
                  if (a.driveLetter != b.driveLetter) {
                    int cmp = (a.driveLetter < b.driveLetter) ? -1 : 1;
                    return sortAsc ? (cmp < 0) : (cmp > 0);
                  }
                  int cmp = 0;
                  if (a.pathId != b.pathId) {
                    const wchar_t *pa =
                        (a.pathId < pathsSize && !paths[a.pathId].empty())
                            ? paths[a.pathId].c_str()
                            : L"\\";
                    const wchar_t *pb =
                        (b.pathId < pathsSize && !paths[b.pathId].empty())
                            ? paths[b.pathId].c_str()
                            : L"\\";
                    cmp = _wcsicmp(pa, pb);
                  }
                  if (cmp == 0)
                    cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
                  return sortAsc ? (cmp < 0) : (cmp > 0);
                });
      break;
    }
    case 2:
      std::sort(matches.begin(), matches.end(),
                [sortAsc](const MftFileInfo &a, const MftFileInfo &b) {
                  if (a.fileSize != b.fileSize)
                    return sortAsc ? (a.fileSize < b.fileSize)
                                   : (a.fileSize > b.fileSize);
                  return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
                });
      break;
    case 3:
      std::sort(matches.begin(), matches.end(),
                [sortAsc](const MftFileInfo &a, const MftFileInfo &b) {
                  LONG cmp =
                      ::CompareFileTime(&a.lastWriteTime, &b.lastWriteTime);
                  if (cmp != 0)
                    return sortAsc ? (cmp < 0) : (cmp > 0);
                  return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
                });
      break;
  }

  return pCancelGen == nullptr ||
         pCancelGen->load(std::memory_order_relaxed) == expectedGen;
}

void CFileCollector::scan_all() {
  scan_all_journals();
  count = _fileList.size();
}

void CFileCollector::buildPathPool(
    wchar_t driveLetter,
    const std::unordered_map<DWORDLONG, FolderNode> &folderMap,
    size_t startFileIdx) {

  std::unordered_map<DWORDLONG, DWORD> folderToPathIdMap;
  folderToPathIdMap.reserve(folderMap.size());

  std::unordered_map<DWORDLONG, std::wstring> resolvedCache;
  resolvedCache.reserve(folderMap.size());

  if (_paths.empty()) {
    _paths.push_back(L"");
  }

  for (const auto &[frn, node] : folderMap) {
    std::wstring relFolderPath =
        ResolveFolderPath(frn, folderMap, resolvedCache);

    DWORD pathId = static_cast<DWORD>(_paths.size());
    _paths.push_back(std::move(relFolderPath));
    folderToPathIdMap[frn] = pathId;
    _folderFrnToPathId[MakeVolumeFrnKey(driveLetter, frn)] = pathId;
  }

  const size_t totalFiles = _fileList.size();
  _frnToIndex.reserve(totalFiles);
  for (size_t i = startFileIdx; i < totalFiles; ++i) {
    auto &file = _fileList[i];
    DWORDLONG maskedParentFrn = GetMftRecordIndex(file.parentFileId);

    auto it = folderToPathIdMap.find(maskedParentFrn);
    if (it != folderToPathIdMap.end()) {
      file.pathId = it->second;
    } else {
      file.pathId = 0;
    }

    _frnToIndex[MakeVolumeFrnKey(file.driveLetter, file.fileId)] = i;
  }
}

std::wstring CFileCollector::ResolveFolderPath(
    DWORDLONG folderFrn,
    const std::unordered_map<DWORDLONG, FolderNode> &folderMap,
    std::unordered_map<DWORDLONG, std::wstring> &resolvedCache) const {
  DWORDLONG cleanFrn = GetMftRecordIndex(folderFrn);
  if (cleanFrn == 0 || cleanFrn == 5) {
    return L"";
  }

  auto cacheIt = resolvedCache.find(cleanFrn);
  if (cacheIt != resolvedCache.end()) {
    return cacheIt->second;
  }

  auto nodeIt = folderMap.find(cleanFrn);
  if (nodeIt == folderMap.end()) {
    return L"";
  }

  const FolderNode &node = nodeIt->second;
  DWORDLONG parentFrn = GetMftRecordIndex(node.parentFileId);

  if (parentFrn == cleanFrn) {
    return L"\\" + node.name;
  }

  std::wstring parentPath =
      ResolveFolderPath(parentFrn, folderMap, resolvedCache);
  std::wstring fullRelPath = parentPath + L"\\" + node.name;

  resolvedCache[cleanFrn] = fullRelPath;
  return fullRelPath;
}

std::wstring CFileCollector::getPathUnlocked(const MftFileInfo &file) const {
  std::wstring path;
  path.reserve(260);

  path.push_back(file.driveLetter);
  path.append(L":");

  if (file.pathId < _paths.size() && !_paths[file.pathId].empty()) {
    path.append(_paths[file.pathId]);
  } else {
    path.push_back(L'\\');
  }

  return path;
}

std::wstring CFileCollector::getFullPathUnlocked(const MftFileInfo &file) const {
  std::wstring full = getPathUnlocked(file);
  if (!full.empty() && full.back() != L'\\') {
    full.push_back(L'\\');
  }
  full.append(file.name);
  return full;
}

std::wstring CFileCollector::getPath(const MftFileInfo &file) const {
  std::shared_lock lock(m_mutex);
  return getPathUnlocked(file);
}

std::wstring CFileCollector::getFullPath(const MftFileInfo &file) const {
  std::shared_lock lock(m_mutex);
  return getFullPathUnlocked(file);
}

DWORD CFileCollector::EnsureFolderPathIdUnlocked(
    wchar_t driveLetter, DWORDLONG folderFrn, DWORDLONG parentFrn,
    const std::wstring &folderName) {
  uint64_t folderKey = MakeVolumeFrnKey(driveLetter, folderFrn);
  auto it = _folderFrnToPathId.find(folderKey);
  if (it != _folderFrnToPathId.end()) {
    return it->second;
  }

  std::wstring relPath;
  uint64_t parentKey = MakeVolumeFrnKey(driveLetter, parentFrn);
  auto parentIt = _folderFrnToPathId.find(parentKey);
  if (parentIt != _folderFrnToPathId.end() && parentIt->second < _paths.size()) {
    relPath = _paths[parentIt->second];
  }
  relPath.push_back(L'\\');
  relPath.append(folderName);

  if (_paths.empty()) {
    _paths.push_back(L"");
  }
  DWORD newId = static_cast<DWORD>(_paths.size());
  _paths.push_back(std::move(relPath));
  _folderFrnToPathId[folderKey] = newId;
  return newId;
}

void CFileCollector::UpdateSubfolderPathsUnlocked(
    wchar_t driveLetter, const std::wstring &oldRelPath,
    const std::wstring &newRelPath) {
  if (oldRelPath.empty() || oldRelPath == newRelPath)
    return;

  std::wstring oldPrefix = oldRelPath + L"\\";
  uint64_t drivePrefix = MakeVolumeFrnKey(driveLetter, 0);
  uint64_t driveMask = 0xFFFF000000000000ULL;

  for (const auto &[key, pathId] : _folderFrnToPathId) {
    if ((key & driveMask) != drivePrefix)
      continue;
    if (pathId >= _paths.size())
      continue;

    std::wstring &cur = _paths[pathId];
    if (cur.length() == oldRelPath.length() &&
        ::CompareStringOrdinal(cur.c_str(), static_cast<int>(cur.length()),
                               oldRelPath.c_str(),
                               static_cast<int>(oldRelPath.length()),
                               TRUE) == CSTR_EQUAL) {
      cur = newRelPath;
    } else if (cur.length() > oldPrefix.length() &&
               ::CompareStringOrdinal(cur.c_str(),
                                      static_cast<int>(oldPrefix.length()),
                                      oldPrefix.c_str(),
                                      static_cast<int>(oldPrefix.length()),
                                      TRUE) == CSTR_EQUAL) {
      cur = newRelPath + cur.substr(oldRelPath.length());
    }
  }
}

void CFileCollector::RemoveSubtreeUnlocked(wchar_t driveLetter,
                                           const std::wstring &folderRelPath) {
  if (folderRelPath.empty())
    return;

  std::wstring prefix = folderRelPath + L"\\";
  std::unordered_set<DWORD> removedPathIds;
  uint64_t drivePrefix = MakeVolumeFrnKey(driveLetter, 0);
  uint64_t driveMask = 0xFFFF000000000000ULL;

  for (auto it = _folderFrnToPathId.begin(); it != _folderFrnToPathId.end();) {
    if ((it->first & driveMask) == drivePrefix && it->second < _paths.size()) {
      const std::wstring &cur = _paths[it->second];
      bool isSame =
          (cur.length() == folderRelPath.length() &&
           ::CompareStringOrdinal(cur.c_str(), static_cast<int>(cur.length()),
                                  folderRelPath.c_str(),
                                  static_cast<int>(folderRelPath.length()),
                                  TRUE) == CSTR_EQUAL);
      bool isChild =
          (cur.length() > prefix.length() &&
           ::CompareStringOrdinal(cur.c_str(), static_cast<int>(prefix.length()),
                                  prefix.c_str(),
                                  static_cast<int>(prefix.length()),
                                  TRUE) == CSTR_EQUAL);
      if (isSame || isChild) {
        removedPathIds.insert(it->second);
        it = _folderFrnToPathId.erase(it);
        continue;
      }
    }
    ++it;
  }

  if (removedPathIds.empty())
    return;

  size_t i = 0;
  while (i < _fileList.size()) {
    if (_fileList[i].driveLetter == driveLetter &&
        removedPathIds.count(_fileList[i].pathId) > 0) {
      uint64_t k =
          MakeVolumeFrnKey(_fileList[i].driveLetter, _fileList[i].fileId);
      RemoveByKeyUnlocked(k);
    } else {
      ++i;
    }
  }
}

void CFileCollector::RemoveAtIndexUnlocked(size_t idx) {
  if (idx >= _fileList.size())
    return;

  if (_fileList[idx].fileId != 0) {
    uint64_t key =
        MakeVolumeFrnKey(_fileList[idx].driveLetter, _fileList[idx].fileId);
    _frnToIndex.erase(key);
    _folderFrnToPathId.erase(key);
  } else {
    _pathToIndex.erase(NormalizePathKey(getFullPathUnlocked(_fileList[idx])));
  }

  size_t lastIdx = _fileList.size() - 1;
  if (idx != lastIdx) {
    _fileList[idx] = std::move(_fileList[lastIdx]);
    if (_fileList[idx].fileId != 0) {
      uint64_t movedKey =
          MakeVolumeFrnKey(_fileList[idx].driveLetter, _fileList[idx].fileId);
      _frnToIndex[movedKey] = idx;
    } else {
      _pathToIndex[NormalizePathKey(getFullPathUnlocked(_fileList[idx]))] = idx;
    }
  }
  _fileList.pop_back();
  count = _fileList.size();
}

void CFileCollector::RemoveByKeyUnlocked(uint64_t key) {
  auto it = _frnToIndex.find(key);
  if (it == _frnToIndex.end())
    return;

  RemoveAtIndexUnlocked(it->second);
}

bool CFileCollector::apply_path_added(const std::wstring &fullPath) {
  wchar_t driveLetter = 0;
  std::wstring relDir, name;
  if (!SplitFullPath(fullPath, driveLetter, relDir, name))
    return false;
  if (name.empty() || name[0] == L'$')
    return false;
  if (isUsnMonitored(driveLetter))
    return false;

  WIN32_FILE_ATTRIBUTE_DATA fad = {};
  if (!::GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &fad))
    return false;

  const bool bDir =
      (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

  std::unique_lock lock(m_mutex);
  DWORD pathId = EnsurePathIdUnlocked(driveLetter, relDir);

  MftFileInfo info;
  info.name = name;
  info.fileId = 0;
  info.parentFileId = 0;
  info.fileSize =
      bDir ? 0
           : ((static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
              fad.nFileSizeLow);
  info.attributes = fad.dwFileAttributes;
  info.type = bDir ? FileType::Folder : FileType::NormalFile;
  info.driveLetter = driveLetter;
  info.lastWriteTime = fad.ftLastWriteTime;
  info.pathId = pathId;

  std::wstring key = NormalizePathKey(fullPath);
  auto it = _pathToIndex.find(key);
  if (it != _pathToIndex.end()) {
    if (!bDir) {
      ULONGLONG oldSz = _fileList[it->second].fileSize;
      ULONGLONG newSz = info.fileSize;
      if (newSz != oldSz) {
        AdjustAncestorFolderSizesUnlocked(
            fullPath,
            static_cast<LONGLONG>(newSz) - static_cast<LONGLONG>(oldSz),
            static_cast<LONGLONG>(ComputeSizeOnDisk(newSz)) -
                static_cast<LONGLONG>(ComputeSizeOnDisk(oldSz)),
            false);
      }
    }
    _fileList[it->second] = std::move(info);
  } else {
    if (bDir) {
      _folderSizes.emplace(key, FolderSizeInfo{});
    } else {
      AdjustAncestorFolderSizesUnlocked(
          fullPath, static_cast<LONGLONG>(info.fileSize),
          static_cast<LONGLONG>(ComputeSizeOnDisk(info.fileSize)), false);
    }
    size_t newIdx = _fileList.size();
    _fileList.push_back(std::move(info));
    _pathToIndex[std::move(key)] = newIdx;
    count = _fileList.size();
  }

  if (bDir && ifNotJunctionPoint(fad.dwFileAttributes)) {
    ScanSubtreeFastUnlocked(driveLetter, fullPath);
    count = _fileList.size();
  }
  return true;
}

bool CFileCollector::apply_path_removed(const std::wstring &fullPath) {
  wchar_t driveLetter = 0;
  std::wstring relDir, name;
  if (!SplitFullPath(fullPath, driveLetter, relDir, name))
    return false;
  if (isUsnMonitored(driveLetter))
    return false;

  std::wstring key = NormalizePathKey(fullPath);
  std::wstring relFolder = relDir + L"\\" + name;
  std::wstring prefixKey = key + L"\\";

  std::unique_lock lock(m_mutex);
  bool changed = false;

  auto it = _pathToIndex.find(key);
  bool isDir = false;
  ULONGLONG removedFileSize = 0;
  if (it != _pathToIndex.end()) {
    isDir = (_fileList[it->second].type == FileType::Folder);
    removedFileSize = _fileList[it->second].fileSize;
    RemoveAtIndexUnlocked(it->second);
    changed = true;
  }

  if (isDir || _pathToPathId.find(key) != _pathToPathId.end()) {
    RemoveFolderSizeSubtreeUnlocked(fullPath);
    std::unordered_set<DWORD> removedPathIds;
    for (auto pIt = _pathToPathId.begin(); pIt != _pathToPathId.end();) {
      if (pIt->first == key ||
          (pIt->first.size() > prefixKey.size() &&
           pIt->first.compare(0, prefixKey.size(), prefixKey) == 0)) {
        removedPathIds.insert(pIt->second);
        pIt = _pathToPathId.erase(pIt);
      } else {
        ++pIt;
      }
    }

    if (!removedPathIds.empty()) {
      size_t i = 0;
      while (i < _fileList.size()) {
        if (_fileList[i].fileId == 0 &&
            static_cast<wchar_t>(::towupper(_fileList[i].driveLetter)) ==
                driveLetter &&
            removedPathIds.count(_fileList[i].pathId) > 0) {
          RemoveAtIndexUnlocked(i);
          changed = true;
        } else {
          ++i;
        }
      }
    }
  } else if (changed && removedFileSize > 0) {
    AdjustAncestorFolderSizesUnlocked(
        fullPath, -static_cast<LONGLONG>(removedFileSize),
        -static_cast<LONGLONG>(ComputeSizeOnDisk(removedFileSize)), false);
  }

  return changed;
}

bool CFileCollector::apply_path_modified(const std::wstring &fullPath) {
  wchar_t driveLetter = 0;
  std::wstring relDir, name;
  if (!SplitFullPath(fullPath, driveLetter, relDir, name))
    return false;
  if (isUsnMonitored(driveLetter))
    return false;

  WIN32_FILE_ATTRIBUTE_DATA fad = {};
  if (!::GetFileAttributesExW(fullPath.c_str(), GetFileExInfoStandard, &fad))
    return false;

  std::wstring key = NormalizePathKey(fullPath);
  std::unique_lock lock(m_mutex);
  auto it = _pathToIndex.find(key);
  if (it == _pathToIndex.end())
    return false;

  MftFileInfo &info = _fileList[it->second];
  if (info.type == FileType::Folder)
    return false;

  ULONGLONG newSize = (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                      fad.nFileSizeLow;
  if (info.fileSize != newSize ||
      ::CompareFileTime(&info.lastWriteTime, &fad.ftLastWriteTime) != 0 ||
      info.attributes != fad.dwFileAttributes) {
    if (info.fileSize != newSize) {
      ULONGLONG oldSize = info.fileSize;
      AdjustAncestorFolderSizesUnlocked(
          fullPath,
          static_cast<LONGLONG>(newSize) - static_cast<LONGLONG>(oldSize),
          static_cast<LONGLONG>(ComputeSizeOnDisk(newSize)) -
              static_cast<LONGLONG>(ComputeSizeOnDisk(oldSize)),
          false);
    }
    info.fileSize = newSize;
    info.lastWriteTime = fad.ftLastWriteTime;
    info.attributes = fad.dwFileAttributes;
    return true;
  }
  return false;
}

bool CFileCollector::apply_path_renamed(const std::wstring &oldFullPath,
                                        const std::wstring &newFullPath) {
  wchar_t oldDrive = 0, newDrive = 0;
  std::wstring oldRelDir, oldName, newRelDir, newName;
  if (!SplitFullPath(oldFullPath, oldDrive, oldRelDir, oldName) ||
      !SplitFullPath(newFullPath, newDrive, newRelDir, newName)) {
    return false;
  }
  if (isUsnMonitored(newDrive))
    return false;

  std::wstring oldKey = NormalizePathKey(oldFullPath);
  std::wstring newKey = NormalizePathKey(newFullPath);

  std::unique_lock lock(m_mutex);
  auto it = _pathToIndex.find(oldKey);
  if (it == _pathToIndex.end()) {
    lock.unlock();
    return apply_path_added(newFullPath);
  }

  size_t idx = it->second;
  MftFileInfo &info = _fileList[idx];
  const bool isDir = (info.type == FileType::Folder);
  const DWORD oldPathId = info.pathId;
  const ULONGLONG fileSz = info.fileSize;

  DWORD newPathId = EnsurePathIdUnlocked(newDrive, newRelDir);
  const bool parentChanged = (oldDrive != newDrive || oldPathId != newPathId);
  _pathToIndex.erase(it);
  info.driveLetter = newDrive;
  info.name = newName;
  info.pathId = newPathId;
  _pathToIndex[newKey] = idx;

  if (isDir) {
    RenameFolderSizeSubtreeUnlocked(oldFullPath, newFullPath, parentChanged);
    std::wstring oldRelFolder = oldRelDir + L"\\" + oldName;
    std::wstring newRelFolder = newRelDir + L"\\" + newName;
    std::wstring oldPrefixKey = oldKey + L"\\";
    std::unordered_set<DWORD> updatedPathIds;
    std::vector<std::pair<std::wstring, DWORD>> reinsert;

    for (auto pIt = _pathToPathId.begin(); pIt != _pathToPathId.end();) {
      DWORD pid = pIt->second;
      if (pIt->first == oldKey) {
        if (pid < _paths.size()) {
          _paths[pid] = newRelFolder;
        }
        updatedPathIds.insert(pid);
        reinsert.emplace_back(newKey, pid);
        pIt = _pathToPathId.erase(pIt);
      } else if (pIt->first.size() > oldPrefixKey.size() &&
                 pIt->first.compare(0, oldPrefixKey.size(), oldPrefixKey) ==
                     0) {
        if (pid < _paths.size() &&
            _paths[pid].size() >= oldRelFolder.size()) {
          _paths[pid] = newRelFolder + _paths[pid].substr(oldRelFolder.size());
        }
        std::wstring updatedKey = newKey + pIt->first.substr(oldKey.size());
        updatedPathIds.insert(pid);
        reinsert.emplace_back(std::move(updatedKey), pid);
        pIt = _pathToPathId.erase(pIt);
      } else {
        ++pIt;
      }
    }

    for (auto &kv : reinsert) {
      _pathToPathId[std::move(kv.first)] = kv.second;
    }

    if (!updatedPathIds.empty()) {
      for (auto pIt = _pathToIndex.begin(); pIt != _pathToIndex.end();) {
        if (pIt->first.size() > oldPrefixKey.size() &&
            pIt->first.compare(0, oldPrefixKey.size(), oldPrefixKey) == 0) {
          pIt = _pathToIndex.erase(pIt);
        } else {
          ++pIt;
        }
      }
      for (size_t i = 0; i < _fileList.size(); ++i) {
        if (_fileList[i].fileId == 0 &&
            updatedPathIds.count(_fileList[i].pathId) > 0) {
          _pathToIndex[NormalizePathKey(getFullPathUnlocked(_fileList[i]))] = i;
        }
      }
    }
  } else if (parentChanged && fileSz > 0) {
    ULONGLONG szDisk = ComputeSizeOnDisk(fileSz);
    AdjustAncestorFolderSizesUnlocked(oldFullPath,
                                      -static_cast<LONGLONG>(fileSz),
                                      -static_cast<LONGLONG>(szDisk), false);
    AdjustAncestorFolderSizesUnlocked(newFullPath,
                                      static_cast<LONGLONG>(fileSz),
                                      static_cast<LONGLONG>(szDisk), false);
  }

  return true;
}

size_t CFileCollector::poll_usn_changes(
    const std::wstring &activeQuery, SearchCategory activeCategory,
    bool &outAffectsQuery, std::vector<FsChangeEvent> *pOutFsChanges) {
  outAffectsQuery = false;

  struct UsnEvent {
    wchar_t driveLetter;
    DWORDLONG frn;
    DWORDLONG parentFrn;
    DWORD reason;
    DWORD fileAttrs;
    FILETIME timestamp;
    std::wstring name;
  };

  // Pre-parse active query so we can tell if any change affects the UI
  const SearchQuery parsedActiveQuery(activeQuery);
  const bool hasActiveFilter =
      !parsedActiveQuery.empty() || activeCategory != SearchCategory::Everything;

  auto matchesActive = [&](const MftFileInfo &info) -> bool {
    if (!hasActiveFilter)
      return false;
    if (!MatchesCategory(info, activeCategory))
      return false;
    return parsedActiveQuery.matches(info.name);
  };

  // Snapshot journal descriptors under shared lock so I/O runs lock-free
  std::vector<VolumeJournalState> journalsCopy;
  {
    std::shared_lock lock(m_mutex);
    journalsCopy = _journals;
  }

  if (journalsCopy.empty())
    return 0;

  constexpr DWORD kReasonMask =
      USN_REASON_FILE_CREATE | USN_REASON_FILE_DELETE |
      USN_REASON_RENAME_NEW_NAME | USN_REASON_DATA_EXTEND |
      USN_REASON_DATA_TRUNCATION | USN_REASON_DATA_OVERWRITE |
      USN_REASON_BASIC_INFO_CHANGE | USN_REASON_CLOSE;

  std::vector<UsnEvent> events;
  std::vector<BYTE> buffer(64 * 1024);
  bool anyJournalMoved = false;

  for (auto &j : journalsCopy) {
    wchar_t volumePath[] = L"\\\\.\\C:";
    volumePath[4] = j.driveLetter;

    HANDLE hVolume =
        ::CreateFileW(volumePath, GENERIC_READ,
                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                      NULL, OPEN_EXISTING, 0, NULL);
    if (hVolume == INVALID_HANDLE_VALUE)
      continue;

    for (int page = 0; page < 16; ++page) {
      READ_USN_JOURNAL_DATA_V0 readData = {};
      readData.StartUsn = j.nextUsn;
      readData.ReasonMask = kReasonMask;
      readData.ReturnOnlyOnClose = FALSE;
      readData.Timeout = 0;
      readData.BytesToWaitFor = 0;
      readData.UsnJournalID = j.journalId;

      DWORD bytesReturned = 0;
      if (!::DeviceIoControl(hVolume, FSCTL_READ_USN_JOURNAL, &readData,
                             sizeof(readData), buffer.data(),
                             static_cast<DWORD>(buffer.size()), &bytesReturned,
                             NULL)) {
        break;
      }

      if (bytesReturned <= sizeof(USN)) {
        break;
      }

      USN nextUsn = *reinterpret_cast<const USN *>(buffer.data());
      if (nextUsn == j.nextUsn) {
        break;
      }
      j.nextUsn = nextUsn;
      anyJournalMoved = true;

      DWORD offset = sizeof(USN);
      while (offset + sizeof(USN_RECORD_V2) <= bytesReturned) {
        const USN_RECORD_V2 *pRec =
            reinterpret_cast<const USN_RECORD_V2 *>(buffer.data() + offset);
        if (pRec->RecordLength == 0 ||
            offset + pRec->RecordLength > bytesReturned)
          break;

        if (pRec->MajorVersion == 2 && pRec->FileNameLength > 0) {
          const wchar_t *pName = reinterpret_cast<const wchar_t *>(
              reinterpret_cast<const BYTE *>(pRec) + pRec->FileNameOffset);
          size_t nameChars = pRec->FileNameLength / sizeof(wchar_t);
          if (nameChars > 0) {
            UsnEvent ev;
            ev.driveLetter = j.driveLetter;
            ev.frn = pRec->FileReferenceNumber;
            ev.parentFrn = pRec->ParentFileReferenceNumber;
            ev.reason = pRec->Reason;
            ev.fileAttrs = pRec->FileAttributes;
            ev.timestamp.dwLowDateTime =
                static_cast<DWORD>(pRec->TimeStamp.QuadPart & 0xFFFFFFFF);
            ev.timestamp.dwHighDateTime =
                static_cast<DWORD>(pRec->TimeStamp.QuadPart >> 32);
            ev.name.assign(pName, nameChars);
            events.push_back(std::move(ev));
          }
        }

        offset += pRec->RecordLength;
      }
    }

    ::CloseHandle(hVolume);
  }

  if (events.empty() && !anyJournalMoved) {
    return 0;
  }

  size_t applied = 0;
  std::unique_lock lock(m_mutex);

  // Update persisted journal cursors
  for (size_t i = 0; i < journalsCopy.size() && i < _journals.size(); ++i) {
    if (_journals[i].driveLetter == journalsCopy[i].driveLetter) {
      _journals[i].nextUsn = journalsCopy[i].nextUsn;
    }
  }

  for (const auto &ev : events) {
    uint64_t key = MakeVolumeFrnKey(ev.driveLetter, ev.frn);
    bool isDir = (ev.fileAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

    if (ev.reason & USN_REASON_FILE_DELETE) {
      auto it = _frnToIndex.find(key);
      if (it != _frnToIndex.end()) {
        std::wstring deletedFull = getFullPathUnlocked(_fileList[it->second]);
        ULONGLONG deletedSize = _fileList[it->second].fileSize;
        bool wasDir = (_fileList[it->second].type == FileType::Folder) || isDir;
        if (matchesActive(_fileList[it->second])) {
          outAffectsQuery = true;
        }
        std::wstring deletedDirRelPath;
        if (wasDir) {
          auto fIt = _folderFrnToPathId.find(key);
          if (fIt != _folderFrnToPathId.end() && fIt->second < _paths.size()) {
            deletedDirRelPath = _paths[fIt->second];
          }
        }
        RemoveByKeyUnlocked(key);
        if (wasDir) {
          RemoveFolderSizeSubtreeUnlocked(deletedFull);
          if (!deletedDirRelPath.empty()) {
            RemoveSubtreeUnlocked(ev.driveLetter, deletedDirRelPath);
            if (hasActiveFilter)
              outAffectsQuery = true;
          }
        } else if (deletedSize > 0) {
          AdjustAncestorFolderSizesUnlocked(
              deletedFull, -static_cast<LONGLONG>(deletedSize),
              -static_cast<LONGLONG>(ComputeSizeOnDisk(deletedSize)), false);
        }
        if (pOutFsChanges && !deletedFull.empty()) {
          pOutFsChanges->push_back(
              {FsChangeEvent::Type::Removed, std::move(deletedFull), {}});
        }
        applied++;
      }
      continue;
    }

    if (ev.reason & (USN_REASON_FILE_CREATE | USN_REASON_RENAME_NEW_NAME)) {
      DWORD parentPathId = 0;
      DWORDLONG cleanParentFrn = GetMftRecordIndex(ev.parentFrn);
      uint64_t parentKey = MakeVolumeFrnKey(ev.driveLetter, ev.parentFrn);
      auto pIt = _folderFrnToPathId.find(parentKey);
      if (pIt != _folderFrnToPathId.end()) {
        parentPathId = pIt->second;
      }

      // Files renamed/moved into $Recycle.Bin (name starts with '$' or parent
      // is an unindexed system/recycle folder) should be removed from the index
      bool isSystemOrRecycled =
          ev.name.empty() || ev.name[0] == L'$' ||
          (cleanParentFrn != 5 && cleanParentFrn != 0 && parentPathId == 0);

      if (isSystemOrRecycled) {
        auto it = _frnToIndex.find(key);
        if (it != _frnToIndex.end()) {
          std::wstring removedFull = getFullPathUnlocked(_fileList[it->second]);
          ULONGLONG removedSize = _fileList[it->second].fileSize;
          bool wasDir = (_fileList[it->second].type == FileType::Folder) || isDir;
          if (matchesActive(_fileList[it->second])) {
            outAffectsQuery = true;
          }
          std::wstring removedDirRelPath;
          if (wasDir) {
            auto fIt = _folderFrnToPathId.find(key);
            if (fIt != _folderFrnToPathId.end() &&
                fIt->second < _paths.size()) {
              removedDirRelPath = _paths[fIt->second];
            }
          }
          RemoveByKeyUnlocked(key);
          if (wasDir) {
            RemoveFolderSizeSubtreeUnlocked(removedFull);
            if (!removedDirRelPath.empty()) {
              RemoveSubtreeUnlocked(ev.driveLetter, removedDirRelPath);
              if (hasActiveFilter)
                outAffectsQuery = true;
            }
          } else if (removedSize > 0) {
            AdjustAncestorFolderSizesUnlocked(
                removedFull, -static_cast<LONGLONG>(removedSize),
                -static_cast<LONGLONG>(ComputeSizeOnDisk(removedSize)), false);
          }
          if (pOutFsChanges && !removedFull.empty()) {
            pOutFsChanges->push_back(
                {FsChangeEvent::Type::Removed, std::move(removedFull), {}});
          }
          applied++;
        }
        continue;
      }

      auto it = _frnToIndex.find(key);
      if (it != _frnToIndex.end()) {
        MftFileInfo &info = _fileList[it->second];
        std::wstring oldFull = getFullPathUnlocked(info);
        DWORD oldPathId = info.pathId;
        ULONGLONG oldSize = info.fileSize;
        if (matchesActive(info)) {
          outAffectsQuery = true;
        }

        std::wstring oldFolderRelPath;
        if (isDir) {
          auto fIt = _folderFrnToPathId.find(key);
          if (fIt != _folderFrnToPathId.end() && fIt->second < _paths.size()) {
            oldFolderRelPath = _paths[fIt->second];
          }
        }

        info.name = ev.name;
        info.parentFileId = cleanParentFrn;
        info.pathId = parentPathId;
        info.attributes = ev.fileAttrs;
        info.type = isDir ? FileType::Folder : FileType::NormalFile;
        info.lastWriteTime = ev.timestamp;

        std::wstring newFull = getFullPathUnlocked(info);

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          if (::GetFileAttributesExW(newFull.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            info.fileSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            info.lastWriteTime = fad.ftLastWriteTime;
          }
        }

        if (matchesActive(info)) {
          outAffectsQuery = true;
        }

        if (isDir) {
          RenameFolderSizeSubtreeUnlocked(oldFull, newFull,
                                          oldPathId != parentPathId);
          std::wstring newRelPath;
          if (parentPathId < _paths.size() && !_paths[parentPathId].empty()) {
            newRelPath = _paths[parentPathId];
          }
          newRelPath.push_back(L'\\');
          newRelPath.append(ev.name);

          if (!oldFolderRelPath.empty()) {
            UpdateSubfolderPathsUnlocked(ev.driveLetter, oldFolderRelPath,
                                         newRelPath);
            if (hasActiveFilter)
              outAffectsQuery = true;
          } else {
            EnsureFolderPathIdUnlocked(ev.driveLetter, ev.frn, ev.parentFrn,
                                       ev.name);
          }
        } else {
          if (oldPathId != parentPathId) {
            if (oldSize > 0) {
              AdjustAncestorFolderSizesUnlocked(
                  oldFull, -static_cast<LONGLONG>(oldSize),
                  -static_cast<LONGLONG>(ComputeSizeOnDisk(oldSize)), false);
            }
            if (info.fileSize > 0) {
              AdjustAncestorFolderSizesUnlocked(
                  newFull, static_cast<LONGLONG>(info.fileSize),
                  static_cast<LONGLONG>(ComputeSizeOnDisk(info.fileSize)),
                  false);
            }
          } else if (info.fileSize != oldSize) {
            AdjustAncestorFolderSizesUnlocked(
                newFull,
                static_cast<LONGLONG>(info.fileSize) -
                    static_cast<LONGLONG>(oldSize),
                static_cast<LONGLONG>(ComputeSizeOnDisk(info.fileSize)) -
                    static_cast<LONGLONG>(ComputeSizeOnDisk(oldSize)),
                false);
          }
        }

        if (pOutFsChanges && !newFull.empty()) {
          if (!oldFull.empty() && oldFull != newFull) {
            if (oldPathId == parentPathId) {
              pOutFsChanges->push_back({FsChangeEvent::Type::Renamed,
                                        std::move(oldFull),
                                        std::move(newFull)});
            } else {
              pOutFsChanges->push_back(
                  {FsChangeEvent::Type::Removed, std::move(oldFull), {}});
              pOutFsChanges->push_back(
                  {FsChangeEvent::Type::Added, std::move(newFull), {}});
            }
          } else {
            pOutFsChanges->push_back(
                {FsChangeEvent::Type::Modified, std::move(newFull), {}});
          }
        }
        applied++;
      } else {
        MftFileInfo info;
        info.name = ev.name;
        info.fileId = ev.frn;
        info.parentFileId = cleanParentFrn;
        info.fileSize = 0;
        info.attributes = ev.fileAttrs;
        info.type = isDir ? FileType::Folder : FileType::NormalFile;
        info.driveLetter = ev.driveLetter;
        info.lastWriteTime = ev.timestamp;
        info.pathId = parentPathId;

        std::wstring addedFull = getFullPathUnlocked(info);

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          if (::GetFileAttributesExW(addedFull.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            info.fileSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            info.lastWriteTime = fad.ftLastWriteTime;
          }
          if (info.fileSize > 0) {
            AdjustAncestorFolderSizesUnlocked(
                addedFull, static_cast<LONGLONG>(info.fileSize),
                static_cast<LONGLONG>(ComputeSizeOnDisk(info.fileSize)), false);
          }
        } else {
          _folderSizes.emplace(NormalizePathKey(addedFull), FolderSizeInfo{});
          EnsureFolderPathIdUnlocked(ev.driveLetter, ev.frn, ev.parentFrn,
                                     ev.name);
        }

        if (matchesActive(info)) {
          outAffectsQuery = true;
        }

        size_t newIdx = _fileList.size();
        _fileList.push_back(std::move(info));
        _frnToIndex[key] = newIdx;
        count = _fileList.size();
        if (pOutFsChanges && !addedFull.empty()) {
          pOutFsChanges->push_back(
              {FsChangeEvent::Type::Added, std::move(addedFull), {}});
        }
        applied++;
      }
      continue;
    }

    if (ev.reason &
        (USN_REASON_CLOSE | USN_REASON_DATA_EXTEND |
         USN_REASON_DATA_TRUNCATION | USN_REASON_DATA_OVERWRITE |
         USN_REASON_BASIC_INFO_CHANGE)) {
      auto it = _frnToIndex.find(key);
      if (it != _frnToIndex.end()) {
        MftFileInfo &info = _fileList[it->second];
        if (info.type != FileType::Folder) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          std::wstring full = getFullPathUnlocked(info);
          if (::GetFileAttributesExW(full.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            ULONGLONG newSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            if (info.fileSize != newSize ||
                ::CompareFileTime(&info.lastWriteTime, &fad.ftLastWriteTime) !=
                    0) {
              if (info.fileSize != newSize) {
                ULONGLONG oldSize = info.fileSize;
                AdjustAncestorFolderSizesUnlocked(
                    full,
                    static_cast<LONGLONG>(newSize) -
                        static_cast<LONGLONG>(oldSize),
                    static_cast<LONGLONG>(ComputeSizeOnDisk(newSize)) -
                        static_cast<LONGLONG>(ComputeSizeOnDisk(oldSize)),
                    false);
              }
              info.fileSize = newSize;
              info.lastWriteTime = fad.ftLastWriteTime;
              if (matchesActive(info)) {
                outAffectsQuery = true;
              }
              if (pOutFsChanges && !full.empty()) {
                pOutFsChanges->push_back(
                    {FsChangeEvent::Type::Modified, std::move(full), {}});
              }
              applied++;
            }
          }
        }
      }
    }
  }

  return applied;
}
