#include "stdafx.h"
#include "FileCollector.h"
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

bool ContainsCaseInsensitive(std::wstring_view name,
                             std::wstring_view query) noexcept {
  if (query.empty())
    return true;
  if (name.length() < query.length())
    return false;

  const size_t maxOffset = name.length() - query.length();

  for (size_t i = 0; i <= maxOffset; ++i) {
    if (::CompareStringOrdinal(
            name.data() + i, static_cast<int>(query.length()), query.data(),
            static_cast<int>(query.length()), TRUE) == CSTR_EQUAL) {
      return true;
    }
  }

  return false;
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
  _journals.clear();
  count = 0;
  m_indexedDrives = 0;
  m_failedDrives = 0;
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
          m_indexedDrives++;
        } else {
          m_failedDrives++;
        }
      }
    }
    dwMask <<= 1;
  }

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

  const std::wstring_view query = searchPattern ? std::wstring_view(searchPattern)
                                                : std::wstring_view();
  std::vector<std::wstring_view> terms;
  size_t start = 0;
  while (start < query.length()) {
    while (start < query.length() &&
           (query[start] == L' ' || query[start] == L'\t')) {
      ++start;
    }
    if (start >= query.length())
      break;

    size_t end = start;
    while (end < query.length() && query[end] != L' ' && query[end] != L'\t') {
      ++end;
    }

    terms.emplace_back(query.substr(start, end - start));
    start = end;
  }

  if (terms.empty() && category == SearchCategory::Everything)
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

  auto runChunk = [this, &terms, category, chunkSize, totalFiles,
                   &threadResults, isCanceled](unsigned int t) {
    const size_t startIdx = static_cast<size_t>(t) * chunkSize;
    if (startIdx >= totalFiles)
      return;
    const size_t endIdx = (std::min)(startIdx + chunkSize, totalFiles);

    auto &localList = threadResults[t];
    localList.reserve(2048);

    const MftFileInfo *pData = _fileList.data();

    if (terms.empty()) {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        if (MatchesCategory(pData[i], category)) {
          localList.push_back(pData[i]);
        }
      }
    } else if (terms.size() == 1) {
      const std::wstring_view singleTerm = terms[0];
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        if (MatchesCategory(pData[i], category) &&
            ContainsCaseInsensitive(pData[i].name, singleTerm)) {
          localList.push_back(pData[i]);
        }
      }
    } else {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        if (!MatchesCategory(pData[i], category))
          continue;
        bool matchesAll = true;
        for (const auto &term : terms) {
          if (!ContainsCaseInsensitive(pData[i].name, term)) {
            matchesAll = false;
            break;
          }
        }
        if (matchesAll) {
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

void CFileCollector::RemoveByKeyUnlocked(uint64_t key) {
  auto it = _frnToIndex.find(key);
  if (it == _frnToIndex.end())
    return;

  size_t idx = it->second;
  size_t lastIdx = _fileList.size() - 1;
  if (idx != lastIdx) {
    _fileList[idx] = std::move(_fileList[lastIdx]);
    uint64_t movedKey =
        MakeVolumeFrnKey(_fileList[idx].driveLetter, _fileList[idx].fileId);
    _frnToIndex[movedKey] = idx;
  }
  _fileList.pop_back();
  _frnToIndex.erase(it);
  _folderFrnToPathId.erase(key);
  count = _fileList.size();
}

size_t CFileCollector::poll_usn_changes(const std::wstring &activeQuery,
                                        SearchCategory activeCategory,
                                        bool &outAffectsQuery) {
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

  // Pre-parse active query terms so we can tell if any change affects the UI
  std::vector<std::wstring_view> activeTerms;
  {
    std::wstring_view q(activeQuery);
    size_t start = 0;
    while (start < q.length()) {
      while (start < q.length() && (q[start] == L' ' || q[start] == L'\t'))
        ++start;
      if (start >= q.length())
        break;
      size_t end = start;
      while (end < q.length() && q[end] != L' ' && q[end] != L'\t')
        ++end;
      activeTerms.emplace_back(q.substr(start, end - start));
      start = end;
    }
  }

  const bool hasActiveFilter =
      !activeTerms.empty() || activeCategory != SearchCategory::Everything;

  auto matchesActive = [&](const MftFileInfo &info) -> bool {
    if (!hasActiveFilter)
      return false;
    if (!MatchesCategory(info, activeCategory))
      return false;
    for (const auto &term : activeTerms) {
      if (!ContainsCaseInsensitive(info.name, term))
        return false;
    }
    return true;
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
        if (matchesActive(_fileList[it->second])) {
          outAffectsQuery = true;
        }
        std::wstring deletedDirRelPath;
        if (isDir) {
          auto fIt = _folderFrnToPathId.find(key);
          if (fIt != _folderFrnToPathId.end() && fIt->second < _paths.size()) {
            deletedDirRelPath = _paths[fIt->second];
          }
        }
        RemoveByKeyUnlocked(key);
        if (!deletedDirRelPath.empty()) {
          RemoveSubtreeUnlocked(ev.driveLetter, deletedDirRelPath);
          if (hasActiveFilter)
            outAffectsQuery = true;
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
          if (matchesActive(_fileList[it->second])) {
            outAffectsQuery = true;
          }
          std::wstring removedDirRelPath;
          if (isDir) {
            auto fIt = _folderFrnToPathId.find(key);
            if (fIt != _folderFrnToPathId.end() &&
                fIt->second < _paths.size()) {
              removedDirRelPath = _paths[fIt->second];
            }
          }
          RemoveByKeyUnlocked(key);
          if (!removedDirRelPath.empty()) {
            RemoveSubtreeUnlocked(ev.driveLetter, removedDirRelPath);
            if (hasActiveFilter)
              outAffectsQuery = true;
          }
          applied++;
        }
        continue;
      }

      auto it = _frnToIndex.find(key);
      if (it != _frnToIndex.end()) {
        MftFileInfo &info = _fileList[it->second];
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

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          std::wstring full = getFullPathUnlocked(info);
          if (::GetFileAttributesExW(full.c_str(), GetFileExInfoStandard,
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

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          std::wstring full = getFullPathUnlocked(info);
          if (::GetFileAttributesExW(full.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            info.fileSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            info.lastWriteTime = fad.ftLastWriteTime;
          }
        } else {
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
              info.fileSize = newSize;
              info.lastWriteTime = fad.ftLastWriteTime;
              if (matchesActive(info)) {
                outAffectsQuery = true;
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
