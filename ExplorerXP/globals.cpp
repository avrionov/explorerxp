/* Copyright 2002-2021 Nikolay Avrionov. All Rights Reserved.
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

#include "stdafx.h"
#include "globals.h"
#include "ExplorerXP.h"
#include "MainFrm.h"
#include "ExplorerXPDoc.h"
#include "ExplorerXPView.h"
#include "SysImageList.h"
#include "DirSize.h"
#include "ThreadPool.h"
#include "SplitPath.h"
#include "FileFilter.h"
#include "shlwapi.h"
#include "Options.h"

#ifdef _DEBUG
#define new DEBUG_NEW
#undef THIS_FILE
static char THIS_FILE[] = __FILE__;
#endif

// CXWinVersion gWinVersion;

CDirSize dirs;
CThreadPool gPool;

CStatusBar *gpStatusBar;

UINT CF_PASTESUCCEEDED;
UINT CF_PERFORMEDDROPEFFECT;
UINT CF_PREFERREDDROPEFFECT;
UINT CF_LOGICALPERFORMEDDROPEFFECT;
UINT CF_FILENAME;
UINT CF_FILEDESCRIPTORW;
UINT CF_FILEDESCRIPTORA;
UINT CF_FILECONTENTS;

const TCHAR *CONST_MYCOMPUTER = _T("My Computer");
const TCHAR *CONST_RECYCLEBIN = _T("Recycle Bin");

extern CExplorerXPApp theApp;

CFilterMan gFilterMan;


CString csMyComputer;
int gnMyComputer;

CString csSoftwareLogPath;
CString csWindowsPrefetch;

UINT g_uCustomClipbrdFormat = RegisterClipboardFormat(
    _T("HARMONDALE_EXPLORER_XP_A6B726FB_793C_4ca1_81B7_C09F9A55EF86"));

void SureBackSlash(CString &cs) {
  if (cs.IsEmpty())
    return;

  if (cs[cs.GetLength() - 1] != '\\')
    cs += '\\';
}

void SureBackSlashEx(CString &cs) {
  if (cs.CompareNoCase(CONST_MYCOMPUTER) == 0)
    return;

  if (cs.CompareNoCase(CONST_RECYCLEBIN) == 0)
    return;

  SureBackSlash(cs);
}

bool IsDots(const TCHAR *dir_name) {
  if (dir_name[0] == _T('.'))
    if (dir_name[1] == _T('\0') ||
        (dir_name[1] == _T('.') && dir_name[2] == _T('\0')))
      return true;

  return false;
}

CExplorerXPView *GetCurrentView() {
  CFrameWnd *pWnd = (CFrameWnd *)AfxGetMainWnd();

  if (!pWnd)
    return NULL;

  CFrameWnd *pFrame = pWnd->GetActiveFrame();
  if (!pFrame)
    return NULL;

  CExplorerXPView *pView = (CExplorerXPView *)pFrame->GetActiveView();

  return pView;
}

void SetRoot(const TCHAR *root) {
  CExplorerXPView *pView = GetCurrentView();

  if (pView) {
    pView->Fill(root);
    // pView->SetFocus ();
  } else {
    OpenFolder(root);
  }
}

CImageList *GetSysImageList() { return &gSysImageList.m_ImageList; }

void StartSizeThread() {
  if (gPool.IsThreadWorking(CYCLER_THREAD))
    return;

  if (!IsNotInFOP())
    return;

  if (!dirs.IsStackEmpty()) {
    dirs.SortStack();
    gPool.StopThread(CYCLER_THREAD); // do a little cleanup first
    gPool.StartThread(CYCLER_THREAD, &dirs, &CDirSize::Cycler);
    //	dirs.Init ();
  }
}

void StopSizeThread() { 
    dirs.ClearStack(); 
    gPool.StopThread(CYCLER_THREAD);
}

bool GetDirSize(const TCHAR *parent_folder, const TCHAR *folder,
                ULONGLONG &size, ULONGLONG &sizeondisk, FILETIME &fTime) {
  return dirs.GetSize(parent_folder, folder, size, sizeondisk, fTime);
}

bool GetDirSizeLight(const TCHAR *parent_folder, const TCHAR *folder,
                     ULONGLONG &size, ULONGLONG &sizeondisk, FILETIME &fTime) {
  return dirs.GetSizeLight(parent_folder, folder, size, sizeondisk, fTime);
}

bool GetDirSizeLight(const TCHAR *folder, ULONGLONG &size,
                     ULONGLONG &sizeondisk, FILETIME &fTime) {
  return dirs.GetSizeLight(folder, size, sizeondisk, fTime);
}

void RegisterWindow(CExplorerXPView *pView) { dirs.AddWindow(pView); }

void UnRegisterWindow(CExplorerXPView *pView) { dirs.DeleteWindow(pView); }
void RegisterWindow(HWND hWnd) { dirs.AddWindow(hWnd); }

bool gbSync = true;

void SyncUI(const TCHAR *path) {
  if (!gbSync)
    return;

  CMainFrame *pFrame = ((CMainFrame *)AfxGetMainWnd());
  pFrame->m_AddressBar.SetFolder(path);
  if (CExplorerXPView *pView = GetCurrentView())
    pFrame->m_PatternMatchBar.SetPattern(pView->GetFilter());
  m_DriveTree.Find(path);
}

void DisableSync() { gbSync = false; }

void EnableSync() { gbSync = true; }

bool IsExist(const TCHAR *file) {
  if (GetFileAttributes(file) == INVALID_FILE_ATTRIBUTES)
    return false;
  return true;
}

bool IsDirectory(const TCHAR *file) {
  DWORD attribs = GetFileAttributes(file);

  if (attribs == INVALID_FILE_ATTRIBUTES)
    return false;

  if ((attribs & FILE_ATTRIBUTE_DIRECTORY) == FILE_ATTRIBUTE_DIRECTORY)
    return true;
  return false;
}

void RegisterShellClipboardFormats() {
  CF_PERFORMEDDROPEFFECT = RegisterClipboardFormat(CFSTR_PERFORMEDDROPEFFECT);
  CF_PREFERREDDROPEFFECT = RegisterClipboardFormat(CFSTR_PREFERREDDROPEFFECT);
  CF_LOGICALPERFORMEDDROPEFFECT =
      RegisterClipboardFormat(CFSTR_LOGICALPERFORMEDDROPEFFECT);
  CF_FILENAME = RegisterClipboardFormat(CFSTR_FILENAME);
  CF_FILEDESCRIPTORW = RegisterClipboardFormat(CFSTR_FILEDESCRIPTORW);
  CF_FILEDESCRIPTORA = RegisterClipboardFormat(CFSTR_FILEDESCRIPTORA);
  CF_FILECONTENTS = RegisterClipboardFormat(CFSTR_FILECONTENTS);
}

bool ReadDropEffect(COleDataObject *pObject, DROPEFFECT &dropEffect) {
  auto clipFormat = static_cast<CLIPFORMAT>(CF_PREFERREDDROPEFFECT);

  if (pObject->IsDataAvailable(clipFormat)) {
    HANDLE hGlobalDropEffect = pObject->GetGlobalData(clipFormat);
    if (hGlobalDropEffect != NULL) {
      DWORD *lpGlobalDropEffect = (DWORD *)GlobalLock(hGlobalDropEffect);
      if (lpGlobalDropEffect)
        dropEffect = (DROPEFFECT) * lpGlobalDropEffect;
      GlobalUnlock(hGlobalDropEffect);
      GlobalFree(hGlobalDropEffect);
      return true;
    }
  }
  return false;
}

bool ReadHDropData(COleDataObject *pObject, CSelRowArray &ar,
                   CString &source_folder) {
  source_folder.Empty();

  if (!pObject)
    return false;

  HGLOBAL hg = pObject->GetGlobalData(CF_HDROP);
  if (NULL == hg)
    return false;

  HDROP hdrop = (HDROP)GlobalLock(hg);
  if (NULL == hdrop) {
    GlobalFree(hg);
    return false;
  }

  UINT uNumFiles = DragQueryFile(hdrop, 0xFFFFFFFF, NULL, 0);

  TRACE("Drag NumFiles %d", uNumFiles);

  for (UINT uFile = 0; uFile < uNumFiles; uFile++) {
    UINT nLen = DragQueryFile(hdrop, uFile, NULL, 0);
    if (nLen == 0)
      continue;

    CString csTemp;
    LPTSTR pBuf = csTemp.GetBuffer(nLen + 1);
    UINT nCopied = DragQueryFile(hdrop, uFile, pBuf, nLen + 1);
    csTemp.ReleaseBuffer(nCopied);

    if (nCopied > 0) {
      if (source_folder.IsEmpty()) {
        int slashPos = csTemp.ReverseFind(_T('\\'));
        if (slashPos >= 0) {
          source_folder = csTemp.Left(slashPos + 1);
          SureBackSlash(source_folder);
        }
      }

      ar.push_back(CSelectRow(csTemp, _T("xoxo"), 1));
    }
  }

  GlobalUnlock(hg);
  GlobalFree(hg);

  return true;
}

bool HasVirtualFileData(COleDataObject *pObject) {
  if (!pObject)
    return false;

  if (CF_FILEDESCRIPTORW &&
      pObject->IsDataAvailable(static_cast<CLIPFORMAT>(CF_FILEDESCRIPTORW)))
    return true;

  if (CF_FILEDESCRIPTORA &&
      pObject->IsDataAvailable(static_cast<CLIPFORMAT>(CF_FILEDESCRIPTORA)))
    return true;

  return false;
}

static CString SanitizeVirtualRelativePath(const CString &rawPath) {
  CString input = rawPath;
  input.Replace(_T('/'), _T('\\'));

  CString result;
  int start = 0;
  while (start < input.GetLength()) {
    int slash = input.Find(_T('\\'), start);
    CString segment =
        (slash < 0) ? input.Mid(start) : input.Mid(start, slash - start);
    start = (slash < 0) ? input.GetLength() : slash + 1;

    segment.Trim();
    if (segment.IsEmpty() || segment == _T(".") || segment == _T(".."))
      continue;

    // Replace characters illegal in Windows filenames
    for (int i = 0; i < segment.GetLength(); ++i) {
      TCHAR ch = segment[i];
      if (ch < 32 || ch == _T(':') || ch == _T('*') || ch == _T('?') ||
          ch == _T('"') || ch == _T('<') || ch == _T('>') || ch == _T('|')) {
        segment.SetAt(i, _T('_'));
      }
    }
    segment.TrimRight(_T(". "));
    if (segment.IsEmpty())
      segment = _T("_");

    if (!result.IsEmpty())
      result += _T('\\');
    result += segment;
  }
  return result;
}

static CString MakeUniqueFilePath(const CString &desiredPath) {
  if (::GetFileAttributes(desiredPath) == INVALID_FILE_ATTRIBUTES)
    return desiredPath;

  int slashPos = desiredPath.ReverseFind(_T('\\'));
  CString dir = (slashPos >= 0) ? desiredPath.Left(slashPos + 1) : CString();
  CString fileName = (slashPos >= 0) ? desiredPath.Mid(slashPos + 1) : desiredPath;

  int dotPos = fileName.ReverseFind(_T('.'));
  CString stem = (dotPos > 0) ? fileName.Left(dotPos) : fileName;
  CString ext = (dotPos > 0) ? fileName.Mid(dotPos) : CString();

  for (int i = 1; i < 10000; ++i) {
    CString candidate;
    candidate.Format(_T("%s%s (%d)%s"), (LPCTSTR)dir, (LPCTSTR)stem, i,
                     (LPCTSTR)ext);
    if (::GetFileAttributes(candidate) == INVALID_FILE_ATTRIBUTES)
      return candidate;
  }
  return desiredPath;
}

static bool WriteStreamToFile(IStream *pStream, HANDLE hFile) {
  if (!pStream || hFile == INVALID_HANDLE_VALUE)
    return false;

  LARGE_INTEGER liZero = {};
  pStream->Seek(liZero, STREAM_SEEK_SET, NULL);

  BYTE buffer[65536];
  for (;;) {
    ULONG cbRead = 0;
    HRESULT hr = pStream->Read(buffer, sizeof(buffer), &cbRead);
    if (FAILED(hr))
      return false;
    if (cbRead == 0)
      break;

    DWORD cbWritten = 0;
    if (!::WriteFile(hFile, buffer, cbRead, &cbWritten, NULL) ||
        cbWritten != cbRead) {
      return false;
    }
    if (hr == S_FALSE)
      break;
  }
  return true;
}

bool DropVirtualFiles(COleDataObject *pObject, const TCHAR *destFolder) {
  if (!pObject || !destFolder || !destFolder[0])
    return false;

  CString baseDir = destFolder;
  SureBackSlash(baseDir);
  if (!IsDirectory(baseDir))
    return false;

  IDataObject *pDataObj = pObject->GetIDataObject(FALSE);
  if (!pDataObj)
    return false;

  bool isWide = false;
  STGMEDIUM stgDesc = {};
  FORMATETC feDesc = {};
  feDesc.dwAspect = DVASPECT_CONTENT;
  feDesc.lindex = -1;
  feDesc.tymed = TYMED_HGLOBAL;

  if (CF_FILEDESCRIPTORW) {
    feDesc.cfFormat = static_cast<CLIPFORMAT>(CF_FILEDESCRIPTORW);
    if (SUCCEEDED(pDataObj->GetData(&feDesc, &stgDesc))) {
      isWide = true;
    }
  }
  if (!isWide && CF_FILEDESCRIPTORA) {
    feDesc.cfFormat = static_cast<CLIPFORMAT>(CF_FILEDESCRIPTORA);
    if (FAILED(pDataObj->GetData(&feDesc, &stgDesc))) {
      return false;
    }
  } else if (!isWide) {
    return false;
  }

  void *pLockedDesc = ::GlobalLock(stgDesc.hGlobal);
  if (!pLockedDesc) {
    ::ReleaseStgMedium(&stgDesc);
    return false;
  }

  UINT cItems = 0;
  if (isWide)
    cItems = static_cast<FILEGROUPDESCRIPTORW *>(pLockedDesc)->cItems;
  else
    cItems = static_cast<FILEGROUPDESCRIPTORA *>(pLockedDesc)->cItems;

  bool anySucceeded = false;

  for (UINT i = 0; i < cItems; ++i) {
    DWORD dwFlags = 0;
    DWORD dwAttributes = 0;
    FILETIME ftCreate = {};
    FILETIME ftWrite = {};
    ULONGLONG fileSize = 0;
    bool hasSize = false;
    CString rawName;

    if (isWide) {
      const FILEDESCRIPTORW &fd =
          static_cast<FILEGROUPDESCRIPTORW *>(pLockedDesc)->fgd[i];
      dwFlags = fd.dwFlags;
      dwAttributes = fd.dwFileAttributes;
      ftCreate = fd.ftCreationTime;
      ftWrite = fd.ftLastWriteTime;
      if (dwFlags & FD_FILESIZE) {
        fileSize = (static_cast<ULONGLONG>(fd.nFileSizeHigh) << 32) |
                   fd.nFileSizeLow;
        hasSize = true;
      }
      rawName = fd.cFileName;
    } else {
      const FILEDESCRIPTORA &fd =
          static_cast<FILEGROUPDESCRIPTORA *>(pLockedDesc)->fgd[i];
      dwFlags = fd.dwFlags;
      dwAttributes = fd.dwFileAttributes;
      ftCreate = fd.ftCreationTime;
      ftWrite = fd.ftLastWriteTime;
      if (dwFlags & FD_FILESIZE) {
        fileSize = (static_cast<ULONGLONG>(fd.nFileSizeHigh) << 32) |
                   fd.nFileSizeLow;
        hasSize = true;
      }
      rawName = CString(fd.cFileName);
    }

    CString relPath = SanitizeVirtualRelativePath(rawName);
    if (relPath.IsEmpty())
      continue;

    CString fullPath = baseDir + relPath;

    if ((dwFlags & FD_ATTRIBUTES) &&
        (dwAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
      int dirRes = ::SHCreateDirectoryEx(NULL, fullPath, NULL);
      if (dirRes == ERROR_SUCCESS || dirRes == ERROR_ALREADY_EXISTS ||
          dirRes == ERROR_FILE_EXISTS) {
        anySucceeded = true;
      }
      continue;
    }

    int lastSlash = fullPath.ReverseFind(_T('\\'));
    if (lastSlash > 0) {
      CString parentDir = fullPath.Left(lastSlash);
      ::SHCreateDirectoryEx(NULL, parentDir, NULL);
    }

    fullPath = MakeUniqueFilePath(fullPath);

    FORMATETC feContent = {};
    feContent.cfFormat = static_cast<CLIPFORMAT>(CF_FILECONTENTS);
    feContent.dwAspect = DVASPECT_CONTENT;
    feContent.lindex = static_cast<LONG>(i);
    feContent.tymed = TYMED_ISTREAM | TYMED_HGLOBAL | TYMED_ISTORAGE;

    STGMEDIUM stgContent = {};
    if (FAILED(pDataObj->GetData(&feContent, &stgContent))) {
      continue;
    }

    bool wroteFile = false;

    if (stgContent.tymed == TYMED_ISTORAGE && stgContent.pstg) {
      IStorage *pDestStg = NULL;
      HRESULT hrStg = ::StgCreateDocfile(
          fullPath, STGM_CREATE | STGM_READWRITE | STGM_SHARE_EXCLUSIVE, 0,
          &pDestStg);
      if (SUCCEEDED(hrStg) && pDestStg) {
        if (SUCCEEDED(stgContent.pstg->CopyTo(0, NULL, NULL, pDestStg))) {
          pDestStg->Commit(STGC_DEFAULT);
          wroteFile = true;
        }
        pDestStg->Release();
      }
    } else if (stgContent.tymed == TYMED_ISTREAM && stgContent.pstm) {
      HANDLE hFile = ::CreateFile(fullPath, GENERIC_WRITE, 0, NULL,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
      if (hFile != INVALID_HANDLE_VALUE) {
        wroteFile = WriteStreamToFile(stgContent.pstm, hFile);
        if (wroteFile && ((dwFlags & FD_CREATETIME) || (dwFlags & FD_WRITESTIME))) {
          ::SetFileTime(hFile, (dwFlags & FD_CREATETIME) ? &ftCreate : NULL,
                        NULL, (dwFlags & FD_WRITESTIME) ? &ftWrite : NULL);
        }
        ::CloseHandle(hFile);
        if (!wroteFile)
          ::DeleteFile(fullPath);
      }
    } else if (stgContent.tymed == TYMED_HGLOBAL && stgContent.hGlobal) {
      const BYTE *pBytes =
          static_cast<const BYTE *>(::GlobalLock(stgContent.hGlobal));
      if (pBytes) {
        SIZE_T globalSize = ::GlobalSize(stgContent.hGlobal);
        ULONGLONG bytesToWrite =
            (hasSize && fileSize <= globalSize) ? fileSize : globalSize;
        HANDLE hFile = ::CreateFile(fullPath, GENERIC_WRITE, 0, NULL,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (hFile != INVALID_HANDLE_VALUE) {
          wroteFile = true;
          ULONGLONG offset = 0;
          while (offset < bytesToWrite) {
            ULONGLONG remaining = bytesToWrite - offset;
            DWORD chunk = static_cast<DWORD>(
                remaining < 0x10000000ULL ? remaining : 0x10000000ULL);
            DWORD cbWritten = 0;
            if (!::WriteFile(hFile, pBytes + offset, chunk, &cbWritten, NULL) ||
                cbWritten != chunk) {
              wroteFile = false;
              break;
            }
            offset += cbWritten;
          }
          if (wroteFile &&
              ((dwFlags & FD_CREATETIME) || (dwFlags & FD_WRITESTIME))) {
            ::SetFileTime(hFile, (dwFlags & FD_CREATETIME) ? &ftCreate : NULL,
                          NULL, (dwFlags & FD_WRITESTIME) ? &ftWrite : NULL);
          }
          ::CloseHandle(hFile);
          if (!wroteFile)
            ::DeleteFile(fullPath);
        }
        ::GlobalUnlock(stgContent.hGlobal);
      }
    }

    ::ReleaseStgMedium(&stgContent);

    if (wroteFile) {
      if ((dwFlags & FD_ATTRIBUTES) && dwAttributes != 0) {
        DWORD safeAttribs =
            dwAttributes &
            (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN |
             FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE);
        if (safeAttribs)
          ::SetFileAttributes(fullPath, safeAttribs);
      }
      anySucceeded = true;
    }
  }

  ::GlobalUnlock(stgDesc.hGlobal);
  ::ReleaseStgMedium(&stgDesc);

  return anySucceeded;
}

CString XFormatNumber(LPCTSTR lpszNumber, int nFracDigits) {
  ASSERT(lpszNumber);
  ASSERT(lpszNumber[0] != 0);

  CString str = lpszNumber;

  NUMBERFMT nf;
  memset(&nf, 0, sizeof(nf));

  const int kBuffSize = 10;

  _TCHAR szBuffer[kBuffSize];
  _TCHAR szDecSep[kBuffSize];
  _TCHAR szThousandsSep[kBuffSize];

  // set decimal separator string from locale default
  GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, szDecSep, kBuffSize);
  nf.lpDecimalSep = szDecSep;

  // set thousand separator string from locale default
  GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, szThousandsSep,
                kBuffSize);
  nf.lpThousandSep = szThousandsSep;

  // set leading zeroes from locale default
  GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_ILZERO, szBuffer, kBuffSize);
  nf.LeadingZero = _ttoi(szBuffer);

  // set grouping of digits from locale default
  GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SGROUPING, szBuffer, kBuffSize);
  nf.Grouping = _ttoi(szBuffer);

  // set negative number mode from locale default
  GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_INEGNUMBER, szBuffer, kBuffSize);
  nf.NegativeOrder = _ttoi(szBuffer);

  int dp = nFracDigits;

  if (dp == -1) {
    // set number of fractional digits from input string
    CString strDecSep = szDecSep;
    dp = str.Find(szDecSep);
    dp = (dp == -1) ? 0 : str.GetLength() - dp - strDecSep.GetLength();
  }
  nf.NumDigits = dp;

  int nSize = static_cast<int>((_tcslen(lpszNumber)) * 3) + 100;
  _TCHAR *pszFormattedNumber = new _TCHAR[nSize];
  ASSERT(pszFormattedNumber);

  if (GetNumberFormat(LOCALE_USER_DEFAULT, 0, lpszNumber, &nf,
                      pszFormattedNumber, nSize - 1)) {
    str = pszFormattedNumber;
  }

  if (pszFormattedNumber)
    delete[] pszFormattedNumber;

  return str;
}

CString size_to_string(ULONGLONG size) {
  TCHAR buf[128];
  switch (gOptions.m_SizeIn) {
  case SIZE_IN_BYTES: {
    int k = 1;
    int max_chars = 127;
    memset(buf, _T(' '), max_chars - 1);
    buf[max_chars - 1] = 0;

    if (size)
      while (size) {
        buf[max_chars - k - 1] = (TCHAR)(size % 10) + _T('0');
        size /= 10;
        k++;
      }
    else {
      buf[max_chars - k - 1] = _T('0');
      k++;
    }

    // return (LPCTSTR) & buf[max_chars - k];
    return XFormatNumber((LPCTSTR) & buf[max_chars - k], -1);
  } break;

  case SIZE_IN_KBYTES:
    StrFormatKBSize(size, buf, 127);
    break;
  default:
    StrFormatByteSize64(size, buf, 127);
    break;
  }
  return buf;
}

CString GetDrive(const TCHAR *path) {
  TCHAR drive[_MAX_DRIVE];
  TCHAR dir[_MAX_DIR];
  TCHAR fname[_MAX_FNAME];
  TCHAR ext[_MAX_EXT];

  _tsplitpath(path, drive, dir, fname, ext);

  return CString(drive);
}

HICON GetSpecialFolderSmallIcon(int nFolder) {
  ITEMIDLIST *pidl_folder;

  if (SHGetSpecialFolderLocation(NULL, nFolder, &pidl_folder) != NOERROR)
    return NULL;

  SHFILEINFO sfi;

  if (!SHGetFileInfo((LPCTSTR)pidl_folder, 0, &sfi, sizeof(sfi),
                     SHGFI_PIDL | SHGFI_SYSICONINDEX | SHGFI_SMALLICON))
    return NULL;

  CImageList *pImgList = GetSysImageList();
  int x, y;

  ImageList_GetIconSize(pImgList->m_hImageList, &x, &y);

  return pImgList->ExtractIcon(sfi.iIcon);
}

void OpenFolder(const TCHAR *folder_name) {
  CMainFrame *pFrame = (CMainFrame *)AfxGetMainWnd();

  if (pFrame->m_wndDocSelector.SelectDocument(folder_name))
    return;

  theApp.OpenDocumentFile(folder_name);
}

void DoMyComputerMenu(NMHDR *pNotifyStruct) {
  CMenu menu;
  CMenu *pPopup;

  NMTOOLBAR *pNMToolBar = (NMTOOLBAR *)pNotifyStruct;

  VERIFY(menu.LoadMenu(IDR_MYCOMPUTER));
  pPopup = menu.GetSubMenu(0);

  if (pPopup != 0) {
    CRect rc;
    ::SendMessage(pNMToolBar->hdr.hwndFrom, TB_GETRECT, pNMToolBar->iItem,
                  (LPARAM) & rc);
    rc.top = rc.bottom;
    ::ClientToScreen(pNMToolBar->hdr.hwndFrom, &rc.TopLeft());

    pPopup->SetDefaultItem(ID_MYCOMPUTER);
    pPopup->TrackPopupMenu(TPM_LEFTALIGN | TPM_LEFTBUTTON, rc.left, rc.top,
                           AfxGetMainWnd());
  }
}

void DoRecycleMenu(NMHDR *pNotifyStruct) {
  CMenu menu;
  CMenu *pPopup;

  NMTOOLBAR *pNMToolBar = (NMTOOLBAR *)pNotifyStruct;

  VERIFY(menu.LoadMenu(IDR_RECYCLE));
  pPopup = menu.GetSubMenu(0);

  if (pPopup != 0) {
    CRect rc;
    ::SendMessage(pNMToolBar->hdr.hwndFrom, TB_GETRECT, pNMToolBar->iItem,
                  (LPARAM) & rc);
    rc.top = rc.bottom;
    ::ClientToScreen(pNMToolBar->hdr.hwndFrom, &rc.TopLeft());

    pPopup->SetDefaultItem(ID_RECYCLEBIN);
    pPopup->TrackPopupMenu(TPM_LEFTALIGN | TPM_LEFTBUTTON, rc.left, rc.top,
                           AfxGetMainWnd());
  }
}

HRESULT CreateLink(LPCTSTR lpszPathObj, LPCTSTR lpszPathLink,
                   LPCTSTR lpszDesc) {
  HRESULT hres;
  IShellLink *psl;

  // Get a pointer to the IShellLink interface.
  hres = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                          IID_IShellLink, (LPVOID *)&psl);

  if (SUCCEEDED(hres)) {
    IPersistFile *ppf;

    // Set the path to the shortcut target and add the
    // description.
    psl->SetPath(lpszPathObj);
    if (lpszDesc)
      psl->SetDescription(lpszDesc);

    // Query IShellLink for the IPersistFile interface for saving the
    // shortcut in persistent storage.
    hres = psl->QueryInterface(IID_IPersistFile, (LPVOID *)&ppf);

    if (SUCCEEDED(hres)) {
      WCHAR wsz[MAX_PATH];

// Ensure that the string is Unicode.
#ifdef _UNICODE
      _tcscpy(wsz, lpszPathLink);
#else
      MultiByteToWideChar(CP_ACP, 0, lpszPathLink, -1, wsz, MAX_PATH);
#endif

      // Save the link by calling IPersistFile::Save.
      hres = ppf->Save(wsz, TRUE);
      ppf->Release();
    }
    psl->Release();
  }
  return hres;
}

bool CreateShortcuts(CSelRowArray &ar, const TCHAR *dest_folder) {
  TCHAR shortcut_name[MAX_PATH];
  BOOL bMustCopy;

  for (unsigned int i = 0; i < ar.size(); i++) {
    if (SHGetNewLinkInfo(ar[i].m_Path, dest_folder, shortcut_name, &bMustCopy,
                         SHGNLI_PREFIXNAME))
      CreateLink(ar[i].m_Path, shortcut_name, NULL);
  }
  return false;
}

TCHAR *AllocateNullPaths(CSelRowArray &ar, int &buf_size) {
  buf_size = 0;

  if (ar.size() == NULL)
    return NULL;

  for (unsigned int i = 0; i < ar.size(); i++)
    buf_size += ar[i].m_Path.GetLength() + 1;

  buf_size += 1; // the last NULL;

  TCHAR *pFrom = new TCHAR[buf_size];

  TCHAR *ptr = pFrom;
  buf_size *= sizeof(TCHAR);

  memset(pFrom, 0, buf_size);

  for (unsigned i = 0; i < ar.size(); i++) {
    _tcscpy(ptr, (LPCTSTR)ar[i].m_Path);
    ptr += ar[i].m_Path.GetLength() + 1;
  }

  return pFrom;
}

TCHAR *AllocateNullPath(const TCHAR *str, int &buf_size) {
  buf_size = (static_cast<int>(_tcsclen(str)) + 2) * sizeof(TCHAR);

  TCHAR *pFrom = new TCHAR[buf_size];

  TCHAR *ptr = pFrom;

  memset(pFrom, 0, buf_size);

  _tcscpy(ptr, str);

  return pFrom;
}

UINT __cdecl FileOperationInternal(LPVOID info) {
  AddFOPThread();
  HRESULT hrCom = ::CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

  SHFILEOPSTRUCT *fo = (SHFILEOPSTRUCT *)info;
  auto ret = SHFileOperation(fo);

  if (ret != 0) {
    // Optional: Trace or handle the shell file operation error code
    TRACE(_T("SHFileOperation failed with code: %d\n"), ret);
  }

  delete[](TCHAR *)fo->pFrom;

  if (fo->pTo)
    delete[](TCHAR *)fo->pTo;

  delete fo;

  if (SUCCEEDED(hrCom))
    ::CoUninitialize();

  RemoveFOPThread();

  return TRUE;
}

bool FileOperation(CWnd *pWnd, CSelRowArray &ar, UINT wFunc,
                   FILEOP_FLAGS fFlags, const TCHAR *pTo) {
  if (ar.size() == 0)
    return false;

  int size = 0;

  TCHAR *pFrom = AllocateNullPaths(ar, size);

  SHFILEOPSTRUCT *fo = new SHFILEOPSTRUCT();

  if (pWnd && ::IsWindow(pWnd->GetSafeHwnd()))
    fo->hwnd = pWnd->GetSafeHwnd();
  else if (AfxGetMainWnd() && ::IsWindow(AfxGetMainWnd()->GetSafeHwnd()))
    fo->hwnd = AfxGetMainWnd()->GetSafeHwnd();
  else
    fo->hwnd = NULL;

  fo->wFunc = wFunc;
  fo->fFlags = fFlags;
  fo->pFrom = pFrom;
  if (pTo) {
    int toSize = 0;
    fo->pTo = AllocateNullPath(pTo, toSize);
  } else {
    fo->pTo = NULL;
  }

  fo->lpszProgressTitle = NULL;

  AfxBeginThread(FileOperationInternal, (LPVOID)fo);

  return true;
}

bool IsSubFolder(const TCHAR *folder1, const TCHAR *folder2) {
  if (!folder1 || !folder2 || !folder1[0] || !folder2[0])
    return false;

  CString fld1 = folder1;
  CString fld2 = folder2;

  fld1.MakeLower();
  fld2.MakeLower();

  fld1.TrimRight(_T('\\'));
  fld2.TrimRight(_T('\\'));

  if (fld2.IsEmpty())
    return false;

  if (fld1 == fld2)
    return true;

  if (fld1.GetLength() > fld2.GetLength() &&
      _tcsncmp(fld1, fld2, fld2.GetLength()) == 0 &&
      fld1[fld2.GetLength()] == _T('\\')) {
    return true;
  }

  return false;
}

void LastErrorMessage() {
  LPVOID lpMsgBuf;
  FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                    FORMAT_MESSAGE_IGNORE_INSERTS,
                NULL, GetLastError(),
                MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), // Default language
                (LPTSTR) & lpMsgBuf, 0, NULL);
  AfxMessageBox((LPCTSTR)lpMsgBuf, MB_OK | MB_ICONINFORMATION);
  LocalFree(lpMsgBuf);
}

void CopyToClipboard(CSelRowArray &ar, DWORD effect) {

  HANDLE hGlobalDropEffect, hGlobalDrop, hGlobalFileName;
  BYTE *lpGlobalDrop, *lpGlobalFileName;
  DWORD *lpGlobalDropEffect;
  DROPFILES df = {};
    
  if (ar.size() == NULL)
    return;

  if (!OpenClipboard(AfxGetMainWnd()->GetSafeHwnd()))
    return;

  if (!EmptyClipboard())
    return;

  hGlobalDropEffect = GlobalAlloc(GHND, sizeof(DWORD));

  if (hGlobalDropEffect != NULL) {
    lpGlobalDropEffect = (DWORD *)GlobalLock(hGlobalDropEffect);
    *lpGlobalDropEffect = effect;
    GlobalUnlock(hGlobalDropEffect);

	int size = 0;
    TCHAR* data = AllocateNullPaths(ar, size);
    hGlobalDrop = GlobalAlloc(GHND, size + sizeof(df));

    if (hGlobalDrop != NULL) {
      lpGlobalDrop = (BYTE *)GlobalLock(hGlobalDrop);
      df.pFiles = sizeof(df);

      df.fWide = 1;

      memcpy(lpGlobalDrop, &df, sizeof(df));

      lpGlobalDrop += sizeof(df);

      memcpy(lpGlobalDrop, data, size);

      GlobalUnlock(hGlobalDrop);

      hGlobalFileName = GlobalAlloc(GHND, size);
      if (hGlobalFileName != NULL) {
        lpGlobalFileName = (BYTE *)GlobalLock(hGlobalFileName);
        memcpy(lpGlobalFileName, data, size);
        GlobalUnlock(hGlobalFileName);
      }
      // Copie dans le presse-papiers
      SetClipboardData(CF_PREFERREDDROPEFFECT, hGlobalDropEffect);
      SetClipboardData(CF_HDROP, hGlobalDrop);
      SetClipboardData(CF_FILENAME, hGlobalFileName);
      delete[] data;
    }
  }
  CloseClipboard();
}

void LoadFilters() { gFilterMan.load(); }

void SaveFilters() { gFilterMan.save(); }

void GetExePath(CString &cs) {
  TCHAR f_name[256];
  TCHAR drive[5];
  TCHAR dir[256];
  TCHAR name[50];
  TCHAR ext[10];

  GetModuleFileName(AfxGetInstanceHandle(), f_name, sizeof(f_name));
  _tsplitpath(f_name, drive, dir, name, ext);
  _tmakepath(f_name, drive, dir, EMPTYSTR, EMPTYSTR);
  cs = f_name;
}

void TabFrom(int idView, int idDirection) {
  CMainFrame *pWnd = (CMainFrame *)AfxGetMainWnd();

  if (!pWnd)
    return;

  pWnd->TabFrom(idView, idDirection);
}


char *GetLocalFile(const char *new_name, const char *new_ext) {
  static CHAR f_name[_SPLIT_MAX_PATH];
  CHAR drive[_SPLIT_MAX_DRIVE];
  CHAR dir[_SPLIT_MAX_DIR];
  CHAR name[_SPLIT_MAX_FNAME];
  CHAR ext[_SPLIT_MAX_EXT];

  GetModuleFileNameA(AfxGetInstanceHandle(), f_name, sizeof(f_name));
  _splitpath(f_name, drive, dir, name, ext);
  _makepath(f_name, drive, dir, new_name, new_ext);
  return f_name;
}

DROPEFFECT CalcDropEffect(CSelRowArray &ar, const TCHAR *root,
                          const TCHAR *drop_source, DWORD dwKeyState) {
  DROPEFFECT dwEffect;

  // if (!ar.size ())
  //	return DROPEFFECT_NONE;

  if ((dwKeyState & MK_ALT) == MK_ALT)
    dwEffect = DROPEFFECT_LINK;
  else if ((dwKeyState & MK_CONTROL) == MK_CONTROL)
    dwEffect = DROPEFFECT_COPY;
  else if ((dwKeyState & MK_SHIFT) == MK_SHIFT)
    dwEffect = DROPEFFECT_MOVE;
  else {
    if (!ar.size())
      return DROPEFFECT_COPY;

    CString d1 = GetDrive(root);
    CString d2 = GetDrive(drop_source);

    if (d1.CompareNoCase(d2) == 0)
      dwEffect = DROPEFFECT_MOVE;
    else
      dwEffect = DROPEFFECT_COPY;
  }

  if (dwEffect == DROPEFFECT_MOVE)
    if (_tcsicmp(root, drop_source) == 0)
      return DROPEFFECT_NONE;

  if ((dwEffect == DROPEFFECT_MOVE) || (dwEffect == DROPEFFECT_COPY))
    for (unsigned int i = 0; i < ar.size(); i++) {
      if (IsSubFolder(root, ar[i].m_Path))
        return DROPEFFECT_NONE;
    }
  return dwEffect;
}

void CopyTextToClip(CString &cs) {
  if (AfxGetMainWnd()->OpenClipboard()) {
    EmptyClipboard();
    HGLOBAL hText = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE,
                                (cs.GetLength() + 1) * sizeof(TCHAR));
    if (hText != NULL) {
      TCHAR *ptr = (TCHAR *)GlobalLock(hText);
      _tcscpy(ptr, cs);
      GlobalUnlock(hText);
      SetClipboardData(CF_UNICODETEXT, hText);
      CloseClipboard();
      GlobalFree(hText);
    }
  }
}

static LONG volatile lFOPS = 0;
void AddFOPThread() { InterlockedIncrement(&lFOPS); }

void RemoveFOPThread() { InterlockedDecrement(&lFOPS); }

bool IsNotInFOP() {
  if (InterlockedCompareExchange(&lFOPS, 0, 0) == 0)
    return true;

  return false;
}

void InitSoftwareLogPath() {
  TCHAR szPath[MAX_PATH];

  if (SUCCEEDED(SHGetFolderPath(NULL, CSIDL_SYSTEM, NULL, SHGFP_TYPE_CURRENT,
                                szPath))) {
    csSoftwareLogPath = szPath;
    SureBackSlash(csSoftwareLogPath);
    csSoftwareLogPath += _T("config\\software.LOG");
    // "C:\WINDOWS\system32\config\software.LOG"
  }

  if (SUCCEEDED(SHGetFolderPath(NULL, CSIDL_WINDOWS, NULL, SHGFP_TYPE_CURRENT,
                                szPath))) {
    csWindowsPrefetch = szPath;
    SureBackSlash(csWindowsPrefetch);
    csWindowsPrefetch += _T("Prefetch");
    // "C:\WINDOWS\system32\config\software.LOG"
  }
}

bool ifNotJunctionPoint(DWORD fAttribs) {
  if (((fAttribs & FILE_ATTRIBUTE_REPARSE_POINT) ==
       FILE_ATTRIBUTE_REPARSE_POINT) &&
      ((fAttribs & FILE_ATTRIBUTE_HIDDEN) == FILE_ATTRIBUTE_HIDDEN) &&
      ((fAttribs & FILE_ATTRIBUTE_SYSTEM) == FILE_ATTRIBUTE_SYSTEM))
    return false;

  return true;
}

bool ifNotJunctionPoint(CFileFind &ff) {

  if (ff.MatchesMask(FILE_ATTRIBUTE_REPARSE_POINT) &&
      ff.MatchesMask(FILE_ATTRIBUTE_HIDDEN) &&
      ff.MatchesMask(FILE_ATTRIBUTE_SYSTEM))
    return false;

  return true;
}

typedef DWORD HLSCOLOR;
#define HLS(h, l, s)                                                           \
  ((HLSCOLOR)(((BYTE)(h) | ((WORD)((BYTE)(l)) << 8)) |                         \
              (((DWORD)(BYTE)(s)) << 16)))

///////////////////////////////////////////////////////////////////////////////
#define HLS_H(hls) ((BYTE)(hls))
#define HLS_L(hls) ((BYTE)(((WORD)(hls)) >> 8))
#define HLS_S(hls) ((BYTE)((hls) >> 16))

HLSCOLOR RGB2HLS(COLORREF rgb) {
  unsigned char minval =
      min(GetRValue(rgb), min(GetGValue(rgb), GetBValue(rgb)));
  unsigned char maxval =
      max(GetRValue(rgb), max(GetGValue(rgb), GetBValue(rgb)));
  float mdiff = float(maxval) - float(minval);
  float msum = float(maxval) + float(minval);

  float luminance = msum / 510.0f;
  float saturation = 0.0f;
  float hue = 0.0f;

  if (maxval != minval) {
    float rnorm = (maxval - GetRValue(rgb)) / mdiff;
    float gnorm = (maxval - GetGValue(rgb)) / mdiff;
    float bnorm = (maxval - GetBValue(rgb)) / mdiff;

    saturation =
        (luminance <= 0.5f) ? (mdiff / msum) : (mdiff / (510.0f - msum));

    if (GetRValue(rgb) == maxval)
      hue = 60.0f * (6.0f + bnorm - gnorm);
    if (GetGValue(rgb) == maxval)
      hue = 60.0f * (2.0f + rnorm - bnorm);
    if (GetBValue(rgb) == maxval)
      hue = 60.0f * (4.0f + gnorm - rnorm);
    if (hue > 360.0f)
      hue = hue - 360.0f;
  }
  return HLS((hue * 255) / 360, luminance * 255, saturation * 255);
}

///////////////////////////////////////////////////////////////////////////////
static BYTE _ToRGB(float rm1, float rm2, float rh) {
  if (rh > 360.0f)
    rh -= 360.0f;
  else if (rh < 0.0f)
    rh += 360.0f;

  if (rh < 60.0f)
    rm1 = rm1 + (rm2 - rm1) * rh / 60.0f;
  else if (rh < 180.0f)
    rm1 = rm2;
  else if (rh < 240.0f)
    rm1 = rm1 + (rm2 - rm1) * (240.0f - rh) / 60.0f;

  return (BYTE)(rm1 * 255);
}

///////////////////////////////////////////////////////////////////////////////
COLORREF HLS2RGB(HLSCOLOR hls) {
  float hue = ((int)HLS_H(hls) * 360) / 255.0f;
  float luminance = HLS_L(hls) / 255.0f;
  float saturation = HLS_S(hls) / 255.0f;

  if (saturation == 0.0f) {
    return RGB(HLS_L(hls), HLS_L(hls), HLS_L(hls));
  }
  float rm1, rm2;

  if (luminance <= 0.5f)
    rm2 = luminance + luminance * saturation;
  else
    rm2 = luminance + saturation - luminance * saturation;
  rm1 = 2.0f * luminance - rm2;
  BYTE red = _ToRGB(rm1, rm2, hue + 120.0f);
  BYTE green = _ToRGB(rm1, rm2, hue);
  BYTE blue = _ToRGB(rm1, rm2, hue - 120.0f);

  return RGB(red, green, blue);
}

///////////////////////////////////////////////////////////////////////////////
COLORREF HLS_TRANSFORM(COLORREF rgb, int percent_L, int percent_S) {
  HLSCOLOR hls = RGB2HLS(rgb);
  BYTE h = HLS_H(hls);
  BYTE l = HLS_L(hls);
  BYTE s = HLS_S(hls);

  if (percent_L > 0) {
    l = BYTE(l + ((255 - l) * percent_L) / 100);
  } else if (percent_L < 0) {
    l = BYTE((l * (100 + percent_L)) / 100);
  }
  if (percent_S > 0) {
    s = BYTE(s + ((255 - s) * percent_S) / 100);
  } else if (percent_S < 0) {
    s = BYTE((s * (100 + percent_S)) / 100);
  }
  return HLS2RGB(HLS(h, l, s));
}

void gradientFill(CDC *pDC, RECT rc, COLORREF clrStart, COLORREF clrEnd,
                  bool bHorizontal) {

  GRADIENT_RECT gRect;
  TRIVERTEX vert[2];
  vert[0].x = rc.left;
  vert[0].y = rc.top;
  vert[0].Red = MAKEWORD(0, GetRValue(clrStart));
  vert[0].Green = MAKEWORD(0, GetGValue(clrStart));
  vert[0].Blue = MAKEWORD(0, GetBValue(clrStart));
  vert[0].Alpha = 0x0000;

  vert[1].x = rc.right;
  vert[1].y = rc.bottom;
  vert[1].Red = MAKEWORD(0, GetRValue(clrEnd));
  vert[1].Green = MAKEWORD(0, GetGValue(clrEnd));
  vert[1].Blue = MAKEWORD(0, GetBValue(clrEnd));
  vert[1].Alpha = 0x0000;

  gRect.UpperLeft = 0;
  gRect.LowerRight = 1;

  // Using this will require explicit linking to msimg32.lib

  pDC->GradientFill(vert, 2, &gRect, 1,
                    bHorizontal ? GRADIENT_FILL_RECT_H : GRADIENT_FILL_RECT_V);
}

bool isWindowsXPorLater() {

    
    OSVERSIONINFOEX osvi;
    DWORDLONG dwlConditionMask = 0;
    BYTE op = VER_GREATER_EQUAL;

    // Initialize the OSVERSIONINFOEX structure.

    ZeroMemory(&osvi, sizeof(OSVERSIONINFOEX));
    osvi.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEX);
    osvi.dwMajorVersion = 5;
    osvi.dwMinorVersion = 1;
    osvi.wServicePackMajor = 0;
    osvi.wServicePackMinor = 0;

    // Initialize the condition mask.

    VER_SET_CONDITION(dwlConditionMask, VER_MAJORVERSION, op);
    VER_SET_CONDITION(dwlConditionMask, VER_MINORVERSION, op);
    VER_SET_CONDITION(dwlConditionMask, VER_SERVICEPACKMAJOR, op);
    VER_SET_CONDITION(dwlConditionMask, VER_SERVICEPACKMINOR, op);

    // Perform the test.

    return VerifyVersionInfo(
        &osvi,
        VER_MAJORVERSION | VER_MINORVERSION |
        VER_SERVICEPACKMAJOR | VER_SERVICEPACKMINOR,
        dwlConditionMask);
    
}