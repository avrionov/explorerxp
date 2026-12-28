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
#include "DirSize.h"
#include "DirSizeChangeHandler.h"
#include "Viewers\DriveViewer.h"
#include "ExplorerXPView.h"
#include "fast_array.h"
#include "SimpleFile.h"

#include <chrono>
#include <dbt.h>

#ifdef _DEBUG
#undef THIS_FILE
static char THIS_FILE[]=__FILE__;
#define new DEBUG_NEW
#endif

CDirSize::CDirSize()
:m_Watcher (true, CDirectoryChangeWatcher::FILTERS_DONT_USE_FILTERS | CDirectoryChangeWatcher::FILTERS_NO_WATCH_STARTSTOP_NOTIFICATION)
{
	m_Wnds.reserve (1000);	 
}

CDirSize::~CDirSize()
{
	Stop();
}

void GetFolder (fast_array <WIN32_FIND_DATA> &array, const TCHAR *path)
{
	CString mask = path;
	SureBackSlash (mask);
	mask += "*.*";

	HANDLE hFind;
	
	hFind = FindFirstFileEx(mask, FindExInfoStandard, &array[0], FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);

	//hFind = FindFirstFile(mask, &array[0]);
	
	if (hFind == INVALID_HANDLE_VALUE)
		return;

	//array.add();

	BOOL bNext = TRUE;

	while (bNext)
	{
		if (ifNotJunctionPoint(array.last().dwFileAttributes)) {
			bool bDir = (array.last().dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ==FILE_ATTRIBUTE_DIRECTORY;

			if (!(bDir && IsDots (array.last().cFileName)))
			
			array.add();
		}

		bNext = FindNextFile (hFind, &array.last());
	}				

	FindClose(hFind);	
}

/*
void GetFolder (std::vector <WIN32_FIND_DATA> &array, const TCHAR *path)
{
	CString mask = path;
	SureBackSlash (mask);
	mask += "*.*";

	WIN32_FIND_DATA FindFileData;
	HANDLE hFind;

	array.clear ();
	
	hFind = FindFirstFile(mask, &FindFileData);

	array.reserve(2048);

	if (hFind == INVALID_HANDLE_VALUE)
		return;
		
	BOOL bNext = TRUE;

	while (bNext)
	{
		bool bDir = (FindFileData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ==FILE_ATTRIBUTE_DIRECTORY;

		if (!(bDir && IsDots (FindFileData.cFileName)))
			array.push_back ( FindFileData);
		
		bNext = FindNextFile (hFind, &FindFileData);
	}				

	FindClose(hFind);
}
*/

inline ULONGLONG GetSizeOnDisk2 (const TCHAR *parent_path, WIN32_FIND_DATA &fileinfo, ULONGLONG &size)
{
	ULONGLONG sizeonDisk;

	if ((fileinfo.dwFileAttributes & FILE_ATTRIBUTE_COMPRESSED) == FILE_ATTRIBUTE_COMPRESSED)
		{
			DWORD size_low, size_hi;
			CString cs = parent_path;
			SureBackSlash (cs);
			cs += fileinfo.cFileName;
			size_low = GetCompressedFileSize (cs, &size_hi);
			//sizeonDisk = UInt32x32To64 (size_hi, (ULONGLONG)MAXDWORD+1);
			sizeonDisk = (((ULONGLONG)size_hi) << 32) + (ULONGLONG)size_low;			
		}
		else
		{
			sizeonDisk = size;
			sizeonDisk /= 4096 ;
			sizeonDisk +=  (size % 4096) != 0; // check the real value;
			sizeonDisk *= 4096;
		}
	
	return sizeonDisk;
}

bool CDirSize::GetDirInfoLock (const TCHAR *path, CDirInfo &dirinfo) {
	CGuard guard (m_SizeLock);
	
	dirinfo_it it = m_SizeMap.find ((LPCTSTR)path);
		
	if (it != m_SizeMap.end ()) {
		dirinfo = it->second;			
		return true;
	}	
	return false;
}

inline bool EqualFileTime (const FILETIME* pFT1, const FILETIME* pFT2)
{
	if ((pFT1->dwLowDateTime == pFT2->dwLowDateTime) &&
		(pFT1->dwHighDateTime == pFT2->dwHighDateTime))
		return true;

	return false;
}

bool CDirSize::GetSizeInternal (const TCHAR *folder, const TCHAR *file, ULONGLONG &size, ULONGLONG &sizeOnDisk, FILETIME &fTime)
{
	CString path = folder;

	SureBackSlash (path);

	path += file;

	CDirInfo dirInfo;
//	TRACE(_T("GetSizeInternal GetDirInfoLock\n"));
	if (GetDirInfoLock(path,dirInfo))
	{
	  //if (CompareFileTime (&dirInfo.m_Time, &fTime)  == 0)
		if (EqualFileTime (&dirInfo.m_Time, &fTime))
		{
//		  TRACE (_T("Cached %s\n"), (LPCTSTR)path);
		  size = dirInfo.m_Size;
		  sizeOnDisk = dirInfo.m_SizeOnDisk;				
		  return true;
		}	
	}

	//std::vector <WIN32_FIND_DATA> array;
	//GetFolder (array, path);

	fast_array <WIN32_FIND_DATA> array (1024, 256);
	GetFolder (array, path);

	bool bHasDirs = false;

	ULONGLONG lSize = 0, lSizeodisk = 0;
	//TRACE (L"%s\n", file);
	for ( UINT i = 0; i < array.size (); i++)
	{
		bool bDir = (array[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ==FILE_ATTRIBUTE_DIRECTORY;
		if (bDir)
		{
			ULONGLONG sizeTemp = 0, sizeondisktemp = 0;
			GetSizeInternal (path, array[i].cFileName, sizeTemp, sizeondisktemp, array[i].ftLastWriteTime);
			lSize += sizeTemp;
			lSizeodisk += sizeondisktemp;
			bHasDirs = true;
		}
		else 
		{
			//ULONGLONG sz = UInt32x32To64 (array[i].nFileSizeHigh, (ULONGLONG)MAXDWORD+1);	;
			//sz +=  array[i].nFileSizeLow;			
			ULONGLONG sz = (((ULONGLONG)array[i].nFileSizeHigh) << 32) + (ULONGLONG)array[i].nFileSizeLow;			
			lSize += sz;			
			lSizeodisk += GetSizeOnDisk2 (path, array[i], sz);
		}		
	}
	
	AddSize (folder, file, lSize, lSizeodisk, fTime, bHasDirs);
	size = lSize;
	sizeOnDisk = lSizeodisk;
	return true;
}

bool GetLastWriteTime (const TCHAR *path, FILETIME &writetime)
{
	WIN32_FILE_ATTRIBUTE_DATA  data;
	if (!GetFileAttributesEx (path, GetFileExInfoStandard, (void *) &data))
		return false;

	writetime = data.ftLastWriteTime;

	return true;
}


void CDirSize::AddDir (const TCHAR *path, const TCHAR *file, FILETIME &time)
{	
	CGuard guard (m_StackLock);	
	m_Stack.push_back (CDirStackEl (path, file, time));		
}

bool CDirSize::GetDir (CString &path, CString &file, FILETIME &time)
{	
	CGuard guard (m_StackLock);	
	bool ret = false;

	if (! m_Stack.empty ())
	{	
		auto end = m_Stack.size () -1;
		path = m_Stack[end].m_Path;
		file = m_Stack[end].m_FileName;
		time = m_Stack[end].m_Time;
		m_Stack.pop_back ();
		ret = true;
	}	
	return ret;
}

void CDirSize::Clear ()
{	
	CGuard guard (m_StackLock);	
	m_Stack.clear ();	
}


void CDirSize::Notify (int msg, WPARAM wp, LPARAM lp)
{
	for (unsigned int i = 0; i < m_Wnds.size (); i++)
		::SendMessage (m_Wnds[i], msg, wp, lp);
		//	::PostMessage (m_Wnds[i], msg, wp, lp);

	for (unsigned int i = 0; i < m_Views.size (); i++)
		switch (msg)
		{			
			case WM_EXP_SYNC: m_Views[i]->OnSync (wp, lp); break;
			case WM_EXP_UPDATE: m_Views[i]->OnFolderUpdate (wp, lp); break;
			case WM_EXP_CLIPCHANGED: m_Views[i]->OnClipChanged (wp, lp); break;
			case WM_EXP_RECYCLEUPDATE: m_Views[i]->OnRecBinUpdate (wp, lp); break;
			case WM_EXP_FILERENAMED: m_Views[i]->OnFileRenamed (wp, lp); break;
			case WM_EXP_OPTIONS: m_Views[i]->OnOptions (wp, lp); break;
			case WM_EXP_HARDUPDATE: m_Views[i]->OnHardUpdate (wp, lp); break;
			case WM_EXP_SETSTATE: m_Views[i]->OnSetState (wp, lp); break;
		}
}

void CDirSize::WakeCycler ()
{
	{
		std::lock_guard<std::mutex> lock(m_CyclerMutex);
		m_bCyclerWake = true;
	}
	m_CyclerCv.notify_one();
}

void CDirSize::Cycler ()
{
	CString path, file;
	ULONGLONG size = 0, sizeOndisk = 0;
	FILETIME fTime = {0, 0};

	::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

	while (!m_bStopping.load())
	{
		{
			std::unique_lock<std::mutex> lock(m_CyclerMutex);
			m_CyclerCv.wait(lock, [this]() {
				return m_bStopping.load() || m_bCyclerWake;
			});
			m_bCyclerWake = false;
		}

		while (!m_bStopping.load() && IsNotInFOP())
		{
			if (!m_StackLock.isLocked())
			{
				if (GetDir(path, file, fTime))
				{
					GetSizeInternal(path, file, size, sizeOndisk, fTime);
				}
				else
				{
					break;
				}
			}
			else
			{
				break;
			}
		}
	}
}


void CDirSize::AddSize (const TCHAR* folder, const TCHAR* name , ULONGLONG size, ULONGLONG sizeondisk, FILETIME &fTime, bool bSub)
{
	CDirInfo dr_info (size, sizeondisk, fTime, bSub);
	CString path = folder;
	SureBackSlash (path);
	CDirStackEl dir (path, name, fTime);

	path += name;		

	// TODO - fix it , crash on exit
//	TRACE(_T("Add Size - %s %d %d\n"), (LPCTSTR)path, fTime.dwHighDateTime, fTime.dwLowDateTime);
	{
		CGuard guard (m_SizeLock);

		std::pair <dirinfo_it, bool> ret =  m_SizeMap.insert (dirinfo_value((LPCTSTR)path, dr_info));
		if (ret.second == false)
			ret.first->second  = dr_info;
	}
	

	Notify (WM_EXP_SYNC, NULL, (LPARAM)&dir);	
}



bool CDirSize::GetSizeLight (const TCHAR *folder, const TCHAR *file, ULONGLONG &size, ULONGLONG &sizeondisk, FILETIME &fTime)
{	
	CString path = folder;
	SureBackSlash (path);
	
	path += file;

	if (auto pCollector = GetFileCollector())
	{
		if (pCollector->getFolderSize(static_cast<LPCWSTR>(path), size, sizeondisk))
			return true;
	}

	CDirInfo dirinfo;

	if (GetDirInfoLock(path, dirinfo))
	{
		if (EqualFileTime (&dirinfo.m_Time, &fTime))
		{
			size = dirinfo.m_Size;
			sizeondisk	 = dirinfo.m_SizeOnDisk;
			return true;
		}
	}

	return false;
}

bool CDirSize::GetSize (const TCHAR *folder, const TCHAR *file, ULONGLONG &size, ULONGLONG &sizeondisk, FILETIME &fTime)
{		
	CString path = folder;

	SureBackSlash (path);
	
	path += file;

	if (auto pCollector = GetFileCollector())
	{
		if (pCollector->getFolderSize(static_cast<LPCWSTR>(path), size, sizeondisk))
			return true;
	}
	
	CDirInfo dirinfo;

	if (GetDirInfoLock(path, dirinfo))
	{
		if (EqualFileTime (&dirinfo.m_Time, &fTime))
		{
			size = dirinfo.m_Size;
			sizeondisk	 = dirinfo.m_SizeOnDisk;	
			return true;
		}		
	}	
	AddDir (folder, file,fTime);	
	return false;
}

void RemoveBackSlash (CString &cs)
{
	cs.TrimRight(SLASH);
}

bool CDirSize::GetSizeLight (const TCHAR *folder, ULONGLONG &size, ULONGLONG &sizeOnDisk, FILETIME &fTime)
{
	CString path = folder;
	RemoveBackSlash (path);

	if (auto pCollector = GetFileCollector())
	{
		if (pCollector->getFolderSize(static_cast<LPCWSTR>(path), size, sizeOnDisk))
			return true;
	}
	
	CDirInfo dirinfo;

	if (GetDirInfoLock(path, dirinfo))
	{		
		if (EqualFileTime (&dirinfo.m_Time, &fTime))
		{
			size = dirinfo.m_Size;
			sizeOnDisk	 = dirinfo.m_SizeOnDisk;
			return true;
		}
	}
	return false;
}

void CDirSize::AddWindow (HWND hWnd)
{	
	CGuard guard (m_wndLock);	
	m_Wnds.push_back (hWnd);	
}

void CDirSize::AddWindow (CExplorerXPView *pView)
{
	CGuard guard (m_wndLock);	
	m_Views.push_back (pView);	
}

void CDirSize::DeleteWindow (CExplorerXPView *pView)
{
	CGuard guard (m_wndLock);	

	for (unsigned int i = 0; i < m_Views.size (); i++) 
	{
		if (pView == m_Views[i])
		{
			m_Views.erase(m_Views.begin()+i);
			break;
		}	
	}
}

void CDirSize::DeleteWindow (HWND  hWnd)
{

}


void CDirSize::Start (HWND hMainWnd)
{
	m_bStopping.store(false);
	{
		std::lock_guard<std::mutex> lock(m_CollectorMutex);
		m_hMainWnd = hMainWnd;
	}
	if (!m_CyclerThread.joinable()) {
		m_CyclerThread = std::thread(&CDirSize::Cycler, this);
	}
	StartIndexScan();
}

void CDirSize::Stop ()
{
	m_bStopping.store(true);
	{
		std::lock_guard<std::mutex> lock(m_CyclerMutex);
		m_bCyclerWake = true;
	}
	m_CyclerCv.notify_all();
	if (m_CyclerThread.joinable()) {
		m_CyclerThread.join();
	}
	StopUsnWatcher();
	if (m_ScanThread.joinable()) {
		m_ScanThread.join();
	}
	UnwatchAllNonUsnDrives();
	{
		std::lock_guard<std::mutex> lock(m_CollectorMutex);
		m_hSearchPanelWnd = NULL;
		m_hMainWnd = NULL;
	}
}

void CDirSize::StartIndexScan ()
{
	HWND hMainWnd = NULL;
	HWND hSearchWnd = NULL;
	{
		std::lock_guard<std::mutex> lock(m_CollectorMutex);
		if (m_bIndexing || m_bStopping.load())
			return;
		m_bIndexing = true;
		hMainWnd = m_hMainWnd;
		hSearchWnd = m_hSearchPanelWnd;
	}

	if (hSearchWnd && ::IsWindow(hSearchWnd)) {
		::PostMessage(hSearchWnd, WM_SEARCH_SCAN_STARTED, 0, 0);
	}

	if (m_ScanThread.joinable()) {
		m_ScanThread.join();
	}

	m_ScanThread = std::thread([this, hMainWnd]() {
		auto pCollector = std::make_shared<CFileCollector>();
		pCollector->scan_all();

		if (m_bStopping.load()) {
			std::lock_guard<std::mutex> lock(m_CollectorMutex);
			m_bIndexing = false;
			return;
		}

		if (hMainWnd && ::IsWindow(hMainWnd)) {
			auto* pPayload = new std::shared_ptr<CFileCollector>(std::move(pCollector));
			if (!::PostMessage(hMainWnd, WM_EXP_INDEX_READY, 0,
			                   reinterpret_cast<LPARAM>(pPayload))) {
				delete pPayload;
				std::lock_guard<std::mutex> lock(m_CollectorMutex);
				m_bIndexing = false;
			}
		} else {
			OnIndexScanComplete(std::move(pCollector));
		}
	});
}

void CDirSize::OnIndexScanComplete (std::shared_ptr<CFileCollector> pCollector)
{
	if (m_bStopping.load())
		return;

	StopUsnWatcher();
	UnwatchAllNonUsnDrives();

	HWND hSearchWnd = NULL;
	{
		std::lock_guard<std::mutex> lock(m_CollectorMutex);
		m_pCollector = std::move(pCollector);
		m_bIndexing = false;
		m_bHasIndexed = true;
		hSearchWnd = m_hSearchPanelWnd;
	}

	// Prune any queued legacy Cycler walks for drives now served by the index
	if (auto pActive = GetFileCollector()) {
		CGuard guard(m_StackLock);
		m_Stack.erase(
		    std::remove_if(m_Stack.begin(), m_Stack.end(),
		                   [&pActive](const CDirStackEl& el) {
			                   return !el.m_Path.IsEmpty() &&
			                          pActive->isDriveIndexed(el.m_Path[0]);
		                   }),
		    m_Stack.end());
	}

	AttachNonUsnWatchers();
	StartUsnWatcher();

	// Refresh open views so folder sizes populate immediately from the index
	Notify(WM_EXP_HARDUPDATE, 0, 0);

	if (hSearchWnd && ::IsWindow(hSearchWnd)) {
		::PostMessage(hSearchWnd, WM_SEARCH_SCAN_DONE, 0, 0);
	}
}

void CDirSize::UnwatchAllNonUsnDrives ()
{
	m_Watcher.UnwatchAllDirectories();
	for (unsigned int i = 0; i < m_Handlers.size(); i++) {
		delete m_Handlers[i];
	}
	m_Handlers.clear();
}

void CDirSize::AttachNonUsnWatchers ()
{
	std::shared_ptr<CFileCollector> pCollector = GetFileCollector();

	CDriveArray ar;
	GetDrives(ar);
	for (unsigned int i = 0; i < ar.size(); i++) {
		bool bFloppy = false;
		CString type = ar[i].m_Type;
		type.MakeLower();

		if (type.Find(_T("floppy")) != -1)
			bFloppy = true;

		if (!bFloppy &&
		    (ar[i].m_nType == DRIVE_FIXED || ar[i].m_nType == DRIVE_REMOVABLE)) {
			wchar_t driveLetter = ar[i].m_Path.IsEmpty() ? 0 : ar[i].m_Path[0];
			if (pCollector && driveLetter != 0 &&
			    pCollector->isUsnMonitored(driveLetter)) {
				continue;
			}

			CDirSizeChangeHandler* pHandler =
			    new CDirSizeChangeHandler(this, ar[i].m_Path);
			m_Watcher.WatchDirectory(
			    ar[i].m_Path,
			    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE |
			        FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE,
			    pHandler, TRUE);

			m_Handlers.push_back(pHandler);
		}
	}
}

void CDirSize::StartUsnWatcher ()
{
	StopUsnWatcher();
	std::shared_ptr<CFileCollector> pCollector = GetFileCollector();
	if (!pCollector || m_bStopping.load())
		return;

	m_bStopUsnWatcher.store(false);
	m_UsnThread = std::thread([this, pCollector]() {
		while (!m_bStopUsnWatcher.load() && !m_bStopping.load()) {
			for (int step = 0; step < 5; ++step) {
				if (m_bStopUsnWatcher.load() || m_bStopping.load())
					return;
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}

			if (m_bStopUsnWatcher.load() || m_bStopping.load())
				return;

			std::wstring activeQuery;
			SearchCategory activeCategory = SearchCategory::Everything;
			HWND hMainWnd = NULL;
			HWND hSearchWnd = NULL;
			{
				std::lock_guard<std::mutex> lock(m_CollectorMutex);
				activeQuery = m_ActiveQuery;
				activeCategory = m_ActiveCategory;
				hMainWnd = m_hMainWnd;
				hSearchWnd = m_hSearchPanelWnd;
			}

			bool affectsQuery = false;
			std::vector<FsChangeEvent> fsChanges;
			size_t changes = pCollector->poll_usn_changes(
			    activeQuery, activeCategory, affectsQuery, &fsChanges);

			if (!fsChanges.empty() && hMainWnd && ::IsWindow(hMainWnd)) {
				auto* pBatch = new std::vector<FsChangeEvent>(std::move(fsChanges));
				if (!::PostMessage(hMainWnd, WM_EXP_USN_CHANGES, 0,
				                   reinterpret_cast<LPARAM>(pBatch))) {
					delete pBatch;
				}
			}

			if (changes > 0 && affectsQuery && hSearchWnd &&
			    ::IsWindow(hSearchWnd)) {
				::PostMessage(hSearchWnd, WM_SEARCH_INDEX_UPDATED,
				              static_cast<WPARAM>(changes), 0);
			}
		}
	});
}

void CDirSize::StopUsnWatcher ()
{
	m_bStopUsnWatcher.store(true);
	if (m_UsnThread.joinable()) {
		m_UsnThread.join();
	}
}

void CDirSize::ProcessFsChanges (const std::vector<FsChangeEvent>& events)
{
	std::wstring lastPath;
	FsChangeEvent::Type lastType = FsChangeEvent::Type::Modified;
	bool hasLast = false;

	for (const auto& ev : events) {
		if (ev.path.empty())
			continue;

		// Coalesce consecutive identical non-rename events for the same path
		if (hasLast && ev.type != FsChangeEvent::Type::Renamed &&
		    ev.type == lastType && ev.path == lastPath) {
			continue;
		}
		lastType = ev.type;
		lastPath = ev.path;
		hasLast = true;

		switch (ev.type) {
			case FsChangeEvent::Type::Added:
				Invalidate(ev.path.c_str(), false);
				break;
			case FsChangeEvent::Type::Removed:
				Invalidate(ev.path.c_str(), true);
				break;
			case FsChangeEvent::Type::Modified:
				Invalidate(ev.path.c_str(), false);
				break;
			case FsChangeEvent::Type::Renamed:
				InvalidateName(ev.path.c_str(), ev.newPath.c_str());
				break;
		}
	}
}

void CDirSize::OnDeviceChange (WPARAM wParam, LPARAM lParam)
{
	if (wParam != DBT_DEVICEARRIVAL && wParam != DBT_DEVICEREMOVECOMPLETE)
		return;

	const DEV_BROADCAST_HDR* pHdr =
	    reinterpret_cast<const DEV_BROADCAST_HDR*>(lParam);
	if (!pHdr || pHdr->dbch_devicetype != DBT_DEVTYP_VOLUME)
		return;

	const DEV_BROADCAST_VOLUME* pVol =
	    reinterpret_cast<const DEV_BROADCAST_VOLUME*>(pHdr);
	DWORD mask = pVol->dbcv_unitmask;
	std::shared_ptr<CFileCollector> pCollector = GetFileCollector();

	for (int i = 0; i < 26; ++i) {
		if (!(mask & (1u << i)))
			continue;

		wchar_t driveLetter = static_cast<wchar_t>(L'A' + i);
		CString driveRoot;
		driveRoot.Format(_T("%c:\\"), driveLetter);

		if (wParam == DBT_DEVICEARRIVAL) {
			UINT nType = ::GetDriveType(driveRoot);
			if (nType != DRIVE_REMOVABLE && nType != DRIVE_FIXED)
				continue;

			bool alreadyWatched = false;
			for (const auto* pH : m_Handlers) {
				if (pH && pH->m_Path.CompareNoCase(driveRoot) == 0) {
					alreadyWatched = true;
					break;
				}
			}
			if (!alreadyWatched &&
			    (!pCollector || !pCollector->isUsnMonitored(driveLetter))) {
				CDirSizeChangeHandler* pHandler =
				    new CDirSizeChangeHandler(this, driveRoot);
				m_Watcher.WatchDirectory(
				    driveRoot,
				    FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE |
				        FILE_NOTIFY_CHANGE_DIR_NAME |
				        FILE_NOTIFY_CHANGE_LAST_WRITE,
				    pHandler, TRUE);
				m_Handlers.push_back(pHandler);
			}
		} else if (wParam == DBT_DEVICEREMOVECOMPLETE) {
			m_Watcher.UnwatchDirectory(driveRoot);
			for (auto it = m_Handlers.begin(); it != m_Handlers.end();) {
				if (*it && (*it)->m_Path.CompareNoCase(driveRoot) == 0) {
					delete *it;
					it = m_Handlers.erase(it);
				} else {
					++it;
				}
			}
			if (pCollector) {
				pCollector->remove_drive(driveLetter);
				NotifySearchPanelIndexUpdated();
			}
		}
	}
}

std::shared_ptr<CFileCollector> CDirSize::GetFileCollector () const
{
	std::lock_guard<std::mutex> lock(m_CollectorMutex);
	return m_pCollector;
}

bool CDirSize::IsIndexing () const
{
	std::lock_guard<std::mutex> lock(m_CollectorMutex);
	return m_bIndexing;
}

bool CDirSize::HasIndexed () const
{
	std::lock_guard<std::mutex> lock(m_CollectorMutex);
	return m_bHasIndexed;
}

void CDirSize::SetSearchPanelWnd (HWND hWnd)
{
	std::lock_guard<std::mutex> lock(m_CollectorMutex);
	m_hSearchPanelWnd = hWnd;
}

void CDirSize::SetActiveSearchFilter (const std::wstring& query,
                                      SearchCategory category)
{
	std::lock_guard<std::mutex> lock(m_CollectorMutex);
	m_ActiveQuery = query;
	m_ActiveCategory = category;
}

void CDirSize::NotifySearchPanelIndexUpdated (WPARAM changes)
{
	HWND hSearchWnd = NULL;
	{
		std::lock_guard<std::mutex> lock(m_CollectorMutex);
		hSearchWnd = m_hSearchPanelWnd;
	}
	if (hSearchWnd && ::IsWindow(hSearchWnd)) {
		::PostMessage(hSearchWnd, WM_SEARCH_INDEX_UPDATED, changes, 0);
	}
}

void CDirSize::OnWatcherFileAdded (const CString& strFileName)
{
	Invalidate(strFileName, false);
	if (auto pCollector = GetFileCollector()) {
		if (pCollector->apply_path_added(static_cast<LPCWSTR>(strFileName))) {
			NotifySearchPanelIndexUpdated();
		}
	}
}

void CDirSize::OnWatcherFileRemoved (const CString& strFileName)
{
	Invalidate(strFileName, true);
	if (auto pCollector = GetFileCollector()) {
		if (pCollector->apply_path_removed(static_cast<LPCWSTR>(strFileName))) {
			NotifySearchPanelIndexUpdated();
		}
	}
}

void CDirSize::OnWatcherFileModified (const CString& strFileName)
{
	Invalidate(strFileName, false);
	if (auto pCollector = GetFileCollector()) {
		if (pCollector->apply_path_modified(static_cast<LPCWSTR>(strFileName))) {
			NotifySearchPanelIndexUpdated();
		}
	}
}

void CDirSize::OnWatcherFileNameChanged (const CString& strOldFileName,
                                         const CString& strNewFileName)
{
	InvalidateName(strOldFileName, strNewFileName);
	if (auto pCollector = GetFileCollector()) {
		if (pCollector->apply_path_renamed(static_cast<LPCWSTR>(strOldFileName),
		                                   static_cast<LPCWSTR>(strNewFileName))) {
			NotifySearchPanelIndexUpdated();
		}
	}
}

void CDirSize::OnWatcherBufferOverflow (wchar_t driveLetter)
{
	if (driveLetter == 0 || m_bStopping.load())
		return;

	CString driveRoot;
	driveRoot.Format(_T("%c:\\"), driveLetter);
	Invalidate(driveRoot, false);

	if (auto pCollector = GetFileCollector()) {
		if (!pCollector->isUsnMonitored(driveLetter)) {
			pCollector->remove_drive(driveLetter);
			pCollector->scan_drive_fast(driveLetter);
			NotifySearchPanelIndexUpdated();
		}
	}
}

void Split (CString &path, CString &parent, CString &name)
{
	int len = path.GetLength ();

	if (!len)
		return;

	if (path[len-1] == '\\')
	{
		path.Delete (len-1);
		len --;
	}
	
	int pos = path.ReverseFind ('\\');

	if (!pos)
		return;

	parent = path.Left (pos);
	name = path.Right (len - pos-1);
}

void CDirSize::InvalidateName (const TCHAR *old_name, const TCHAR *new_name) {
	{
		CGuard guard (m_SizeLock);

		CString path = old_name;

		//SureBackSlash (path);

		dirinfo_it it = m_SizeMap.find ((LPCTSTR)path);
		if (it != m_SizeMap.end ()) {
			CString parent, name;
			CDirInfo dr_info = it->second;
			m_SizeMap.erase (it);
			dirinfo_it it2 = m_SizeMap.find (new_name);

			if (it2 != m_SizeMap.end ())
				m_SizeMap.erase(it2);

			m_SizeMap.insert (dirinfo_value(new_name, dr_info));
		}
	}

	RENAMEFILESTRUCT rnStruct = {old_name, new_name};
	Notify (WM_EXP_FILERENAMED, 0, (LPARAM)&rnStruct);
}


void CDirSize::Invalidate (const TCHAR *invalidate_path, bool bDelete) {
		
	CString path = invalidate_path;
		
	// ignore Windows\config\software.log
	if (path.CompareNoCase (csSoftwareLogPath) == 0) 		
		return;
		
	CString parent, name;
	auto pCollector = GetFileCollector();
	const bool bDriveIndexed =
	    (pCollector && !path.IsEmpty() && pCollector->isDriveIndexed(path[0]));

	if (bDelete) {
		Split (path, parent, name);

		CGuard guard(m_SizeLock);

		dirinfo_it it = m_SizeMap.find ((LPCTSTR)path);
		if (it != m_SizeMap.end ())		
			m_SizeMap.erase (it);
		path = parent;
	}

	if (path.GetLength () > 3)
		do
		{
			Split (path, parent, name);

			// ignore Windows\Prefetch
			if (path.CompareNoCase(csWindowsPrefetch) == 0) 							
				return;			
				
			CGuard guard(m_SizeLock);
			dirinfo_it it = m_SizeMap.find ((LPCTSTR)path);
			if (it != m_SizeMap.end ())
			{	
				m_SizeMap.erase (it);
				if (!bDriveIndexed) {
					CGuard guard2 (m_StackLock);	
					if (!IsInStack (parent, name)) {
						FILETIME fTime;
						GetLastWriteTime (parent, fTime);
						m_Stack.push_back (CDirStackEl (parent, name, fTime));
					}
				}				
			}
			path = parent;
		} while (path.GetLength () > 3);
	

	gDriveViewer.MarkForUpdate ();
	Notify (WM_EXP_UPDATE, 0, (LPARAM)invalidate_path);	
}

bool CDirSize::IsInStack (const TCHAR *path, const TCHAR *name) {

	for (unsigned int i = 0; i < m_Stack.size (); i++) {
		if (!_tcsicmp (name, m_Stack[i].m_FileName))
			if (!_tcsicmp (path, m_Stack[i].m_Path))
				return true;
	}	

	return false;
}


void CDirSize::NotifyViews (const TCHAR *filename)  {	
	Notify (WM_EXP_UPDATE, 0, (LPARAM)filename);	
}

bool CDirSize::IsStackEmpty () {	
	CGuard guard (m_StackLock);	
	bool ret = m_Stack.size () == 0;
	return ret;
}

struct StackSort 
{
	bool operator () (const CDirStackEl &el1, const CDirStackEl &el2) 
	{ 
		return el1.m_Path.GetLength() < el2.m_Path.GetLength();
	}
};

void CDirSize::SortStack ()
{
	CGuard guard (m_StackLock);	
	std::sort (m_Stack.begin(), m_Stack.end(), StackSort());
}

void CDirSize::ClearStack ()
{
	CGuard guard (m_StackLock);	
	m_Stack.clear();
}




void CDirSize::Save ()
{	
	TRFUN (_T("DirSize:Save"));

	CSimpleFile file (GetLocalFile("DirSizeCache", "dat"), "w+b");
	
	if (! file.isValid())	
		return;

	CGuard guard (m_SizeLock);

	dirinfo_it 	it = m_SizeMap.begin(); 

	while (it != m_SizeMap.end()) {		
		if (!it->second.m_bSubFolders)
		{
			CString tmp = it->first;
			dir_cache cache;
			ZeroMemory (&cache, sizeof (dir_cache));
			cache.dirinfo = it->second;
			_tcsncpy (cache.folder, it->first, MAX_FOLDER_SIZE);
			file.write (&cache, sizeof (dir_cache),1);
		}
		++it;
	}			
}

void CDirSize::GetDirInfoArrray (CDirInfoArray & arr)
{
	CGuard guard (m_SizeLock);

	dirinfo_it 	it = m_SizeMap.begin(); 
	dir_cache cache;
	while (it != m_SizeMap.end()) {			
		{
			ZeroMemory (&cache, sizeof (dir_cache));
			cache.dirinfo = it->second;
			_tcsncpy (cache.folder, it->first, MAX_FOLDER_SIZE);
			arr.push_back (cache);		
		}		
		++it;
	}	
}


void CDirSize::Load () {	

	InOut log (_T("DirSize:Load"));

	CSimpleFile file (GetLocalFile("DirSizeCache", "dat"), "rb");
	
	if (!file.isValid())
		return;

	CGuard guard (m_SizeLock);
	dir_cache cache;
	while (file.read (&cache, sizeof(dir_cache), 1) == 1) {	
		auto size = _tcslen (cache.folder);

		if (size)
			m_SizeMap.insert (dirinfo_value(cache.folder, cache.dirinfo));
	}	
}