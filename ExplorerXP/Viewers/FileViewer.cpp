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
#include "FileViewer.h"
#include "globals.h"
#include "ClipboardFiles.h"
#include "Options.h"
#include "FileShellAttributes.h"
#include "TextUtil.h"
#include <shlwapi.h>

#ifdef _DEBUG
#undef THIS_FILE
static char THIS_FILE[] = __FILE__;
#define new DEBUG_NEW
#endif

static const TCHAR *Headers[] = { _T("Name"),          _T("Size"),
                                  _T("Size on Disk"),  _T("Type"),
                                  _T("Date Modified"), _T("Attributes"),
                                  EMPTYSTR };

struct SortByName {

  SortByName(bool bAscending) : m_bAscending(bAscending) {}
  bool operator()(CFileInfo &f1, CFileInfo &f2) {
    if (m_bAscending) {
      if (f1.IsDir() == f2.IsDir())
        return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

      if (f1.IsDir())
        return true;

      return false;
    } else {
      if (f1.IsDir() == f2.IsDir())
        return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) > 0;

      if (f2.IsDir())
        return true;

      return false;
    }
  }

  bool m_bAscending;
};

bool sort_by_size_a(const CFileInfo &f1, const CFileInfo &f2) {
  if (f1.IsNA() && f2.IsNA())
    return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

  if (f1.IsNA())
    return true;

  if (f2.IsNA())
    return false;

  if (f1.GetSize() < f2.GetSize())
    return true;

  if (f1.GetSize() > f2.GetSize())
    return false;

  return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;
}

bool sort_by_size_d(const CFileInfo &f1, const CFileInfo &f2) {
  if (f1.IsNA() && f2.IsNA())
    return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

  if (f1.IsNA())
    return false;

  if (f2.IsNA())
    return true;

  if (f1.GetSize() < f2.GetSize())
    return false;

  if (f1.GetSize() > f2.GetSize())
    return true;

  return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;
}

bool sort_by_size_on_disk_a(const CFileInfo &f1, const CFileInfo &f2) {
  if (f1.IsNA() && f2.IsNA())
    return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

  if (f1.IsNA())
    return true;

  if (f2.IsNA())
    return false;

  if (f1.GetSizeOnDisk() < f2.GetSizeOnDisk())
    return true;

  if (f1.GetSizeOnDisk() > f2.GetSizeOnDisk())
    return false;

  return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;
}

bool sort_by_size_on_disk_d(const CFileInfo &f1, const CFileInfo &f2) {
  if (f1.IsNA() && f2.IsNA())
    return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

  if (f1.IsNA())
    return false;

  if (f2.IsNA())
    return true;

  if (f1.GetSizeOnDisk() < f2.GetSizeOnDisk())
    return false;

  if (f1.GetSizeOnDisk() > f2.GetSizeOnDisk())
    return true;

  return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;
}

struct SortByType {
  SortByType(bool bAscending) : m_bAscending(bAscending) {}

  bool operator()(const CFileInfo &f1, const CFileInfo &f2) {
    if (m_bAscending) {
      if (f1.IsDir() == f2.IsDir()) {
        int ret = _tcsicmp(f1.m_Type, f2.m_Type);

        if (ret == 0)
          return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) <
                 0;

        return ret < 0;
      }

      if (f1.IsDir())
        return true;

      return false;
    } else {
      if (f1.IsDir() == f2.IsDir()) {
        int ret = _tcsicmp(f1.m_Type, f2.m_Type);

        if (ret == 0)
          return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) >
                 0;

        return ret > 0;
      }

      if (f2.IsDir())
        return true;

      return false;
    }
  }
  bool m_bAscending;
};

struct SortByTime {
  SortByTime(bool bAscending) : m_bAscending(bAscending) {}

  bool operator()(const CFileInfo &f1, const CFileInfo &f2) {

    if (m_bAscending) {
      return CompareFileTime(&f1.m_FileInfo.ftLastWriteTime,
                             &f2.m_FileInfo.ftLastWriteTime) < 0;
	}

    return CompareFileTime(&f2.m_FileInfo.ftLastWriteTime,
                           &f1.m_FileInfo.ftLastWriteTime) < 0;
  }

  bool m_bAscending;
};

struct SortByAttrib {
  SortByAttrib(bool bAscending) : m_bAscending(bAscending) {}

  bool operator()(const CFileInfo &f1, const CFileInfo &f2) {
    if (m_bAscending) {
      // return CompareFileTime (&f1.m_FileInfo.ftLastWriteTime ,
      // &f2.m_FileInfo.ftLastWriteTime) >= 0;

      if (f1.m_FileInfo.dwFileAttributes == f2.m_FileInfo.dwFileAttributes)
        return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) < 0;

      return f1.m_FileInfo.dwFileAttributes > f2.m_FileInfo.dwFileAttributes;
    }

    if (f1.m_FileInfo.dwFileAttributes == f2.m_FileInfo.dwFileAttributes)
      return _tcsicmp(f1.m_FileInfo.cFileName, f2.m_FileInfo.cFileName) > 0;

    return f2.m_FileInfo.dwFileAttributes > f1.m_FileInfo.dwFileAttributes;
  }

  bool m_bAscending;
};

CFileViewer::CFileViewer() : m_bCheckForCutFiles(false) {
}

CFileViewer::~CFileViewer() {
}

void CFileViewer::GetFolder(fast_array<CFileInfo> &array, const TCHAR *path) {
 // InOut log(_T("GetFolder %s"), path);

  TCHAR path_buffer[MAX_PATH * 2];

  auto len = _tcslen(path);
  _tcscpy(path_buffer, path);

  CString mask = path;
  mask += "*.*";

  HANDLE hFind;

  array.clear();

  hFind = FindFirstFile(mask, &array[0].m_FileInfo);

  if (hFind == INVALID_HANDLE_VALUE)
    return;

  BOOL bNext = TRUE;
  while (bNext) {
    // calc full_name
    WIN32_FIND_DATA &FindFileData = array.last().m_FileInfo;

    bool bDir = false;
    if (!ifNotJunctionPoint(FindFileData.dwFileAttributes))
      goto next_file;

    if (!gOptions.m_bShowHidden)
      if ((FindFileData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) ==
          FILE_ATTRIBUTE_HIDDEN)
        goto next_file;

    bDir = (FindFileData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ==
           FILE_ATTRIBUTE_DIRECTORY;

    if (!(bDir && IsDots(FindFileData.cFileName))) {

      _tcscpy(path_buffer + len, FindFileData.cFileName);

      // array.push_back ( CFileInfo (path_buffer, FindFileData));
      array.last().Init(path_buffer);
      array.add();

      if (bDir && CalculateSizes(path)) {
        ULONGLONG size, sizeondisk;
        WIN32_FIND_DATA &lastFileData = array.back().m_FileInfo;
        if (GetDirSize(path, lastFileData.cFileName, size, sizeondisk,
                       lastFileData.ftLastWriteTime))
          array.back().SetSize(size, sizeondisk);
      }
    }
  next_file:
    bNext = FindNextFile(hFind, &array.last().m_FileInfo);
  }
  FindClose(hFind);
}

static CString BuildEffectivePattern(const CString &rawFilter) {
  CString pattern = rawFilter;
  pattern.TrimLeft();
  pattern.TrimRight();
  if (pattern.IsEmpty())
    return EMPTYSTR;

  CString effective;
  int start = 0;
  int len = pattern.GetLength();
  while (start < len) {
    int semi = pattern.Find(_T(';'), start);
    if (semi == -1)
      semi = len;

    CString token = pattern.Mid(start, semi - start);
    token.TrimLeft();
    token.TrimRight();
    if (!token.IsEmpty()) {
      if (!effective.IsEmpty())
        effective += _T(';');

      if (token.FindOneOf(_T("*?")) != -1) {
        effective += token;
      } else {
        effective += _T('*');
        effective += token;
        effective += _T('*');
      }
    }
    start = semi + 1;
  }

  return effective;
}

void CFileViewer::ApplyFilter() {
  CString effectivePattern = BuildEffectivePattern(m_Filter);

  m_Array.clear();
  for (int i = 0; i < static_cast<int>(m_AllFiles.size()); i++) {
    if (effectivePattern.IsEmpty() ||
        PathMatchSpec(m_AllFiles[i].m_FileInfo.cFileName, effectivePattern)) {
      m_Array.last() = m_AllFiles[i];
      m_Array.add();
    }
  }
  Sort();

  if (m_pGridCtrl) {
    std::vector<std::wstring> terms;
    ParseHighlightTerms(m_Filter, terms, true);
    m_pGridCtrl->SetHighlightTerms(terms);
  }
}

void CFileViewer::SetFilter(const TCHAR *filter) {
  CString newFilter = filter ? filter : EMPTYSTR;
  if (!m_Root.IsEmpty()) {
    CString key = m_Root;
    key.MakeLower();
    if (newFilter.IsEmpty())
      m_FolderFilters.erase(key);
    else
      m_FolderFilters[key] = newFilter;
  }

  if (m_Filter == newFilter)
    return;

  m_Filter = newFilter;
  ApplyFilter();

  if (m_pGridCtrl) {
    m_pGridCtrl->SetRedraw(FALSE);
    m_pGridCtrl->SetScrollPos32(SB_VERT, 0, FALSE);
    m_pGridCtrl->SetRowCount(static_cast<int>(m_Array.size()) + 1);
    m_pGridCtrl->SetSortColumn(m_State.m_nSortColumn);
    m_pGridCtrl->SetSortAscending(m_State.m_bAscending);
    m_pGridCtrl->ClearSelection();
    m_pGridCtrl->SetRedraw(TRUE);
    m_pGridCtrl->ResetScrollBars();
    if (ExpandLastColumn())
      m_pGridCtrl->ExpandLastColumn();
    m_pGridCtrl->Invalidate();
  }
}

void CFileViewer::Fill(const TCHAR *root) {
  m_pGridCtrl->SetRedraw(FALSE);
  CString tmpRoot = root ? CString(root) : m_Root;
  SureBackSlash(tmpRoot);
  if (root && !m_Root.IsEmpty())
    SaveState(m_Root);

  if (root)
    gFolderStateMan.LoadState(tmpRoot, m_State);

  m_Root = tmpRoot;
  SureBackSlash(m_Root);

  CString key = m_Root;
  key.MakeLower();
  auto it = m_FolderFilters.find(key);
  m_Filter = (it != m_FolderFilters.end()) ? it->second : CString(EMPTYSTR);

  GetFolder(m_AllFiles, m_Root);
  ApplyFilter();
  m_pGridCtrl->SetRowCount(static_cast<int>(m_Array.size()) + 1);
  m_pGridCtrl->SetRedraw(TRUE);
  m_pGridCtrl->ResetScrollBars();
  SetupGrid();
  m_pGridCtrl->ResetScrollBars();
}

CString CFileViewer::GetText(int row, int col) {
  return m_Array[row].as_text(col);
}

void CFileViewer::GridCallBack(GV_DISPINFO *pDispInfo) {
  pDispInfo->item.nState |= GVIS_READONLY;

  if (pDispInfo->item.row == 0) {
    pDispInfo->item.strText = Headers[pDispInfo->item.col];
    pDispInfo->item.lfFont.lfWeight = FW_BOLD;
    return;
  }

  int row = pDispInfo->item.row - 1;

  if (static_cast<int>(m_Array.size()) > row) {
    switch (pDispInfo->item.col) {
    case 0: {
      CString cs = m_Root;
      cs += m_Array[row].as_text(pDispInfo->item.col);

      if (m_Array[row].m_nIcon == -1)
        m_Array[row].m_nIcon = CFileShellAttributes::GetFileIcon(cs, m_Array[row].IsDir());

      pDispInfo->item.iImage = m_Array[row].m_nIcon;
      pDispInfo->item.strText = m_Array[row].as_text(pDispInfo->item.col);

      //if (gClipboard.IsFileIn(cs)) {
      //    pDispInfo->item.lfFont.lfItalic = TRUE;
      //    pDispInfo->item.lfFont.lfWeight = FW_MEDIUM;
      //    pDispInfo->item.crBkClr = HLS_TRANSFORM(::GetSysColor(COLOR_WINDOW), -15, -15);
      //}
        
    } break;

    case 3:
      if (m_Array[row].m_Type[0] == 0) {
        CString cs = m_Root;
        cs += m_Array[row].m_FileInfo.cFileName;
        wcsncpy(m_Array[row].m_Type, CFileShellAttributes::GetFileType(cs), 80);
      }
      pDispInfo->item.strText = m_Array[row].m_Type;
      break;

    case 1:
    case 2:
      pDispInfo->item.nFormat |= DT_RIGHT;
      pDispInfo->item.strText = m_Array[row].as_text(pDispInfo->item.col);
      pDispInfo->item.strText += _T(" ");
      break;

    default:
      pDispInfo->item.strText = m_Array[row].as_text(pDispInfo->item.col);

      

      break;
    }

    CString cs = m_Root;
    cs += m_Array[row].as_text(0);

    if (gClipboard.IsFileIn(cs)) {
        pDispInfo->item.lfFont.lfItalic = TRUE;
        pDispInfo->item.lfFont.lfWeight = FW_MEDIUM;
        pDispInfo->item.crBkClr = HLS_TRANSFORM(::GetSysColor(COLOR_WINDOW), -8, -8);
    }

    if (m_Array[row].m_FileInfo.dwFileAttributes & FILE_ATTRIBUTE_COMPRESSED)
      pDispInfo->item.crFgClr = RGB(0, 0, 255);
    else
      pDispInfo->item.crFgClr = GetSysColor(COLOR_BTNTEXT);
  }

  //if (pDispInfo->item.col == m_State.m_nSortColumn)
  //   pDispInfo->item.crBkClr =
  //      HLS_TRANSFORM(GetSysColor(COLOR_WINDOW), 0, -35); // RGB(247,247,247);

  if (pDispInfo->item.nState & GVIS_SELECTED) {
      pDispInfo->item.crBkClr = GetSelectedColorBackground();
      //pDispInfo->item.crFgClr = GetSelectedColorText();          
  }
    
}

void CFileViewer::Sort() {
  switch (m_State.m_nSortColumn) {
  case 0:
    std::sort(m_Array.begin(), m_Array.end(), SortByName(m_State.m_bAscending));
    break;

  case 1:
    if (m_State.m_bAscending)
      std::stable_sort(m_Array.begin(), m_Array.end(), sort_by_size_a);
    else
      std::stable_sort(m_Array.begin(), m_Array.end(), sort_by_size_d);
    break;

  case 2:
    if (m_State.m_bAscending)
      std::stable_sort(m_Array.begin(), m_Array.end(), sort_by_size_on_disk_a);
    else
      std::stable_sort(m_Array.begin(), m_Array.end(), sort_by_size_on_disk_d);
    break;

  case 3:
    for (int row = 0; row < static_cast<int>(m_Array.size()); row++) {
      if (m_Array[row].m_Type[0] == 0) {
        CString cs = m_Root;
        cs += m_Array[row].m_FileInfo.cFileName;
        wcsncpy(m_Array[row].m_Type, CFileShellAttributes::GetFileType(cs), 80);
      }
    }
    std::stable_sort(m_Array.begin(), m_Array.end(),
                     SortByType(m_State.m_bAscending));
    break;

  case 4:
    std::stable_sort(m_Array.begin(), m_Array.end(),
                     SortByTime(m_State.m_bAscending));
    break;

  case 5:
    std::sort(m_Array.begin(), m_Array.end(),
              SortByAttrib(m_State.m_bAscending));
    break;
  }
}

bool CFileViewer::Sync(const TCHAR *folder, const TCHAR *name) {
  if (m_Root != folder)
    return false;

  bool bSet = false;
  ULONGLONG size = 0, sizeondisk = 0;
  bool bGotSize = false;

  for (unsigned int i = 0; i < m_AllFiles.size(); i++) {
    if (m_AllFiles[i].IsDir()) {
      if (_tcsicmp(m_AllFiles[i].m_FileInfo.cFileName, name) == 0) {
        if (GetDirSizeLight(m_Root, m_AllFiles[i].m_FileInfo.cFileName, size,
                            sizeondisk,
                            m_AllFiles[i].m_FileInfo.ftLastWriteTime)) {
          m_AllFiles[i].SetSize(size, sizeondisk);
          bGotSize = true;
        }
        break;
      }
    }
  }

  for (unsigned int i = 0; i < m_Array.size(); i++)
    if (m_Array[i].IsDir()) {
      if (_tcsicmp(m_Array[i].m_FileInfo.cFileName, name) == 0) {
        if (bGotSize ||
            GetDirSizeLight(m_Root, m_Array[i].m_FileInfo.cFileName, size,
                            sizeondisk,
                            m_Array[i].m_FileInfo.ftLastWriteTime)) {
          m_Array[i].SetSize(size, sizeondisk);
          bSet = true;
          break;
        }
      }
    }
  return bSet;
}

const TCHAR *CFileViewer::GetTitle() { return m_Root; }

bool CFileViewer::CanChangeTo(int iRow) {
  if ((iRow < 0) || (iRow > static_cast<int>(m_Array.size())))
    return false;

  return m_Array[iRow].IsDir();
}

CString CFileViewer::GetPath(int iRow) {
  CString cs = m_Root;
  cs += m_Array[iRow].m_FileInfo.cFileName;
  return cs;
}

CString  CFileViewer::GetPath(int iRow, bool& bFolder) {
  bFolder = m_Array[iRow].IsDir();
  CString cs = m_Root;
  cs += m_Array[iRow].m_FileInfo.cFileName;
  return cs;
}

const TCHAR *CFileViewer::GetName(int iRow) {
  return m_Array[iRow].m_FileInfo.cFileName;
}

inline bool CFileViewer::GetObjectSize(int iRow, ULONGLONG &size,
                                       ULONGLONG &sizeOnDisk) {
  if (m_Array[iRow].IsNA())
    return false;

  size = m_Array[iRow].GetSize();
  sizeOnDisk = m_Array[iRow].GetSizeOnDisk();

  return true;
}

void CFileViewer::Rename(CString &oldName, CString &newName) {
  bool bFoundInAll = false;
  for (unsigned int i = 0; i < m_AllFiles.size(); i++) {
    if (oldName.CompareNoCase(m_AllFiles[i].m_FileInfo.cFileName) == 0) {
      _tcsncpy(m_AllFiles[i].m_FileInfo.cFileName, newName, MAX_PATH);
      if (m_AllFiles[i].IsDir()) {
        ULONGLONG size, sizeondisk;
        if (GetDirSize(m_Root, m_AllFiles[i].m_FileInfo.cFileName, size,
                       sizeondisk, m_AllFiles[i].m_FileInfo.ftLastWriteTime))
          m_AllFiles[i].SetSize(size, sizeondisk);
      }
      bFoundInAll = true;
      break;
    }
  }

  if (!m_Filter.IsEmpty()) {
    if (!bFoundInAll) {
      // Newly created item might not have been scanned into m_AllFiles yet
      GetFolder(m_AllFiles, m_Root);
    }
    ApplyFilter();
    if (m_pGridCtrl) {
      m_pGridCtrl->SetRedraw(FALSE);
      m_pGridCtrl->SetRowCount(static_cast<int>(m_Array.size()) + 1);
      m_pGridCtrl->SetSortColumn(m_State.m_nSortColumn);
      m_pGridCtrl->SetSortAscending(m_State.m_bAscending);
      m_pGridCtrl->SetRedraw(TRUE);
      m_pGridCtrl->ResetScrollBars();
      if (ExpandLastColumn())
        m_pGridCtrl->ExpandLastColumn();
      m_pGridCtrl->Invalidate();
    }
    return;
  }

  for (unsigned int i = 0; i < m_Array.size(); i++) {
    if (oldName.CompareNoCase(m_Array[i].m_FileInfo.cFileName) == 0) {
      _tcsncpy(m_Array[i].m_FileInfo.cFileName, newName, MAX_PATH);
      if (m_Array[i].IsDir()) {
        ULONGLONG size, sizeondisk;
        if (GetDirSize(m_Root, m_Array[i].m_FileInfo.cFileName, size,
                       sizeondisk, m_Array[i].m_FileInfo.ftLastWriteTime))
          m_Array[i].SetSize(size, sizeondisk);
      }
      return;
    }
  }
}

void CFileViewer::FillHeader() {
  for (int i = 0; i < 6; i++) {
    m_Headers.push_back(Headers[i]);
    // m_State.m_Visible |= 2 << i;
  }

  m_State.m_Visible = 0x1B;
  m_State.m_Widths[0] = 200;
  m_State.m_Widths[1] = 120;
  m_State.m_Widths[2] = 120;
  m_State.m_Widths[3] = 140;
  m_State.m_Widths[4] = 120;
  m_State.m_Widths[5] = 70;
}

void CFileViewer::OnClose() { SaveState(m_Root); }

boolean CFileViewer::CalculateSizes(const TCHAR *path) {
  if (gOptions.m_FolderSizeMode == FOLDERSIZE_MANUAL)
    return false;

  return true;
}