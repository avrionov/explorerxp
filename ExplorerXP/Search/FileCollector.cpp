#include "stdafx.h"
#include "FileCollector.h"
#include "SearchQuery.h"
#include "globals.h"
#include "InOut.h"
#include "tchar.h"
#include <Shlwapi.h>

#include <algorithm>
#include <condition_variable>
#include <cstring>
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

inline DWORDLONG GetMftRecordIndex(DWORDLONG frn) noexcept {
  return frn & 0x0000FFFFFFFFFFFFULL;
}

inline uint64_t FileTimeToU64(const FILETIME &ft) noexcept {
  return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

inline FILETIME U64ToFileTime(uint64_t v) noexcept {
  FILETIME ft;
  ft.dwLowDateTime = static_cast<DWORD>(v & 0xFFFFFFFFULL);
  ft.dwHighDateTime = static_cast<DWORD>(v >> 32);
  return ft;
}

inline ULONGLONG ComputeSizeOnDisk(ULONGLONG size) noexcept {
  return (size == 0) ? 0ULL : (((size + 4095ULL) / 4096ULL) * 4096ULL);
}

inline void ApplySignedDelta(ULONGLONG &target, int64_t delta) noexcept {
  if (delta >= 0) {
    target += static_cast<ULONGLONG>(delta);
  } else {
    ULONGLONG mag = static_cast<ULONGLONG>(-(delta + 1)) + 1ULL;
    target = (target > mag) ? (target - mag) : 0ULL;
  }
}

inline bool AsciiEqIgnoreCase(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    unsigned char ca = static_cast<unsigned char>(a[i]);
    unsigned char cb = static_cast<unsigned char>(b[i]);
    if (ca >= 'A' && ca <= 'Z')
      ca = static_cast<unsigned char>(ca + ('a' - 'A'));
    if (cb >= 'A' && cb <= 'Z')
      cb = static_cast<unsigned char>(cb + ('a' - 'A'));
    if (ca != cb)
      return false;
  }
  return true;
}

bool ExtensionInListUtf8(std::string_view ext,
                         std::initializer_list<std::string_view> list) noexcept {
  for (std::string_view candidate : list) {
    if (AsciiEqIgnoreCase(ext, candidate))
      return true;
  }
  return false;
}

bool MatchesCategoryUtf8(FileType type, std::string_view utf8Name,
                         SearchCategory category) noexcept {
  if (category == SearchCategory::Everything)
    return true;

  if (category == SearchCategory::Folders)
    return type == FileType::Folder;

  if (type == FileType::Folder)
    return false;

  const size_t dotPos = utf8Name.rfind('.');
  if (dotPos == std::string_view::npos || dotPos + 1 >= utf8Name.size())
    return false;

  const std::string_view ext = utf8Name.substr(dotPos + 1);

  switch (category) {
    case SearchCategory::Video:
      return ExtensionInListUtf8(
          ext, {"mp4",  "mkv",  "avi",  "mov",  "wmv",  "flv",
                "webm", "m4v",  "mpg",  "mpeg", "m2ts", "mts",
                "vob",  "3gp"});
    case SearchCategory::Audio:
      return ExtensionInListUtf8(
          ext, {"mp3", "wav",  "flac", "aac", "ogg", "wma",
                "m4a", "opus", "aiff", "mid", "midi"});
    case SearchCategory::Documents:
      return ExtensionInListUtf8(
          ext, {"doc",  "docx", "pdf",  "txt",  "rtf",  "odt",
                "xls",  "xlsx", "ods",  "csv",  "ppt",  "pptx",
                "odp",  "md",   "epub", "xps",  "one",  "pages",
                "numbers", "key"});
    case SearchCategory::Compressed:
      return ExtensionInListUtf8(
          ext, {"zip", "rar", "7z",   "tar", "gz",  "bz2",
                "xz",  "tgz", "cab",  "iso", "lz",  "lzma",
                "zst", "jar", "war",  "apk"});
    case SearchCategory::Executable:
      return ExtensionInListUtf8(
          ext, {"exe", "msi", "bat", "cmd",  "com",  "ps1",
                "vbs", "wsf", "scr", "dll",  "sys",  "cpl",
                "msc", "lnk", "appx", "msix"});
    case SearchCategory::Pictures:
      return ExtensionInListUtf8(
          ext, {"jpg",  "jpeg", "png",  "gif",  "bmp",  "webp",
                "tif",  "tiff", "ico",  "svg",  "heic", "heif",
                "avif", "psd",  "raw",  "cr2",  "nef",  "arw",
                "dng",  "tga",  "jfif"});
    default:
      return true;
  }
}

}  // namespace

// --- Static Helpers ---

uint8_t CFileCollector::DriveLetterToIdx(wchar_t driveLetter) noexcept {
  if (driveLetter >= L'a' && driveLetter <= L'z')
    return static_cast<uint8_t>(driveLetter - L'a');
  if (driveLetter >= L'A' && driveLetter <= L'Z')
    return static_cast<uint8_t>(driveLetter - L'A');
  return 0;
}

wchar_t CFileCollector::DriveIdxToLetter(uint8_t driveIdx) noexcept {
  return static_cast<wchar_t>(L'A' + (driveIdx < 26 ? driveIdx : 0));
}

uint64_t CFileCollector::MakeVolumeFrnKey(wchar_t driveLetter,
                                          DWORDLONG frn) noexcept {
  return MakeVolumeFrnKey(DriveLetterToIdx(driveLetter), frn);
}

uint64_t CFileCollector::MakeVolumeFrnKey(uint8_t driveIdx,
                                          DWORDLONG frn) noexcept {
  return (static_cast<uint64_t>(driveIdx) << 48) | GetMftRecordIndex(frn);
}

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

uint64_t CFileCollector::HashPathLower(std::wstring_view path) noexcept {
  while (path.size() > 3 && path.back() == L'\\') {
    path.remove_suffix(1);
  }
  uint64_t h = 14695981039346656037ULL;
  for (wchar_t ch : path) {
    wchar_t low =
        (ch >= L'A' && ch <= L'Z')
            ? static_cast<wchar_t>(ch + (L'a' - L'A'))
            : (ch < 128
                   ? ch
                   : static_cast<wchar_t>(reinterpret_cast<uintptr_t>(
                         ::CharLowerW(reinterpret_cast<LPWSTR>(
                             static_cast<uintptr_t>(ch))))));
    h ^= static_cast<uint64_t>(static_cast<uint16_t>(low));
    h *= 1099511628211ULL;
  }
  return h;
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

// --- Name Arena & Entry Materialization ---

void CFileCollector::AppendNameUtf8Unlocked(std::wstring_view wname,
                                            uint32_t &outOffset,
                                            uint16_t &outLen) {
  outOffset = static_cast<uint32_t>(_nameArena.size());
  if (wname.empty()) {
    outLen = 0;
    return;
  }

  bool allAscii = true;
  for (wchar_t ch : wname) {
    if (ch >= 0x80) {
      allAscii = false;
      break;
    }
  }
  if (allAscii) {
    const size_t n = (std::min)(wname.size(), static_cast<size_t>(0xFFFF));
    if (n <= 260) {
      char tmp[260];
      for (size_t i = 0; i < n; ++i) {
        tmp[i] = static_cast<char>(wname[i]);
      }
      _nameArena.insert(_nameArena.end(), tmp, tmp + n);
    } else {
      const size_t oldSize = _nameArena.size();
      _nameArena.resize(oldSize + n);
      char *dst = _nameArena.data() + oldSize;
      for (size_t i = 0; i < n; ++i) {
        dst[i] = static_cast<char>(wname[i]);
      }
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
  if (needed > 0xFFFF)
    needed = 0xFFFF;
  const size_t oldSize = _nameArena.size();
  _nameArena.resize(oldSize + static_cast<size_t>(needed));
  ::WideCharToMultiByte(CP_UTF8, 0, wname.data(),
                        static_cast<int>(wname.size()),
                        _nameArena.data() + oldSize, needed, nullptr, nullptr);
  outLen = static_cast<uint16_t>(needed);
}

void CFileCollector::DecodeNameUnlocked(uint32_t offset, uint16_t len,
                                        std::wstring &out) const {
  out.clear();
  if (len == 0 || static_cast<size_t>(offset) + len > _nameArena.size())
    return;
  const char *src = _nameArena.data() + offset;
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

std::string_view CFileCollector::GetNameUtf8ViewUnlocked(
    uint32_t offset, uint16_t len) const noexcept {
  if (len == 0 || static_cast<size_t>(offset) + len > _nameArena.size())
    return {};
  return std::string_view(_nameArena.data() + offset, len);
}

MftFileInfo CFileCollector::MaterializeEntryUnlocked(
    const CompactFileEntry &e) const {
  MftFileInfo info;
  DecodeNameUnlocked(e.nameOffset, e.nameLen, info.name);
  info.fileId = e.fileId;
  info.parentFileId = 0;
  info.fileSize = e.fileSize;
  info.attributes = e.attributes;
  info.type = static_cast<FileType>(e.type);
  info.driveLetter = DriveIdxToLetter(e.driveIdx);
  info.lastWriteTime = U64ToFileTime(e.lastWriteTime);
  info.pathId = e.pathId;
  return info;
}

// --- Folder Path Reconstruction & Lookup ---

void CFileCollector::ReconstructFolderPathUnlocked(uint32_t pathId,
                                                   std::wstring &out) const {
  out.clear();
  if (pathId == 0 || pathId >= _folders.size() || !_folders[pathId].alive)
    return;

  uint32_t chain[64];
  size_t depth = 0;
  uint32_t cur = pathId;
  while (cur != 0 && cur < _folders.size() && _folders[cur].alive &&
         depth < 64) {
    chain[depth++] = cur;
    cur = _folders[cur].parentPathId;
  }

  out.push_back(DriveIdxToLetter(_folders[pathId].driveIdx));
  out.push_back(L':');

  std::wstring seg;
  for (size_t i = depth; i > 0; --i) {
    const auto &node = _folders[chain[i - 1]];
    out.push_back(L'\\');
    DecodeNameUnlocked(node.nameOffset, node.nameLen, seg);
    out.append(seg);
  }
}

std::wstring CFileCollector::GetPathUnlocked(uint8_t driveIdx,
                                             uint32_t pathId) const {
  std::wstring path;
  if (pathId != 0 && pathId < _folders.size() && _folders[pathId].alive) {
    ReconstructFolderPathUnlocked(pathId, path);
    if (!path.empty())
      return path;
  }
  path.push_back(DriveIdxToLetter(driveIdx));
  path.append(L":\\");
  return path;
}

std::wstring CFileCollector::GetFullPathUnlocked(
    const CompactFileEntry &e) const {
  std::wstring full = GetPathUnlocked(e.driveIdx, e.pathId);
  if (!full.empty() && full.back() != L'\\') {
    full.push_back(L'\\');
  }
  std::wstring name;
  DecodeNameUnlocked(e.nameOffset, e.nameLen, name);
  full.append(name);
  return full;
}

std::wstring CFileCollector::getPath(const MftFileInfo &file) const {
  std::shared_lock lock(m_mutex);
  return GetPathUnlocked(DriveLetterToIdx(file.driveLetter), file.pathId);
}

std::wstring CFileCollector::getFullPath(const MftFileInfo &file) const {
  std::shared_lock lock(m_mutex);
  std::wstring full =
      GetPathUnlocked(DriveLetterToIdx(file.driveLetter), file.pathId);
  if (!full.empty() && full.back() != L'\\') {
    full.push_back(L'\\');
  }
  full.append(file.name);
  return full;
}

uint32_t CFileCollector::FindFolderPathIdUnlocked(
    std::wstring_view fullFolderPath) const {
  while (fullFolderPath.size() > 3 && fullFolderPath.back() == L'\\') {
    fullFolderPath.remove_suffix(1);
  }
  if (fullFolderPath.size() <= 3)
    return 0;

  const uint64_t h = HashPathLower(fullFolderPath);
  std::wstring candidate;
  uint32_t foundPid = 0;
  _pathHashToPathId.findMatching(h, [&](uint32_t pid) -> bool {
    if (pid == 0 || pid >= _folders.size() || !_folders[pid].alive)
      return false;
    ReconstructFolderPathUnlocked(pid, candidate);
    if (candidate.size() == fullFolderPath.size() &&
        ::CompareStringOrdinal(candidate.c_str(),
                               static_cast<int>(candidate.size()),
                               fullFolderPath.data(),
                               static_cast<int>(fullFolderPath.size()),
                               TRUE) == CSTR_EQUAL) {
      foundPid = pid;
      return true;
    }
    return false;
  });
  return foundPid;
}

// --- MFT Scanning ---

void CFileCollector::ProcessMftRun(
    HANDLE hVolume, ULONGLONG startLcn, ULONGLONG clusterCount,
    DWORD bytesPerCluster, DWORD bytesPerRecord, wchar_t driveLetter,
    ULONGLONG &currentRecordIndex,
    std::unordered_map<DWORDLONG, FolderNode> &folderMap,
    std::unordered_map<DWORDLONG, ExtRecordMeta> &extMetaMap,
    std::vector<DWORDLONG> &parentFrns) {
  const DWORD recordsPerChunk = 64;
  const DWORD chunkSize = bytesPerRecord * recordsPerChunk;
  std::vector<BYTE> buffer(chunkSize);

  LARGE_INTEGER runByteOffset;
  runByteOffset.QuadPart = startLcn * bytesPerCluster;
  ULONGLONG bytesRemainingInRun = clusterCount * bytesPerCluster;

  if (!::SetFilePointerEx(hVolume, runByteOffset, NULL, FILE_BEGIN))
    return;

  const uint8_t driveIdx = DriveLetterToIdx(driveLetter);

  while (bytesRemainingInRun > 0) {
    DWORD bytesToRead = static_cast<DWORD>(
        (std::min)(static_cast<ULONGLONG>(chunkSize), bytesRemainingInRun));
    DWORD bytesRead = 0;

    if (!::ReadFile(hVolume, buffer.data(), bytesToRead, &bytesRead, NULL) ||
        bytesRead == 0) {
      break;
    }

    DWORD recordsRead = bytesRead / bytesPerRecord;

    for (DWORD i = 0; i < recordsRead; ++i) {
      BYTE *pRecordBytes = &buffer[i * bytesPerRecord];
      FILE_RECORD_HEADER *pHeader =
          reinterpret_cast<FILE_RECORD_HEADER *>(pRecordBytes);

      if (pHeader->Type == 0x454C4946 && (pHeader->Flags & 0x01)) {
        ApplyUsafixup(pRecordBytes, bytesPerRecord);

        CompactFileEntry entry;
        entry.driveIdx = driveIdx;
        entry.fileId =
            currentRecordIndex |
            (static_cast<DWORDLONG>(pHeader->SequenceNumber) << 48);
        entry.fileSize = 0;
        entry.attributes = 0;
        entry.type = static_cast<uint8_t>(FileType::NormalFile);
        entry.lastWriteTime = 0;
        entry.pathId = 0;

        DWORDLONG parentFileId = 0;
        const wchar_t *pNamePtr = nullptr;
        size_t nameChars = 0;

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
              entry.lastWriteTime = pSi->LastModificationTime;
              hasStdInfoTime = true;
            }
          } else if (pAttrHeader->AttributeType == 0x20) {
            hasAttributeList = true;
          } else if (pAttrHeader->AttributeType == 0x30 &&
                     !pAttrHeader->NonResident) {
            RESIDENT_ATTRIBUTE *pResAttr =
                reinterpret_cast<RESIDENT_ATTRIBUTE *>(pAttrHeader);
            FILE_NAME_ATTRIBUTE *pFn = reinterpret_cast<FILE_NAME_ATTRIBUTE *>(
                &pRecordBytes[dwAttrOffset + pResAttr->ValueOffset]);

            // Always skip DOS-only 8.3 alias (0x02); NTFS always has a matching
            // Win32 (0x01) or Win32+DOS (0x03) attribute.
            if (pFn->FileNameType == 0x02) {
              if (fnFileSize == 0)
                fnFileSize = pFn->RealSize;
              if (fnLastWriteTime == 0)
                fnLastWriteTime = pFn->LastModificationTime;
            } else {
              pNamePtr = pFn->FileName;
              nameChars = pFn->FileNameLength;
              parentFileId = GetMftRecordIndex(pFn->ParentDirectory);
              entry.attributes = pFn->Flags;

              if ((pHeader->Flags & 0x02) ||
                  (pFn->Flags & FILE_ATTRIBUTE_DIRECTORY)) {
                entry.type = static_cast<uint8_t>(FileType::Folder);
              } else if (pFn->Flags & FILE_ATTRIBUTE_REPARSE_POINT) {
                entry.type = static_cast<uint8_t>(FileType::SymbolicLink);
              } else {
                entry.type = static_cast<uint8_t>(FileType::NormalFile);
              }
              hasFileName = true;
              fnFileSize = pFn->RealSize;
              fnLastWriteTime = pFn->LastModificationTime;
            }
          } else if (pAttrHeader->AttributeType == 0x80) {
            if (pAttrHeader->NameLength == 0) {
              if (!pAttrHeader->NonResident) {
                RESIDENT_ATTRIBUTE *pResAttr =
                    reinterpret_cast<RESIDENT_ATTRIBUTE *>(pAttrHeader);
                entry.fileSize = pResAttr->ValueLength;
                foundDataAttribute = true;
              } else {
                NON_RESIDENT_ATTRIBUTE *pNonResAttr =
                    reinterpret_cast<NON_RESIDENT_ATTRIBUTE *>(pAttrHeader);
                if (pNonResAttr->StartingVcn == 0) {
                  entry.fileSize = pNonResAttr->RealSize;
                  foundDataAttribute = true;
                }
              }
            }
          }

          dwAttrOffset += pAttrHeader->Length;
        }

        // Record $DATA size and $STANDARD_INFORMATION timestamp for multi-record
        // files ($ATTRIBUTE_LIST / extension records) keyed by base FRN.
        if (hasAttributeList || pHeader->BaseFileRecord != 0) {
          DWORDLONG baseFrn = (pHeader->BaseFileRecord != 0)
                                  ? GetMftRecordIndex(pHeader->BaseFileRecord)
                                  : currentRecordIndex;
          if (foundDataAttribute &&
              entry.type != static_cast<uint8_t>(FileType::Folder)) {
            auto &meta = extMetaMap[baseFrn];
            meta.fileSize = entry.fileSize;
            meta.hasSize = true;
          }
          if (hasStdInfoTime) {
            auto &meta = extMetaMap[baseFrn];
            meta.lastWriteTime = U64ToFileTime(entry.lastWriteTime);
            meta.hasTime = true;
          }
        }

        if (entry.type == static_cast<uint8_t>(FileType::Folder)) {
          entry.fileSize = 0;
        } else {
          if (entry.fileSize == 0 && fnFileSize > 0) {
            entry.fileSize = fnFileSize;
          } else if ((entry.attributes & (FILE_ATTRIBUTE_REPARSE_POINT |
                                          FILE_ATTRIBUTE_OFFLINE)) &&
                     fnFileSize > entry.fileSize) {
            entry.fileSize = fnFileSize;
          }
        }

        if (entry.lastWriteTime == 0 && fnLastWriteTime != 0) {
          entry.lastWriteTime = fnLastWriteTime;
        }

        if (hasFileName && pNamePtr && nameChars > 0 && pNamePtr[0] != L'$') {
          if (pHeader->BaseFileRecord != 0) {
            entry.fileId = pHeader->BaseFileRecord;
          }

          AppendNameUtf8Unlocked(std::wstring_view(pNamePtr, nameChars),
                                 entry.nameOffset, entry.nameLen);

          if (entry.type == static_cast<uint8_t>(FileType::Folder)) {
            FolderNode node;
            node.nameOffset = entry.nameOffset;
            node.nameLen = entry.nameLen;
            node.parentFileId = GetMftRecordIndex(parentFileId);

            DWORDLONG cleanFrn = GetMftRecordIndex(entry.fileId);
            folderMap[cleanFrn] = node;

            if (pHeader->BaseFileRecord != 0) {
              DWORDLONG baseFrn = GetMftRecordIndex(pHeader->BaseFileRecord);
              folderMap[baseFrn] = node;
            }
          }

          _entries.push_back(entry);
          parentFrns.push_back(parentFileId);
        }
      }

      currentRecordIndex++;
    }

    bytesRemainingInRun -= bytesRead;
  }
}

bool CFileCollector::EnumerateMftDataRuns(wchar_t driveLetter,
                                          bool deferFrnIndex) {
  wchar_t volumePath[] = L"\\\\.\\C:";
  volumePath[4] = driveLetter;

  HANDLE hVolume =
      ::CreateFileW(volumePath, GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, 0, NULL);

  if (hVolume == INVALID_HANDLE_VALUE)
    return false;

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

  const size_t startFileIdx = _entries.size();

  const DWORD bytesPerCluster = volumeData.BytesPerCluster;
  const DWORD bytesPerRecord = volumeData.BytesPerFileRecordSegment;

  // Pre-reserve based on MftValidDataLength to avoid large vector reallocations
  if (bytesPerRecord > 0 && volumeData.MftValidDataLength.QuadPart > 0) {
    const size_t estRecords = static_cast<size_t>(
        volumeData.MftValidDataLength.QuadPart / bytesPerRecord);
    if (_entries.capacity() < startFileIdx + estRecords) {
      _entries.reserve(startFileIdx + estRecords);
    }
    const size_t estArenaBytes = _nameArena.size() + estRecords * 22;
    if (_nameArena.capacity() < estArenaBytes) {
      _nameArena.reserve(estArenaBytes);
    }
  }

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
  std::vector<DWORDLONG> parentFrns;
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
                  extMetaMap, parentFrns);
  }

  // Merge $DATA size and $STANDARD_INFORMATION timestamps collected from
  // base/extension MFT records for multi-record ($ATTRIBUTE_LIST) files.
  if (!extMetaMap.empty()) {
    const size_t totalFiles = _entries.size();
    for (size_t i = startFileIdx; i < totalFiles; ++i) {
      auto &file = _entries[i];
      DWORDLONG baseFrn = GetMftRecordIndex(file.fileId);
      auto it = extMetaMap.find(baseFrn);
      if (it != extMetaMap.end()) {
        if (file.type != static_cast<uint8_t>(FileType::Folder) &&
            it->second.hasSize && it->second.fileSize > 0) {
          file.fileSize = it->second.fileSize;
        }
        if (it->second.hasTime) {
          file.lastWriteTime = FileTimeToU64(it->second.lastWriteTime);
        }
      }
    }
  }

  BuildPathPoolUnlocked(driveLetter, folderMap, parentFrns, startFileIdx,
                        deferFrnIndex);
  if (hasJournal) {
    _journals.push_back(journalState);
  } else {
    // NTFS volume without an active USN journal: convert entries to
    // path-indexed mode so ReadDirectoryChangesW can maintain them.
    const size_t totalFiles = _entries.size();
    for (size_t i = startFileIdx; i < totalFiles; ++i) {
      auto &file = _entries[i];
      uint64_t frnKey = MakeVolumeFrnKey(file.driveIdx, file.fileId);
      if (!deferFrnIndex) {
        _frnToIndex.erase(frnKey);
      }
      _folderFrnToPathId.erase(frnKey);
      file.fileId = 0;
      _pathToIndex[NormalizePathKey(GetFullPathUnlocked(file))] =
          static_cast<uint32_t>(i);
    }
  }
  ::CloseHandle(hVolume);
  return true;
}

void CFileCollector::BuildPathPoolUnlocked(
    wchar_t driveLetter,
    const std::unordered_map<DWORDLONG, FolderNode> &folderMap,
    const std::vector<DWORDLONG> &parentFrns, size_t startFileIdx,
    bool deferFrnIndex) {
  if (_folders.empty()) {
    _folders.push_back(CompactFolderNode{});
  }

  const uint8_t driveIdx = DriveLetterToIdx(driveLetter);
  std::unordered_map<DWORDLONG, uint32_t> folderToPathIdMap;
  folderToPathIdMap.reserve(folderMap.size());

  _folders.reserve(_folders.size() + folderMap.size());
  _folderFrnToPathId.reserve(_folderFrnToPathId.size() + folderMap.size());

  // Pass 1: allocate a CompactFolderNode per folder (zero string allocations!)
  for (const auto &[frn, node] : folderMap) {
    uint32_t pid = static_cast<uint32_t>(_folders.size());
    CompactFolderNode cf;
    cf.parentPathId = 0;
    cf.nameOffset = node.nameOffset;
    cf.nameLen = node.nameLen;
    cf.driveIdx = driveIdx;
    cf.alive = 1;
    _folders.push_back(cf);
    folderToPathIdMap[frn] = pid;
    _folderFrnToPathId.insertOrAssign(MakeVolumeFrnKey(driveIdx, frn), pid);
  }

  // Pass 2: wire parentPathId links
  for (const auto &[frn, node] : folderMap) {
    uint32_t pid = folderToPathIdMap[frn];
    DWORDLONG parentFrn = GetMftRecordIndex(node.parentFileId);
    if (parentFrn != 0 && parentFrn != 5 && parentFrn != frn) {
      auto pIt = folderToPathIdMap.find(parentFrn);
      if (pIt != folderToPathIdMap.end()) {
        _folders[pid].parentPathId = pIt->second;
      }
    }
  }

  // Pass 3: wire entry pathIds (and optionally populate _frnToIndex)
  const size_t totalFiles = _entries.size();
  if (!deferFrnIndex) {
    _frnToIndex.reserve(totalFiles);
  }
  for (size_t i = startFileIdx; i < totalFiles; ++i) {
    auto &file = _entries[i];
    DWORDLONG maskedParentFrn = GetMftRecordIndex(parentFrns[i - startFileIdx]);
    auto it = folderToPathIdMap.find(maskedParentFrn);
    file.pathId = (it != folderToPathIdMap.end()) ? it->second : 0;
    if (!deferFrnIndex) {
      _frnToIndex.insertOrAssign(MakeVolumeFrnKey(file.driveIdx, file.fileId),
                                 static_cast<uint32_t>(i));
    }
  }
}

// --- MatchPool ---

struct CFileCollector::MatchPool {
  unsigned int numWorkers = 0;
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

    task(0);

    std::unique_lock<std::mutex> lock(mtx);
    cvDone.wait(lock, [this]() { return activeWorkers == 0; });
    currentTask = nullptr;
  }
};

// --- Lifecycle ---

CFileCollector::CFileCollector()
    : count(0), m_indexedDrives(0), m_failedDrives(0) {
  _folders.push_back(CompactFolderNode{});
}

CFileCollector::~CFileCollector() = default;

size_t CFileCollector::getCount() const {
  std::shared_lock lock(m_mutex);
  return count;
}

void CFileCollector::clear() {
  std::unique_lock lock(m_mutex);
  _entries.clear();
  _entries.shrink_to_fit();
  _nameArena.clear();
  _nameArena.shrink_to_fit();
  _frnToIndex.clear();
  _folders.clear();
  _folders.shrink_to_fit();
  _folders.push_back(CompactFolderNode{});
  _folderFrnToPathId.clear();
  _pathHashToPathId.clear();
  for (auto &r : _rootSizes) {
    r = {};
  }
  _pathToIndex.clear();
  _indexedDriveSet.clear();
  _journals.clear();
  count = 0;
  m_indexedDrives = 0;
  m_failedDrives = 0;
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

  std::wstring_view sv(fullFolderPath);
  while (sv.size() > 3 && sv.back() == L'\\') {
    sv.remove_suffix(1);
  }

  std::shared_lock lock(m_mutex);
  if (sv.size() == 3 && sv[1] == L':' && sv[2] == L'\\') {
    wchar_t up = static_cast<wchar_t>(::towupper(sv[0]));
    if (up >= L'A' && up <= L'Z' && _indexedDriveSet.count(up) > 0) {
      uint8_t d = DriveLetterToIdx(up);
      outSize = _rootSizes[d].size;
      outSizeOnDisk = _rootSizes[d].sizeOnDisk;
      return true;
    }
    return false;
  }

  uint32_t pid = FindFolderPathIdUnlocked(sv);
  if (pid == 0 || pid >= _folders.size() || !_folders[pid].alive)
    return false;
  outSize = _folders[pid].size;
  outSizeOnDisk = _folders[pid].sizeOnDisk;
  return true;
}

// --- Folder Size Roll-Up & Live Deltas ---

void CFileCollector::RebuildFolderSizesUnlocked() {
  for (auto &f : _folders) {
    f.size = 0;
    f.sizeOnDisk = 0;
  }
  for (auto &r : _rootSizes) {
    r = {};
  }

  // 1. Accumulate direct file sizes into immediate parent folder
  for (const auto &e : _entries) {
    if (e.type == static_cast<uint8_t>(FileType::Folder))
      continue;
    ULONGLONG sz = e.fileSize;
    ULONGLONG szDisk = ComputeSizeOnDisk(sz);
    if (e.pathId > 0 && e.pathId < _folders.size() && _folders[e.pathId].alive) {
      _folders[e.pathId].size += sz;
      _folders[e.pathId].sizeOnDisk += szDisk;
    } else if (e.driveIdx < 26) {
      _rootSizes[e.driveIdx].size += sz;
      _rootSizes[e.driveIdx].sizeOnDisk += szDisk;
    }
  }

  // 2. Roll up direct sizes along parentPathId chains (pure integer loop)
  std::vector<ULONGLONG> directSize(_folders.size(), 0);
  std::vector<ULONGLONG> directDisk(_folders.size(), 0);
  for (size_t i = 1; i < _folders.size(); ++i) {
    if (_folders[i].alive) {
      directSize[i] = _folders[i].size;
      directDisk[i] = _folders[i].sizeOnDisk;
    }
  }
  for (size_t i = 1; i < _folders.size(); ++i) {
    if (!_folders[i].alive)
      continue;
    ULONGLONG ds = directSize[i];
    ULONGLONG dd = directDisk[i];
    if (ds == 0 && dd == 0)
      continue;
    uint32_t cur = _folders[i].parentPathId;
    int guard = 0;
    while (cur != 0 && cur < _folders.size() && _folders[cur].alive &&
           guard++ < 64) {
      _folders[cur].size += ds;
      _folders[cur].sizeOnDisk += dd;
      cur = _folders[cur].parentPathId;
    }
    if (_folders[i].driveIdx < 26) {
      _rootSizes[_folders[i].driveIdx].size += ds;
      _rootSizes[_folders[i].driveIdx].sizeOnDisk += dd;
    }
  }

  // 3. Build path-hash -> pathId lookup table in O(1) per folder using
  // memoized incremental FNV-1a hashing (zero full-path string reconstructions)
  _pathHashToPathId.clear();
  _pathHashToPathId.reserve(_folders.size());

  auto hashStepWchar = [](uint64_t h, wchar_t ch) noexcept -> uint64_t {
    wchar_t low =
        (ch >= L'A' && ch <= L'Z')
            ? static_cast<wchar_t>(ch + (L'a' - L'A'))
            : (ch < 128
                   ? ch
                   : static_cast<wchar_t>(reinterpret_cast<uintptr_t>(
                         ::CharLowerW(reinterpret_cast<LPWSTR>(
                             static_cast<uintptr_t>(ch))))));
    h ^= static_cast<uint64_t>(static_cast<uint16_t>(low));
    h *= 1099511628211ULL;
    return h;
  };

  uint64_t drivePrefixHash[26];
  for (int d = 0; d < 26; ++d) {
    uint64_t h = 14695981039346656037ULL;
    h = hashStepWchar(h, static_cast<wchar_t>(L'a' + d));
    h = hashStepWchar(h, L':');
    drivePrefixHash[d] = h;
  }

  std::vector<uint64_t> folderHashes(_folders.size(), 0);
  std::vector<uint8_t> folderHashed(_folders.size(), 0);
  std::wstring wideSegBuf;
  wideSegBuf.reserve(128);

  auto computeHash = [&](uint32_t startPid) -> uint64_t {
    uint32_t chain[64];
    size_t depth = 0;
    uint32_t cur = startPid;
    while (cur != 0 && cur < _folders.size() && _folders[cur].alive &&
           !folderHashed[cur] && depth < 64) {
      chain[depth++] = cur;
      cur = _folders[cur].parentPathId;
    }

    uint64_t h = (cur != 0 && cur < _folders.size() && folderHashed[cur])
                     ? folderHashes[cur]
                     : drivePrefixHash[_folders[startPid].driveIdx < 26
                                           ? _folders[startPid].driveIdx
                                           : 0];

    for (size_t i = depth; i > 0; --i) {
      uint32_t pid = chain[i - 1];
      const auto &node = _folders[pid];
      h = hashStepWchar(h, L'\\');
      std::string_view utf8 =
          GetNameUtf8ViewUnlocked(node.nameOffset, node.nameLen);
      bool allAscii = true;
      for (unsigned char c : utf8) {
        if (c >= 0x80) {
          allAscii = false;
          break;
        }
      }
      if (allAscii) {
        for (unsigned char c : utf8) {
          if (c >= 'A' && c <= 'Z')
            c = static_cast<unsigned char>(c + ('a' - 'A'));
          h ^= static_cast<uint64_t>(c);
          h *= 1099511628211ULL;
        }
      } else {
        DecodeNameUnlocked(node.nameOffset, node.nameLen, wideSegBuf);
        for (wchar_t ch : wideSegBuf) {
          h = hashStepWchar(h, ch);
        }
      }
      folderHashes[pid] = h;
      folderHashed[pid] = 1;
    }
    return h;
  };

  for (uint32_t pid = 1; pid < static_cast<uint32_t>(_folders.size()); ++pid) {
    if (!_folders[pid].alive)
      continue;
    uint64_t h = folderHashed[pid] ? folderHashes[pid] : computeHash(pid);
    _pathHashToPathId.insertMulti(h, pid);
  }
}

void CFileCollector::ApplyFolderDeltaUnlocked(uint8_t driveIdx, uint32_t pathId,
                                              int64_t deltaSize,
                                              int64_t deltaSizeOnDisk) noexcept {
  if (deltaSize == 0 && deltaSizeOnDisk == 0)
    return;
  uint32_t cur = pathId;
  int guard = 0;
  while (cur != 0 && cur < _folders.size() && _folders[cur].alive &&
         guard++ < 64) {
    ApplySignedDelta(_folders[cur].size, deltaSize);
    ApplySignedDelta(_folders[cur].sizeOnDisk, deltaSizeOnDisk);
    cur = _folders[cur].parentPathId;
  }
  if (driveIdx < 26) {
    ApplySignedDelta(_rootSizes[driveIdx].size, deltaSize);
    ApplySignedDelta(_rootSizes[driveIdx].sizeOnDisk, deltaSizeOnDisk);
  }
}

// --- Folder Tree Helpers ---

uint32_t CFileCollector::EnsureFolderNodeForUsnUnlocked(uint8_t driveIdx,
                                                        DWORDLONG folderFrn,
                                                        uint32_t parentPathId,
                                                        uint32_t nameOffset,
                                                        uint16_t nameLen) {
  uint64_t folderKey = MakeVolumeFrnKey(driveIdx, folderFrn);
  uint32_t existingPid = 0;
  if (_folderFrnToPathId.find(folderKey, existingPid)) {
    return existingPid;
  }
  if (_folders.empty()) {
    _folders.push_back(CompactFolderNode{});
  }
  uint32_t pid = static_cast<uint32_t>(_folders.size());
  CompactFolderNode node;
  node.parentPathId = parentPathId;
  node.nameOffset = nameOffset;
  node.nameLen = nameLen;
  node.driveIdx = driveIdx;
  node.alive = 1;
  _folders.push_back(node);

  _folderFrnToPathId.insertOrAssign(folderKey, pid);
  std::wstring fullPath;
  ReconstructFolderPathUnlocked(pid, fullPath);
  if (!fullPath.empty()) {
    _pathHashToPathId.insertMulti(HashPathLower(fullPath), pid);
  }
  return pid;
}

uint32_t CFileCollector::EnsurePathIdUnlocked(uint8_t driveIdx,
                                              const std::wstring &relPath) {
  if (_folders.empty()) {
    _folders.push_back(CompactFolderNode{});
  }
  if (relPath.empty()) {
    return 0;
  }

  std::wstring curFull;
  curFull.push_back(DriveIdxToLetter(driveIdx));
  curFull.push_back(L':');

  uint32_t parentPid = 0;
  size_t pos = 0;
  while (pos < relPath.size()) {
    if (relPath[pos] == L'\\') {
      ++pos;
      continue;
    }
    size_t next = relPath.find(L'\\', pos);
    std::wstring_view seg =
        (next == std::wstring::npos)
            ? std::wstring_view(relPath.data() + pos, relPath.size() - pos)
            : std::wstring_view(relPath.data() + pos, next - pos);
    pos = (next == std::wstring::npos) ? relPath.size() : (next + 1);

    curFull.push_back(L'\\');
    curFull.append(seg);

    uint32_t existingPid = FindFolderPathIdUnlocked(curFull);
    if (existingPid != 0) {
      parentPid = existingPid;
    } else {
      uint32_t nameOff = 0;
      uint16_t nameLen = 0;
      AppendNameUtf8Unlocked(seg, nameOff, nameLen);

      uint32_t newPid = static_cast<uint32_t>(_folders.size());
      CompactFolderNode node;
      node.parentPathId = parentPid;
      node.nameOffset = nameOff;
      node.nameLen = nameLen;
      node.driveIdx = driveIdx;
      node.alive = 1;
      _folders.push_back(node);

      _pathHashToPathId.insertMulti(HashPathLower(curFull), newPid);
      parentPid = newPid;
    }
  }
  return parentPid;
}

bool CFileCollector::IsFolderDescendantUnlocked(
    uint32_t candidatePid, uint32_t ancestorPid) const noexcept {
  uint32_t cur = candidatePid;
  int guard = 0;
  while (cur != 0 && cur < _folders.size() && _folders[cur].alive &&
         guard++ < 64) {
    if (cur == ancestorPid)
      return true;
    cur = _folders[cur].parentPathId;
  }
  return false;
}

void CFileCollector::CollectFolderSubtreeUnlocked(
    uint32_t rootPid, std::vector<uint32_t> &outPids) const {
  outPids.clear();
  if (rootPid == 0 || rootPid >= _folders.size() || !_folders[rootPid].alive)
    return;
  const uint8_t drv = _folders[rootPid].driveIdx;
  for (uint32_t pid = 1; pid < static_cast<uint32_t>(_folders.size()); ++pid) {
    if (_folders[pid].alive && _folders[pid].driveIdx == drv &&
        IsFolderDescendantUnlocked(pid, rootPid)) {
      outPids.push_back(pid);
    }
  }
}

void CFileCollector::RemoveAtIndexUnlocked(size_t idx) {
  if (idx >= _entries.size())
    return;

  if (_entries[idx].fileId != 0) {
    uint64_t key =
        MakeVolumeFrnKey(_entries[idx].driveIdx, _entries[idx].fileId);
    _frnToIndex.erase(key);
    _folderFrnToPathId.erase(key);
  } else {
    _pathToIndex.erase(NormalizePathKey(GetFullPathUnlocked(_entries[idx])));
  }

  size_t lastIdx = _entries.size() - 1;
  if (idx != lastIdx) {
    _entries[idx] = _entries[lastIdx];
    if (_entries[idx].fileId != 0) {
      uint64_t movedKey =
          MakeVolumeFrnKey(_entries[idx].driveIdx, _entries[idx].fileId);
      _frnToIndex.insertOrAssign(movedKey, static_cast<uint32_t>(idx));
    } else {
      _pathToIndex[NormalizePathKey(GetFullPathUnlocked(_entries[idx]))] =
          static_cast<uint32_t>(idx);
    }
  }
  _entries.pop_back();
  count = _entries.size();
}

void CFileCollector::RemoveByKeyUnlocked(uint64_t key) {
  uint32_t idx = 0;
  if (!_frnToIndex.find(key, idx))
    return;
  RemoveAtIndexUnlocked(idx);
}

void CFileCollector::RemoveFolderSubtreeByPathIdUnlocked(uint32_t rootPid) {
  if (rootPid == 0 || rootPid >= _folders.size() || !_folders[rootPid].alive)
    return;

  // Subtract the folder's entire accumulated size from its ancestors
  ULONGLONG sz = _folders[rootPid].size;
  ULONGLONG szDisk = _folders[rootPid].sizeOnDisk;
  if (sz > 0 || szDisk > 0) {
    ApplyFolderDeltaUnlocked(_folders[rootPid].driveIdx,
                             _folders[rootPid].parentPathId,
                             -static_cast<int64_t>(sz),
                             -static_cast<int64_t>(szDisk));
  }

  std::vector<uint32_t> deadPids;
  CollectFolderSubtreeUnlocked(rootPid, deadPids);
  if (deadPids.empty())
    return;

  std::unordered_set<uint32_t> deadSet(deadPids.begin(), deadPids.end());

  // Remove all entries living inside any dead folder (must happen BEFORE
  // marking folders dead so _pathToIndex key reconstruction succeeds)
  size_t i = 0;
  while (i < _entries.size()) {
    if (deadSet.count(_entries[i].pathId) > 0) {
      RemoveAtIndexUnlocked(i);
    } else {
      ++i;
    }
  }

  // Erase path hashes and mark folder nodes dead
  std::wstring pathBuf;
  for (uint32_t pid : deadPids) {
    ReconstructFolderPathUnlocked(pid, pathBuf);
    if (!pathBuf.empty()) {
      _pathHashToPathId.eraseMatching(HashPathLower(pathBuf), pid);
    }
    _folders[pid].alive = 0;
    _folders[pid].size = 0;
    _folders[pid].sizeOnDisk = 0;
  }

  _folderFrnToPathId.eraseIf(
      [&deadSet](uint64_t, uint32_t pid) { return deadSet.count(pid) > 0; });
}

void CFileCollector::RenameOrMoveFolderByPathIdUnlocked(
    uint32_t folderPid, uint8_t newDriveIdx, uint32_t newParentPathId,
    uint32_t newNameOffset, uint16_t newNameLen) {
  if (folderPid == 0 || folderPid >= _folders.size() ||
      !_folders[folderPid].alive)
    return;

  std::vector<uint32_t> subPids;
  CollectFolderSubtreeUnlocked(folderPid, subPids);

  // 1. Erase old path-hash entries for folder + all descendants
  std::wstring pathBuf;
  for (uint32_t pid : subPids) {
    ReconstructFolderPathUnlocked(pid, pathBuf);
    if (!pathBuf.empty()) {
      _pathHashToPathId.eraseMatching(HashPathLower(pathBuf), pid);
    }
  }

  // 2. If parent or drive changed, transfer folder size delta across ancestors
  auto &node = _folders[folderPid];
  const bool parentChanged =
      (node.driveIdx != newDriveIdx || node.parentPathId != newParentPathId);
  if (parentChanged && (node.size > 0 || node.sizeOnDisk > 0)) {
    ApplyFolderDeltaUnlocked(node.driveIdx, node.parentPathId,
                             -static_cast<int64_t>(node.size),
                             -static_cast<int64_t>(node.sizeOnDisk));
    ApplyFolderDeltaUnlocked(newDriveIdx, newParentPathId,
                             static_cast<int64_t>(node.size),
                             static_cast<int64_t>(node.sizeOnDisk));
  }

  // 3. Update folder node in place (descendants inherit the new path!)
  node.driveIdx = newDriveIdx;
  node.parentPathId = newParentPathId;
  node.nameOffset = newNameOffset;
  node.nameLen = newNameLen;

  // 4. Re-insert new path-hash entries for folder + all descendants
  for (uint32_t pid : subPids) {
    _folders[pid].driveIdx = newDriveIdx;
    ReconstructFolderPathUnlocked(pid, pathBuf);
    if (!pathBuf.empty()) {
      _pathHashToPathId.insertMulti(HashPathLower(pathBuf), pid);
    }
  }
}

// --- Non-USN Fast Scanning & Path-Based Incremental Updates ---

void CFileCollector::ScanSubtreeFastUnlocked(uint8_t driveIdx,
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
  uint32_t currentPathId = EnsurePathIdUnlocked(driveIdx, relPath);

  std::vector<std::wstring> subs;
  do {
    if (!IsDots(fileData.cFileName)) {
      const bool bDir = (fileData.dwFileAttributes &
                         FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY;
      if (fileData.cFileName[0] == L'$') {
        continue;
      }

      std::wstring_view wname(fileData.cFileName);
      CompactFileEntry entry;
      entry.fileId = 0;
      entry.fileSize =
          bDir ? 0
               : ((static_cast<ULONGLONG>(fileData.nFileSizeHigh) << 32) |
                  fileData.nFileSizeLow);
      entry.attributes = fileData.dwFileAttributes;
      entry.type = static_cast<uint8_t>(bDir ? FileType::Folder
                                             : FileType::NormalFile);
      entry.driveIdx = driveIdx;
      entry.lastWriteTime = FileTimeToU64(fileData.ftLastWriteTime);
      entry.pathId = currentPathId;

      std::wstring itemFull = cleanDir;
      if (!itemFull.empty() && itemFull.back() != L'\\') {
        itemFull.push_back(L'\\');
      }
      itemFull.append(wname);
      std::wstring itemKey = NormalizePathKey(itemFull);

      auto existing = _pathToIndex.find(itemKey);
      if (existing != _pathToIndex.end()) {
        auto &cur = _entries[existing->second];
        if (!bDir && entry.fileSize != cur.fileSize) {
          ApplyFolderDeltaUnlocked(
              driveIdx, currentPathId,
              static_cast<int64_t>(entry.fileSize) -
                  static_cast<int64_t>(cur.fileSize),
              static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)) -
                  static_cast<int64_t>(ComputeSizeOnDisk(cur.fileSize)));
        }
        cur.fileSize = entry.fileSize;
        cur.attributes = entry.attributes;
        cur.lastWriteTime = entry.lastWriteTime;
        cur.type = entry.type;
      } else {
        AppendNameUtf8Unlocked(wname, entry.nameOffset, entry.nameLen);
        if (bDir) {
          std::wstring childRel = relPath;
          childRel.push_back(L'\\');
          childRel.append(wname);
          EnsurePathIdUnlocked(driveIdx, childRel);
        } else if (entry.fileSize > 0) {
          ApplyFolderDeltaUnlocked(
              driveIdx, currentPathId, static_cast<int64_t>(entry.fileSize),
              static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
        }
        uint32_t newIdx = static_cast<uint32_t>(_entries.size());
        _entries.push_back(entry);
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
    ScanSubtreeFastUnlocked(driveIdx, nextPath);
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
  ScanSubtreeFastUnlocked(DriveLetterToIdx(up), root);
  count = _entries.size();
  return true;
}

void CFileCollector::remove_drive(wchar_t driveLetter) {
  wchar_t up = static_cast<wchar_t>(::towupper(driveLetter));
  uint8_t drvIdx = DriveLetterToIdx(up);
  std::unique_lock lock(m_mutex);

  _indexedDriveSet.erase(up);
  if (drvIdx < 26) {
    _rootSizes[drvIdx] = {};
  }

  size_t i = 0;
  while (i < _entries.size()) {
    if (_entries[i].driveIdx == drvIdx) {
      RemoveAtIndexUnlocked(i);
    } else {
      ++i;
    }
  }

  uint64_t drivePrefix = MakeVolumeFrnKey(drvIdx, 0);
  uint64_t driveMask = 0xFFFF000000000000ULL;
  _folderFrnToPathId.eraseIf([drivePrefix, driveMask](uint64_t key, uint32_t) {
    return (key & driveMask) == drivePrefix;
  });

  std::wstring pathBuf;
  for (uint32_t pid = 1; pid < static_cast<uint32_t>(_folders.size()); ++pid) {
    if (_folders[pid].alive && _folders[pid].driveIdx == drvIdx) {
      ReconstructFolderPathUnlocked(pid, pathBuf);
      if (!pathBuf.empty()) {
        _pathHashToPathId.eraseMatching(HashPathLower(pathBuf), pid);
      }
      _folders[pid].alive = 0;
      _folders[pid].size = 0;
      _folders[pid].sizeOnDisk = 0;
    }
  }

  _journals.erase(
      std::remove_if(_journals.begin(), _journals.end(),
                     [up](const VolumeJournalState &j) {
                       return static_cast<wchar_t>(::towupper(j.driveLetter)) ==
                              up;
                     }),
      _journals.end());

  count = _entries.size();
}

void CFileCollector::scan_fast(const TCHAR *path, CWnd * /*pWnd*/) {
  if (!path || !path[0])
    return;
  std::wstring dirPath(path);
  while (dirPath.size() > 3 && dirPath.back() == L'\\') {
    dirPath.pop_back();
  }
  wchar_t up = static_cast<wchar_t>(::towupper(dirPath[0]));
  std::unique_lock lock(m_mutex);
  _indexedDriveSet.insert(up);
  ScanSubtreeFastUnlocked(DriveLetterToIdx(up), dirPath);
  count = _entries.size();
}

void CFileCollector::scan_all_journals() {
  clear();
  _entries.reserve(500000);
  _nameArena.reserve(500000 * 24);

  DWORD dwDrives = ::GetLogicalDrives();
  DWORD dwMask = 1;

  for (int i = 0; i < 26; i++) {
    if (dwDrives & dwMask) {
      wchar_t driveLetter = static_cast<wchar_t>(L'A' + i);

      CString strDrive;
      strDrive.Format(_T("%c:\\"), driveLetter);

      UINT nDriveType = ::GetDriveType(strDrive);

      if (nDriveType == DRIVE_FIXED || nDriveType == DRIVE_RAMDISK) {
        if (EnumerateMftDataRuns(driveLetter, true)) {
          _indexedDriveSet.insert(
              static_cast<wchar_t>(::towupper(driveLetter)));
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

  // Populate _frnToIndex once across all NTFS USN drives (zero per-drive rehashes)
  size_t frnEntries = 0;
  for (const auto &e : _entries) {
    if (e.fileId != 0)
      ++frnEntries;
  }
  _frnToIndex.clear();
  _frnToIndex.reserve(frnEntries);
  for (size_t i = 0; i < _entries.size(); ++i) {
    if (_entries[i].fileId != 0) {
      _frnToIndex.insertOrAssign(
          MakeVolumeFrnKey(_entries[i].driveIdx, _entries[i].fileId),
          static_cast<uint32_t>(i));
    }
  }

  // Only shrink if significant slack (>20%) to avoid unnecessary 500MB copies
  if (_entries.capacity() > _entries.size() + _entries.size() / 5) {
    _entries.shrink_to_fit();
  }
  if (_nameArena.capacity() > _nameArena.size() + _nameArena.size() / 5) {
    _nameArena.shrink_to_fit();
  }
  if (_folders.capacity() > _folders.size() + _folders.size() / 5) {
    _folders.shrink_to_fit();
  }

  RebuildFolderSizesUnlocked();
  count = _entries.size();
}

void CFileCollector::scan_all() {
  scan_all_journals();
  count = _entries.size();
}

// --- Parallel Search & Sort ---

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

  if (_entries.empty() || isCanceled())
    return !isCanceled();

  const SearchQuery parsedQuery(
      searchPattern ? std::wstring_view(searchPattern) : std::wstring_view());

  if (parsedQuery.empty() && category == SearchCategory::Everything)
    return true;

  const size_t totalFiles = _entries.size();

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

    const CompactFileEntry *pData = _entries.data();
    std::wstring nameBuf;
    nameBuf.reserve(260);

    if (parsedQuery.empty()) {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        const CompactFileEntry &e = pData[i];
        if (MatchesCategoryUtf8(static_cast<FileType>(e.type),
                                GetNameUtf8ViewUnlocked(e.nameOffset, e.nameLen),
                                category)) {
          localList.push_back(MaterializeEntryUnlocked(e));
        }
      }
    } else {
      for (size_t i = startIdx; i < endIdx; ++i) {
        if ((i & 4095) == 0 && isCanceled())
          return;
        const CompactFileEntry &e = pData[i];
        if (!MatchesCategoryUtf8(static_cast<FileType>(e.type),
                                 GetNameUtf8ViewUnlocked(e.nameOffset, e.nameLen),
                                 category)) {
          continue;
        }
        DecodeNameUnlocked(e.nameOffset, e.nameLen, nameBuf);
        if (parsedQuery.matches(nameBuf)) {
          MftFileInfo info;
          info.name = nameBuf;
          info.fileId = e.fileId;
          info.parentFileId = 0;
          info.fileSize = e.fileSize;
          info.attributes = e.attributes;
          info.type = static_cast<FileType>(e.type);
          info.driveLetter = DriveIdxToLetter(e.driveIdx);
          info.lastWriteTime = U64ToFileTime(e.lastWriteTime);
          info.pathId = e.pathId;
          localList.push_back(std::move(info));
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
      // Cache reconstructed folder paths once per unique pathId in matches
      std::unordered_map<uint32_t, std::wstring> pathCache;
      {
        std::shared_lock lock(m_mutex);
        for (const auto &m : matches) {
          if (m.pathId != 0 && pathCache.find(m.pathId) == pathCache.end()) {
            std::wstring p;
            ReconstructFolderPathUnlocked(m.pathId, p);
            pathCache.emplace(m.pathId, std::move(p));
          }
        }
      }
      std::sort(matches.begin(), matches.end(),
                [&pathCache, sortAsc](const MftFileInfo &a,
                                      const MftFileInfo &b) {
                  if (a.driveLetter != b.driveLetter) {
                    int cmp = (a.driveLetter < b.driveLetter) ? -1 : 1;
                    return sortAsc ? (cmp < 0) : (cmp > 0);
                  }
                  int cmp = 0;
                  if (a.pathId != b.pathId) {
                    auto itA = pathCache.find(a.pathId);
                    auto itB = pathCache.find(b.pathId);
                    const wchar_t *pa =
                        (itA != pathCache.end() && !itA->second.empty())
                            ? itA->second.c_str()
                            : L"\\";
                    const wchar_t *pb =
                        (itB != pathCache.end() && !itB->second.empty())
                            ? itB->second.c_str()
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

// --- Path-Based Live Updates (Non-USN Drives) ---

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

  const bool bDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
  const uint8_t driveIdx = DriveLetterToIdx(driveLetter);

  std::unique_lock lock(m_mutex);
  uint32_t parentPathId = EnsurePathIdUnlocked(driveIdx, relDir);

  CompactFileEntry entry;
  entry.fileId = 0;
  entry.fileSize =
      bDir ? 0
           : ((static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
              fad.nFileSizeLow);
  entry.attributes = fad.dwFileAttributes;
  entry.type =
      static_cast<uint8_t>(bDir ? FileType::Folder : FileType::NormalFile);
  entry.driveIdx = driveIdx;
  entry.lastWriteTime = FileTimeToU64(fad.ftLastWriteTime);
  entry.pathId = parentPathId;

  std::wstring key = NormalizePathKey(fullPath);
  auto it = _pathToIndex.find(key);
  if (it != _pathToIndex.end()) {
    auto &cur = _entries[it->second];
    if (!bDir && entry.fileSize != cur.fileSize) {
      ApplyFolderDeltaUnlocked(
          driveIdx, parentPathId,
          static_cast<int64_t>(entry.fileSize) -
              static_cast<int64_t>(cur.fileSize),
          static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)) -
              static_cast<int64_t>(ComputeSizeOnDisk(cur.fileSize)));
    }
    cur.fileSize = entry.fileSize;
    cur.attributes = entry.attributes;
    cur.lastWriteTime = entry.lastWriteTime;
    cur.type = entry.type;
  } else {
    AppendNameUtf8Unlocked(name, entry.nameOffset, entry.nameLen);
    if (bDir) {
      std::wstring folderRel = relDir;
      folderRel.push_back(L'\\');
      folderRel.append(name);
      EnsurePathIdUnlocked(driveIdx, folderRel);
    } else if (entry.fileSize > 0) {
      ApplyFolderDeltaUnlocked(
          driveIdx, parentPathId, static_cast<int64_t>(entry.fileSize),
          static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
    }
    uint32_t newIdx = static_cast<uint32_t>(_entries.size());
    _entries.push_back(entry);
    _pathToIndex[std::move(key)] = newIdx;
    count = _entries.size();
  }

  if (bDir && ifNotJunctionPoint(fad.dwFileAttributes)) {
    ScanSubtreeFastUnlocked(driveIdx, fullPath);
    count = _entries.size();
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
  std::unique_lock lock(m_mutex);
  bool changed = false;

  auto it = _pathToIndex.find(key);
  bool isDir = false;
  uint8_t removedDriveIdx = DriveLetterToIdx(driveLetter);
  uint32_t removedParentPid = 0;
  ULONGLONG removedFileSize = 0;

  if (it != _pathToIndex.end()) {
    const auto &e = _entries[it->second];
    isDir = (e.type == static_cast<uint8_t>(FileType::Folder));
    removedDriveIdx = e.driveIdx;
    removedParentPid = e.pathId;
    removedFileSize = e.fileSize;
    RemoveAtIndexUnlocked(it->second);
    changed = true;
  }

  uint32_t folderPid = FindFolderPathIdUnlocked(fullPath);
  if (isDir || folderPid != 0) {
    if (folderPid != 0) {
      RemoveFolderSubtreeByPathIdUnlocked(folderPid);
      changed = true;
    }
  } else if (changed && removedFileSize > 0) {
    ApplyFolderDeltaUnlocked(
        removedDriveIdx, removedParentPid,
        -static_cast<int64_t>(removedFileSize),
        -static_cast<int64_t>(ComputeSizeOnDisk(removedFileSize)));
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

  auto &entry = _entries[it->second];
  if (entry.type == static_cast<uint8_t>(FileType::Folder))
    return false;

  ULONGLONG newSize =
      (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow;
  uint64_t newTime = FileTimeToU64(fad.ftLastWriteTime);
  if (entry.fileSize != newSize || entry.lastWriteTime != newTime ||
      entry.attributes != fad.dwFileAttributes) {
    if (entry.fileSize != newSize) {
      ApplyFolderDeltaUnlocked(
          entry.driveIdx, entry.pathId,
          static_cast<int64_t>(newSize) - static_cast<int64_t>(entry.fileSize),
          static_cast<int64_t>(ComputeSizeOnDisk(newSize)) -
              static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
    }
    entry.fileSize = newSize;
    entry.lastWriteTime = newTime;
    entry.attributes = fad.dwFileAttributes;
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

  uint32_t idx = it->second;
  const bool isDir = (_entries[idx].type == static_cast<uint8_t>(FileType::Folder));
  const uint8_t oldDriveIdx = _entries[idx].driveIdx;
  const uint32_t oldPathId = _entries[idx].pathId;
  const ULONGLONG fileSz = _entries[idx].fileSize;

  const uint8_t newDriveIdx = DriveLetterToIdx(newDrive);
  uint32_t newPathId = EnsurePathIdUnlocked(newDriveIdx, newRelDir);
  const bool parentChanged =
      (oldDriveIdx != newDriveIdx || oldPathId != newPathId);

  uint32_t newNameOff = 0;
  uint16_t newNameLen = 0;
  AppendNameUtf8Unlocked(newName, newNameOff, newNameLen);

  uint32_t folderPid = isDir ? FindFolderPathIdUnlocked(oldFullPath) : 0;

  _pathToIndex.erase(it);
  _entries[idx].driveIdx = newDriveIdx;
  _entries[idx].nameOffset = newNameOff;
  _entries[idx].nameLen = newNameLen;
  _entries[idx].pathId = newPathId;
  _pathToIndex[newKey] = idx;

  if (isDir && folderPid != 0) {
    std::vector<uint32_t> subPids;
    CollectFolderSubtreeUnlocked(folderPid, subPids);
    std::unordered_set<uint32_t> subSet(subPids.begin(), subPids.end());

    // Remove old _pathToIndex keys for descendants before mutating folder tree
    std::wstring oldPrefixKey = oldKey + L"\\";
    for (auto pIt = _pathToIndex.begin(); pIt != _pathToIndex.end();) {
      if (pIt->first.size() > oldPrefixKey.size() &&
          pIt->first.compare(0, oldPrefixKey.size(), oldPrefixKey) == 0) {
        pIt = _pathToIndex.erase(pIt);
      } else {
        ++pIt;
      }
    }

    RenameOrMoveFolderByPathIdUnlocked(folderPid, newDriveIdx, newPathId,
                                       newNameOff, newNameLen);

    // Re-insert _pathToIndex keys for all moved descendants
    for (uint32_t i = 0; i < static_cast<uint32_t>(_entries.size()); ++i) {
      if (_entries[i].fileId == 0 && subSet.count(_entries[i].pathId) > 0) {
        _entries[i].driveIdx = newDriveIdx;
        _pathToIndex[NormalizePathKey(GetFullPathUnlocked(_entries[i]))] = i;
      }
    }
  } else if (!isDir && parentChanged && fileSz > 0) {
    ULONGLONG szDisk = ComputeSizeOnDisk(fileSz);
    ApplyFolderDeltaUnlocked(oldDriveIdx, oldPathId,
                             -static_cast<int64_t>(fileSz),
                             -static_cast<int64_t>(szDisk));
    ApplyFolderDeltaUnlocked(newDriveIdx, newPathId,
                             static_cast<int64_t>(fileSz),
                             static_cast<int64_t>(szDisk));
  }

  return true;
}

// --- USN Journal Live Polling ---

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

  const SearchQuery parsedActiveQuery(activeQuery);
  const bool hasActiveFilter =
      !parsedActiveQuery.empty() || activeCategory != SearchCategory::Everything;

  std::wstring tmpName;
  auto matchesActive = [&](const CompactFileEntry &e) -> bool {
    if (!hasActiveFilter)
      return false;
    if (!MatchesCategoryUtf8(static_cast<FileType>(e.type),
                             GetNameUtf8ViewUnlocked(e.nameOffset, e.nameLen),
                             activeCategory))
      return false;
    DecodeNameUnlocked(e.nameOffset, e.nameLen, tmpName);
    return parsedActiveQuery.matches(tmpName);
  };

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

  for (size_t i = 0; i < journalsCopy.size() && i < _journals.size(); ++i) {
    if (_journals[i].driveLetter == journalsCopy[i].driveLetter) {
      _journals[i].nextUsn = journalsCopy[i].nextUsn;
    }
  }

  for (const auto &ev : events) {
    uint8_t driveIdx = DriveLetterToIdx(ev.driveLetter);
    uint64_t key = MakeVolumeFrnKey(driveIdx, ev.frn);
    bool isDir = (ev.fileAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

    if (ev.reason & USN_REASON_FILE_DELETE) {
      uint32_t idx = 0;
      if (_frnToIndex.find(key, idx)) {
        std::wstring deletedFull;
        if (pOutFsChanges) {
          deletedFull = GetFullPathUnlocked(_entries[idx]);
        }
        ULONGLONG deletedSize = _entries[idx].fileSize;
        uint32_t deletedParentPid = _entries[idx].pathId;
        bool wasDir =
            (_entries[idx].type == static_cast<uint8_t>(FileType::Folder)) ||
            isDir;
        if (matchesActive(_entries[idx])) {
          outAffectsQuery = true;
        }
        uint32_t deletedFolderPid = 0;
        if (wasDir) {
          _folderFrnToPathId.find(key, deletedFolderPid);
        }
        RemoveAtIndexUnlocked(idx);
        if (wasDir) {
          if (deletedFolderPid != 0) {
            RemoveFolderSubtreeByPathIdUnlocked(deletedFolderPid);
            if (hasActiveFilter)
              outAffectsQuery = true;
          }
        } else if (deletedSize > 0) {
          ApplyFolderDeltaUnlocked(
              driveIdx, deletedParentPid, -static_cast<int64_t>(deletedSize),
              -static_cast<int64_t>(ComputeSizeOnDisk(deletedSize)));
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
      uint32_t parentPathId = 0;
      DWORDLONG cleanParentFrn = GetMftRecordIndex(ev.parentFrn);
      uint64_t parentKey = MakeVolumeFrnKey(driveIdx, ev.parentFrn);
      _folderFrnToPathId.find(parentKey, parentPathId);

      bool isSystemOrRecycled =
          ev.name.empty() || ev.name[0] == L'$' ||
          (cleanParentFrn != 5 && cleanParentFrn != 0 && parentPathId == 0);

      if (isSystemOrRecycled) {
        uint32_t idx = 0;
        if (_frnToIndex.find(key, idx)) {
          std::wstring removedFull;
          if (pOutFsChanges) {
            removedFull = GetFullPathUnlocked(_entries[idx]);
          }
          ULONGLONG removedSize = _entries[idx].fileSize;
          uint32_t removedParentPid = _entries[idx].pathId;
          bool wasDir =
              (_entries[idx].type == static_cast<uint8_t>(FileType::Folder)) ||
              isDir;
          if (matchesActive(_entries[idx])) {
            outAffectsQuery = true;
          }
          uint32_t removedFolderPid = 0;
          if (wasDir) {
            _folderFrnToPathId.find(key, removedFolderPid);
          }
          RemoveAtIndexUnlocked(idx);
          if (wasDir) {
            if (removedFolderPid != 0) {
              RemoveFolderSubtreeByPathIdUnlocked(removedFolderPid);
              if (hasActiveFilter)
                outAffectsQuery = true;
            }
          } else if (removedSize > 0) {
            ApplyFolderDeltaUnlocked(
                driveIdx, removedParentPid, -static_cast<int64_t>(removedSize),
                -static_cast<int64_t>(ComputeSizeOnDisk(removedSize)));
          }
          if (pOutFsChanges && !removedFull.empty()) {
            pOutFsChanges->push_back(
                {FsChangeEvent::Type::Removed, std::move(removedFull), {}});
          }
          applied++;
        }
        continue;
      }

      uint32_t existingIdx = 0;
      if (_frnToIndex.find(key, existingIdx)) {
        std::wstring oldFull;
        if (pOutFsChanges) {
          oldFull = GetFullPathUnlocked(_entries[existingIdx]);
        }
        uint32_t oldPathId = _entries[existingIdx].pathId;
        ULONGLONG oldSize = _entries[existingIdx].fileSize;
        if (matchesActive(_entries[existingIdx])) {
          outAffectsQuery = true;
        }

        uint32_t newNameOff = 0;
        uint16_t newNameLen = 0;
        AppendNameUtf8Unlocked(ev.name, newNameOff, newNameLen);

        auto &entry = _entries[existingIdx];
        entry.nameOffset = newNameOff;
        entry.nameLen = newNameLen;
        entry.pathId = parentPathId;
        entry.attributes = ev.fileAttrs;
        entry.type = static_cast<uint8_t>(isDir ? FileType::Folder
                                                : FileType::NormalFile);
        entry.lastWriteTime = FileTimeToU64(ev.timestamp);

        std::wstring newFull;
        if (!isDir || pOutFsChanges) {
          newFull = GetFullPathUnlocked(entry);
        }

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          if (::GetFileAttributesExW(newFull.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            entry.fileSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            entry.lastWriteTime = FileTimeToU64(fad.ftLastWriteTime);
          }
        }

        if (matchesActive(entry)) {
          outAffectsQuery = true;
        }

        if (isDir) {
          uint32_t folderPid = 0;
          if (_folderFrnToPathId.find(key, folderPid)) {
            RenameOrMoveFolderByPathIdUnlocked(folderPid, driveIdx,
                                               parentPathId, newNameOff,
                                               newNameLen);
            if (hasActiveFilter)
              outAffectsQuery = true;
          } else {
            EnsureFolderNodeForUsnUnlocked(driveIdx, ev.frn, parentPathId,
                                           newNameOff, newNameLen);
          }
        } else {
          if (oldPathId != parentPathId) {
            if (oldSize > 0) {
              ApplyFolderDeltaUnlocked(
                  driveIdx, oldPathId, -static_cast<int64_t>(oldSize),
                  -static_cast<int64_t>(ComputeSizeOnDisk(oldSize)));
            }
            if (entry.fileSize > 0) {
              ApplyFolderDeltaUnlocked(
                  driveIdx, parentPathId, static_cast<int64_t>(entry.fileSize),
                  static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
            }
          } else if (entry.fileSize != oldSize) {
            ApplyFolderDeltaUnlocked(
                driveIdx, parentPathId,
                static_cast<int64_t>(entry.fileSize) -
                    static_cast<int64_t>(oldSize),
                static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)) -
                    static_cast<int64_t>(ComputeSizeOnDisk(oldSize)));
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
        uint32_t nameOff = 0;
        uint16_t nameLen = 0;
        AppendNameUtf8Unlocked(ev.name, nameOff, nameLen);

        CompactFileEntry entry;
        entry.fileId = ev.frn;
        entry.fileSize = 0;
        entry.lastWriteTime = FileTimeToU64(ev.timestamp);
        entry.nameOffset = nameOff;
        entry.pathId = parentPathId;
        entry.attributes = ev.fileAttrs;
        entry.nameLen = nameLen;
        entry.driveIdx = driveIdx;
        entry.type = static_cast<uint8_t>(isDir ? FileType::Folder
                                                : FileType::NormalFile);

        std::wstring addedFull;
        if (!isDir || pOutFsChanges) {
          addedFull = GetFullPathUnlocked(entry);
        }

        if (!isDir) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          if (::GetFileAttributesExW(addedFull.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            entry.fileSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            entry.lastWriteTime = FileTimeToU64(fad.ftLastWriteTime);
          }
          if (entry.fileSize > 0) {
            ApplyFolderDeltaUnlocked(
                driveIdx, parentPathId, static_cast<int64_t>(entry.fileSize),
                static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
          }
        } else {
          EnsureFolderNodeForUsnUnlocked(driveIdx, ev.frn, parentPathId,
                                         nameOff, nameLen);
        }

        if (matchesActive(entry)) {
          outAffectsQuery = true;
        }

        uint32_t newIdx = static_cast<uint32_t>(_entries.size());
        _entries.push_back(entry);
        _frnToIndex.insertOrAssign(key, newIdx);
        count = _entries.size();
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
      uint32_t idx = 0;
      if (_frnToIndex.find(key, idx)) {
        auto &entry = _entries[idx];
        if (entry.type != static_cast<uint8_t>(FileType::Folder)) {
          WIN32_FILE_ATTRIBUTE_DATA fad = {};
          std::wstring full = GetFullPathUnlocked(entry);
          if (::GetFileAttributesExW(full.c_str(), GetFileExInfoStandard,
                                     &fad)) {
            ULONGLONG newSize =
                (static_cast<ULONGLONG>(fad.nFileSizeHigh) << 32) |
                fad.nFileSizeLow;
            uint64_t newTime = FileTimeToU64(fad.ftLastWriteTime);
            if (entry.fileSize != newSize || entry.lastWriteTime != newTime) {
              if (entry.fileSize != newSize) {
                ApplyFolderDeltaUnlocked(
                    entry.driveIdx, entry.pathId,
                    static_cast<int64_t>(newSize) -
                        static_cast<int64_t>(entry.fileSize),
                    static_cast<int64_t>(ComputeSizeOnDisk(newSize)) -
                        static_cast<int64_t>(ComputeSizeOnDisk(entry.fileSize)));
              }
              entry.fileSize = newSize;
              entry.lastWriteTime = newTime;
              if (matchesActive(entry)) {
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
