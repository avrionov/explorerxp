/*  Copyright 2002-2020 Nikolay Avrionov. All Rights Reserved.
 *  Licensed under the Apache License, Version 2.0 (the "License");
 *  you may not use this file except in compliance with the License.
 *  You may obtain a copy of the License at
 *  http://www.apache.org/licenses/LICENSE-2.0
 *  Unless required by applicable law or agreed to in writing, software
 *  distributed under the License is distributed on an "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 *  See the License for the specific language governing permissions and
 *  limitations under the License.
*/

#include "stdafx.h"
#include "DriveViewer.h"
#include "globals.h"
#include "ThreadPool.h"

#include <shlwapi.h>

#ifdef _DEBUG
#undef THIS_FILE
static char THIS_FILE[]=__FILE__;
#define new DEBUG_NEW
#endif

extern CThreadPool gPool;

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

static const TCHAR *Headers[] = {_T("Name"), _T("Type"), _T("Total Size"),
                                 _T("Free Size"), _T("  ")};
static int HEADER_COLUMNS = 5;

CDriveViewer gDriveViewer;

CDriveViewer::CDriveViewer() {
	FillHeader();
	m_bGetState = false;
	m_bNeedUpdate = false;
}

CDriveViewer::~CDriveViewer() {
	Stop();
}

void CDriveViewer::Start(HWND hMainWnd) {
	Stop();
	{
		std::lock_guard<std::mutex> lock(m_WorkerMutex);
		m_hNotifyWnd = hMainWnd;
		m_bStopWorker = false;
		m_bRefreshRequested = true;
	}
	m_WorkerThread = std::thread([this]() {
		::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
		for (;;) {
			HWND hWnd = NULL;
			{
				std::unique_lock<std::mutex> lock(m_WorkerMutex);
				m_WorkerCv.wait(lock, [this]() {
					return m_bStopWorker || m_bRefreshRequested;
				});
				if (m_bStopWorker)
					return;
				m_bRefreshRequested = false;
				hWnd = m_hNotifyWnd;
			}

			CDriveArray drArray;
			::GetDrives(drArray);

			{
				std::lock_guard<std::mutex> lock(m_WorkerMutex);
				if (m_bStopWorker)
					return;
				hWnd = m_hNotifyWnd;
			}

			if (hWnd && ::IsWindow(hWnd)) {
				auto* pPayload = new CDriveArray(std::move(drArray));
				if (!::PostMessage(hWnd, WM_EXP_DRIVES_READY, 0,
				                   reinterpret_cast<LPARAM>(pPayload))) {
					delete pPayload;
				}
			} else {
				setDrives(drArray);
			}
		}
	});
}

void CDriveViewer::Stop() {
	{
		std::lock_guard<std::mutex> lock(m_WorkerMutex);
		m_bStopWorker = true;
		m_hNotifyWnd = NULL;
	}
	m_WorkerCv.notify_all();
	if (m_WorkerThread.joinable()) {
		m_WorkerThread.join();
	}
}

void CDriveViewer::RequestAsyncRefresh() {
	{
		std::lock_guard<std::mutex> lock(m_WorkerMutex);
		if (m_bStopWorker || !m_WorkerThread.joinable())
			return;
		m_bRefreshRequested = true;
	}
	m_WorkerCv.notify_one();
}

void CDriveViewer::ApplyDrives(const CDriveArray& drives_array) {
	std::vector<CString> selectedPaths;
	CString focusPath;
	int focusCol = 0;

	if (m_pGridCtrl) {
		CGuard g(m_lock);
		int arraySize = static_cast<int>(m_Array.size());

		CCellID focusCell = m_pGridCtrl->GetFocusCell();
		if (focusCell.row >= 1 && focusCell.row - 1 < arraySize) {
			focusPath = m_Array[focusCell.row - 1].m_Path;
			focusCol = max(0, focusCell.col);
		}

		for (POSITION pos = m_pGridCtrl->m_SelectedCellMap.GetStartPosition(); pos != NULL; ) {
			DWORD key;
			CCellID cell;
			m_pGridCtrl->m_SelectedCellMap.GetNextAssoc(pos, key, (CCellID&)cell);
			if (cell.col == 0 && cell.row >= 1 && cell.row - 1 < arraySize) {
				selectedPaths.push_back(m_Array[cell.row - 1].m_Path);
			}
		}
	}

	setDrives(drives_array);

	if (m_pGridCtrl) {
		RefreshGrid(selectedPaths, focusPath, focusCol);
	}
}

void CDriveViewer::GetDrives () {	
	
	CDriveArray drArray;
	::GetDrives (drArray);

	setDrives(drArray);
}

void CDriveViewer::setDrives(const CDriveArray& drives_array) {
	CGuard guard(m_lock);
	m_Array.assign(drives_array.begin(), drives_array.end());
}

void CDriveViewer::getDrives(CDriveArray& drives_array) {
  CGuard guard(m_lock);
  drives_array.assign(m_Array.begin(), m_Array.end());  
}


void CDriveViewer::Fill (const TCHAR *root)  {
	UNREFERENCED_PARAMETER(root);

	std::vector<CString> selectedPaths;
	CString focusPath;
	int focusCol = 0;

	if (m_pGridCtrl) {
		CGuard g(m_lock);
		int arraySize = static_cast<int>(m_Array.size());

		CCellID focusCell = m_pGridCtrl->GetFocusCell();
		if (focusCell.row >= 1 && focusCell.row - 1 < arraySize) {
			focusPath = m_Array[focusCell.row - 1].m_Path;
			focusCol = max(0, focusCell.col);
		}

		for (POSITION pos = m_pGridCtrl->m_SelectedCellMap.GetStartPosition(); pos != NULL; ) {
			DWORD key;
			CCellID cell;
			m_pGridCtrl->m_SelectedCellMap.GetNextAssoc(pos, key, (CCellID&)cell);
			if (cell.col == 0 && cell.row >= 1 && cell.row - 1 < arraySize) {
				selectedPaths.push_back(m_Array[cell.row - 1].m_Path);
			}
		}
	}

	// Trigger non-blocking refresh on the persistent worker thread
	RequestAsyncRefresh();

	if (!m_pGridCtrl)
		return;

	RefreshGrid(selectedPaths, focusPath, focusCol);
}

void CDriveViewer::RefreshGrid (const std::vector<CString>& selectedPaths,
                                const CString& focusPath, int focusCol)  {
	if (!m_pGridCtrl)
		return;

	m_pGridCtrl->SetRedraw(FALSE);

	if (!m_bGetState) {
		loadState();
		m_bGetState = true;
	}
	else {
		// Save column widths from the grid before the update, but only the
		// widths — not the ExpandLastColumn-inflated value from GetState().
		// We read directly from m_State widths (already snapshotted at column-
		// resize time) so a timer-triggered refresh never drifts the widths.
		CFolderState state;
		GetState(state);
		// Restore our known-good widths so SetupGrid won't drift them.
		// Only update sort column / direction and visibility; keep widths as-is
		// because GetState reads the post-ExpandLastColumn value from the grid.
		m_State.m_bAscending  = state.m_bAscending;
		m_State.m_nSortColumn = state.m_nSortColumn;
		m_State.m_Visible     = state.m_Visible;
		// Copy only widths that the user actually dragged (non-zero in state)
		// and that were not inflated by ExpandLastColumn (last visible col).
		// Find last visible column index.
		int nLastVisible = -1;
		for (int ci = HEADER_COLUMNS - 1; ci >= 0; ci--) {
			if (m_State.m_Visible & (1 << ci)) { nLastVisible = ci; break; }
		}
		for (int ci = 0; ci < HEADER_COLUMNS; ci++) {
			if (ci != nLastVisible && state.m_Widths[ci] > 1)
				m_State.m_Widths[ci] = state.m_Widths[ci];
		}
		gFolderStateMan.SaveState(CONST_MYCOMPUTER, m_State);
	}

	{
		CGuard guard(m_lock);
		Sort();
		m_pGridCtrl->SetRowCount(static_cast<int>(m_Array.size()) + 1);
		SetupGrid();

		// Restore selection: find the row(s) matching the previously selected drive(s).
		// Note: SetSelectedRangeFast requires nMaxCol < m_nCols, so use GetColumnCount() (m_Headers.size() - 1).
		for (size_t s = 0; s < selectedPaths.size(); s++) {
			for (int i = 0; i < static_cast<int>(m_Array.size()); i++) {
				if (m_Array[i].m_Path.CompareNoCase(selectedPaths[s]) == 0) {
					m_pGridCtrl->SetSelectedRangeFast(i + 1, 0, i + 1, GetColumnCount(), TRUE);
					break;
				}
			}
		}

		// Restore focused cell if valid.
		if (!focusPath.IsEmpty()) {
			for (int i = 0; i < static_cast<int>(m_Array.size()); i++) {
				if (m_Array[i].m_Path.CompareNoCase(focusPath) == 0) {
					m_pGridCtrl->SetFocusCell(i + 1, focusCol);
					break;
				}
			}
		}
	}

	m_pGridCtrl->SetRedraw(TRUE);
}

const TCHAR * CDriveViewer::GetTitle ()  {
	return CONST_MYCOMPUTER;
}

void CDriveViewer::GridCallBack (GV_DISPINFO *pDispInfo)  {

  CGuard guard(m_lock);

	pDispInfo->item.nState |= GVIS_READONLY;

	if (pDispInfo->item.row == 0) {
		pDispInfo->item.strText = Headers[pDispInfo->item.col];	
		return ;
	}

	int row = pDispInfo->item.row-1;
	int col = pDispInfo->item.col;

	
	if (row > static_cast<int>(m_Array.size())) {
		TRACE (_T("Asking for %d from %d !!!!\n"), row, m_Array.size ());
		return;
	}
	
	switch (pDispInfo->item.col) {

		case 0:
			{
				pDispInfo->item.iImage = m_Array[row].m_nImage;
				pDispInfo->item.strText = m_Array[row].as_text (col);
			}
			break;
		
		case 3:
		case 2:
			pDispInfo->item.nFormat |= DT_RIGHT;
			pDispInfo->item.strText.Format (_T("%s "), m_Array[row].as_text (col));			
		break;
		
		case 1:
			pDispInfo->item.strText = m_Array[row].as_text (col);					
			break;		

		default:
			pDispInfo->item.strText = m_Array[row].as_text (col);			
			break;

	}
	
	if (pDispInfo->item.col == m_State.m_nSortColumn)
		pDispInfo->item.crBkClr = //RGB(247,247,247);             
		HLS_TRANSFORM (GetSysColor(COLOR_WINDOW),0, 5);

	if (pDispInfo->item.nState & GVIS_SELECTED)
			pDispInfo->item.crBkClr = GetSelectedColorBackground();

}


struct SortByName
{

	SortByName (bool bAscending )
		:m_bAscending (bAscending)
	{	}

	bool operator () (const CDriveInfo &d1, const CDriveInfo &d2) const {
		if (m_bAscending) {
			return _tcsicmp (d1.m_Path, d2.m_Path) < 0;
		} else {
			return _tcsicmp (d1.m_Path, d2.m_Path) > 0;						
		}				
	}

	bool m_bAscending;
};

struct SortByType
{

	SortByType (bool bAscending )
		:m_bAscending (bAscending)
	{	}

	bool operator () (const CDriveInfo &d1, const CDriveInfo &d2) const {
		if (m_bAscending) {
			int result = _tcsicmp (d1.m_Type, d2.m_Type);
			if (result == 0)
				return _tcsicmp (d1.m_Path, d2.m_Path) < 0;

			return result < 0;
		} else {
			int result = _tcsicmp (d1.m_Type, d2.m_Type);
			if (result == 0)
				return _tcsicmp (d1.m_Path, d2.m_Path) > 0;						

			return result > 0;
		}				
	}

	bool m_bAscending;
};


bool sort_by_free_size_a (const CDriveInfo &d1, const CDriveInfo &d2) {

	if (d1.m_FreeSpace < d2.m_FreeSpace)
		return true;

	if (d1.m_FreeSpace > d2.m_FreeSpace)
		return false;

	return _tcsicmp (d1.m_Path, d2.m_Path) < 0;
}

bool sort_by_free_size_d (const CDriveInfo &d1, const CDriveInfo &d2)
{		
	if (d1.m_FreeSpace < d2.m_FreeSpace)
		return false;

	if (d1.m_FreeSpace > d2.m_FreeSpace)
		return true;

	return _tcsicmp (d1.m_Path, d2.m_Path) < 0;
}

bool sort_by_total_size_a (const CDriveInfo &d1, const CDriveInfo &d2) {

	if (d1.m_TotalSize < d2.m_TotalSize)
		return true;

	if (d1.m_TotalSize > d2.m_TotalSize)
		return false;

	return _tcsicmp (d1.m_Path, d2.m_Path) < 0;
}

bool sort_by_total_size_d (const CDriveInfo &d1, const CDriveInfo &d2) {		

	if (d1.m_TotalSize < d2.m_TotalSize)
		return false;

	if (d1.m_TotalSize > d2.m_TotalSize)
		return true;

	return _tcsicmp (d1.m_Path, d2.m_Path) < 0;
}

void CDriveViewer::Sort () {

	switch (m_State.m_nSortColumn)
	{
		case 0:	
			std::sort (m_Array.begin (), m_Array.end (), SortByName(m_State.m_bAscending));
			break;
		case 1:
			std::sort (m_Array.begin (), m_Array.end (), SortByType(m_State.m_bAscending));
			break;
		case 2:
			if (m_State.m_bAscending)
				std::stable_sort (m_Array.begin (), m_Array.end (), sort_by_total_size_a);
			else
				std::stable_sort (m_Array.begin (), m_Array.end (), sort_by_total_size_d);
			break;		
		case 3:
			if (m_State.m_bAscending)
				std::stable_sort (m_Array.begin (), m_Array.end (), sort_by_free_size_a);
			else
				std::stable_sort (m_Array.begin (), m_Array.end (), sort_by_free_size_d);
			break;		
	}
}

bool CDriveViewer::Sync (const TCHAR* folder , const TCHAR *name) {
	return false;
}

std::wstring formatDriveName(const std::wstring driveString) {
  // Find the opening parenthesis
  size_t openParenPos = driveString.rfind('(');
  // Find the closing parenthesis
  size_t closeParenPos = driveString.rfind(')');

  // If both parentheses are found and in the correct order
  if (openParenPos != std::wstring::npos && closeParenPos != std::wstring::npos &&
      openParenPos < closeParenPos) {
    // Extract the drive letter part (e.g., "C:")
    auto driveLetterPart = driveString.substr(
        openParenPos + 1, closeParenPos - (openParenPos + 1));

    // Extract the OS name part (e.g., "OS ")
    auto osNamePart = driveString.substr(0, openParenPos);

    // Remove any trailing space from the OS name if present
    if (!osNamePart.empty() && osNamePart.back() == ' ') {
      osNamePart.pop_back();
    }

    // Concatenate in the desired format
    return driveLetterPart + L" " + osNamePart;
  } else {
    // Return the original string if the format is not as expected
    return driveString;
  }
}

void GetDrives(CDriveArray& array) {

	array.clear();

	char driveLetter = 'A';

	while (driveLetter <= 'Z') {
		CString path = CString(driveLetter) + ":\\";
		
		SHFILEINFO     sfi;
		UINT nType = GetDriveType(path);
		//	if( DRIVE_REMOVABLE < nType && nType <= DRIVE_RAMDISK )
		if (nType != DRIVE_UNKNOWN && nType != DRIVE_NO_ROOT_DIR)
			if (SHGetFileInfo(path, 0, &sfi, sizeof(sfi),  SHGFI_DISPLAYNAME | SHGFI_TYPENAME | SHGFI_SYSICONINDEX | SHGFI_SMALLICON | SHGFI_LINKOVERLAY))
			{
				CDriveInfo info;
                info.m_Name = formatDriveName (sfi.szDisplayName).c_str();
				info.m_Path = path;
				info.m_Type = sfi.szTypeName;
				info.m_nImage = sfi.iIcon;
				info.m_nType = nType;

				DWORD SectorsPerCluster;     // sectors per cluster
				DWORD BytesPerSector;        // bytes per sector
				DWORD NumberOfFreeClusters;  // free clusters
				DWORD TotalNumberOfClusters; // total clusters
				//	TRACE (L"%s %s\n", sfi.szDisplayName, path);		
				if (nType != DRIVE_REMOVABLE)
					if (GetDiskFreeSpace(path, &SectorsPerCluster, &BytesPerSector, &NumberOfFreeClusters, &TotalNumberOfClusters))
					{
						DWORD BytesPerCluster = BytesPerSector * SectorsPerCluster;
						info.m_FreeSpace = UInt32x32To64(NumberOfFreeClusters, BytesPerCluster);
						info.m_TotalSize = UInt32x32To64(TotalNumberOfClusters, BytesPerCluster);
					}
				array.push_back(info);
			}
		driveLetter++;
	}
}

const TCHAR* CDriveInfo::as_text (int i)
{
	static CString tmpStr;
	switch (i)
	{
		case 0:
			return m_Name;
		case 1:
			return m_Type;
			
		case 2:
			if (m_TotalSize)
			{
				tmpStr = size_to_string (m_TotalSize);
				return 	(LPCTSTR)  tmpStr;		
			}
			else
				return EMPTYSTR;

		case 3:
			if (m_TotalSize)
			{
				tmpStr = size_to_string (m_FreeSpace);		
				return 	(LPCTSTR)  tmpStr;
			}
			else
				return EMPTYSTR;
		
		default:
			return EMPTYSTR;			
	}	
}

bool CDriveViewer::GetObjectSize (int iRow, ULONGLONG &size, ULONGLONG &sizeOnDisk) {

	CGuard guard(m_lock);
	size = m_Array[iRow].m_TotalSize;
	sizeOnDisk = 0;	
	return true;
}

void CDriveViewer::CheckUpdate () {

	if (m_bNeedUpdate) {
		m_bNeedUpdate = false;
		RequestAsyncRefresh();
	}
}

CString CDriveViewer::GetText (int row, int col) {
  CGuard guard(m_lock);
	return m_Array[row].as_text (col);
}

void CDriveViewer::FillHeader() {	

	m_State.m_Visible = 0;
   for (int i = 0; i < HEADER_COLUMNS; i++) {
		m_Headers.push_back (Headers[i]);
		m_State.m_Visible |= 1 << i;
	}

	m_State.m_Widths[0] = 200;
	m_State.m_Widths[1] = 120;
	m_State.m_Widths[2] = 120;
	m_State.m_Widths[3] = 140;
	m_State.m_Widths[4] = 120;	

	if (gFolderStateMan.IsIn(CONST_MYCOMPUTER))
        loadState();
	else
		gFolderStateMan.SaveState (CONST_MYCOMPUTER, m_State);		
}


void CDriveViewer::OnClose () {
	SaveState (CONST_MYCOMPUTER);
}

CString & CDriveViewer::GetDriveInfoStr(const TCHAR *path) {

  CDriveArray drArray;
	getDrives(drArray);
			
	static CString info;
	info.Empty ();

	if (drArray.size() == 0) {
		MarkForUpdate();
	} else {
		for (int i = 0; i < static_cast<int>(drArray.size()); i++) {
		  if (drArray[i].m_nType == DRIVE_FIXED)
			if (PathIsSameRoot(path, drArray[i].m_Path)) {

			  TCHAR buf[128];
			  StrFormatByteSize64(drArray[i].m_FreeSpace, buf, 127);

			  if (*path && path[0] > 0) {
				info += path[0];
				info += TEXT(": ");
			  }

			  info += buf;
			  info += " free ";
			}
    }
  }
	
  return info;
}

// getters, setters

int CDriveViewer::GetCount () { 
	CGuard guard(m_lock);
	return static_cast<int>(m_Array.size ());
}


void CDriveViewer::loadState() {
  gFolderStateMan.LoadState(CONST_MYCOMPUTER, m_State);
  
  // make the name column always visibile
  m_State.m_Visible |= 1;

  // make the last column always visible
  m_State.m_Visible |= 1 << (HEADER_COLUMNS -1);
}