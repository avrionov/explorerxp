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
#include "ShellContextMenu.h"
#include "Viewers\RecBinViewer.h"
#include "resource.h"

#ifdef _DEBUG
#undef THIS_FILE
static char THIS_FILE[]=__FILE__;
#define new DEBUG_NEW
#endif

WNDPROC CShellContextMenu::m_pOldWndProc = NULL;
IContextMenu2* CShellContextMenu::m_pCtxMenu2 = NULL;
IContextMenu3* CShellContextMenu::m_pCtxMenu3 = NULL;

struct _CommandEx
{
	TCHAR _Name[256];
	UINT _Cmd;
};

_CommandEx Commands [] = {
	_T("Explore"), CONTEXT_EXPLORE,
	_T("Open"),    CONTEXT_OPEN,
	_T("rename"),  CONTEXT_RENAME,
};

const int command_size = sizeof (Commands) / sizeof (_CommandEx);

bool IsSpecialCommand (const TCHAR *verb, UINT &idCommand)
{
	if (!verb || !*verb)
		return false;

	for (int i = 0; i < command_size; i++)
	{
		if (_tcsicmp (verb, Commands[i]._Name) == 0)
		{
			idCommand = Commands[i]._Cmd;
			return true;
		}
	}
	return false;
}

static bool GetCommandVerbHelper(IContextMenu* pContextMenu, UINT_PTR idCmd, WCHAR* szVerbW, UINT cchMaxW, char* szVerbA, UINT cchMaxA)
{
	__try
	{
		if (SUCCEEDED(pContextMenu->GetCommandString(idCmd, GCS_VERBW, NULL, (LPSTR)szVerbW, cchMaxW)))
			return true;
		if (SUCCEEDED(pContextMenu->GetCommandString(idCmd, GCS_VERBA, NULL, szVerbA, cchMaxA)))
			return true;
	}
	__except (EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
	return false;
}

static bool GetCommandVerb(IContextMenu* pContextMenu, UINT_PTR idCmd, CString& strVerb)
{
	strVerb.Empty();
	if (!pContextMenu)
		return false;

	WCHAR szVerbW[MAX_PATH] = { 0 };
	char szVerbA[MAX_PATH] = { 0 };
	if (GetCommandVerbHelper(pContextMenu, idCmd, szVerbW, MAX_PATH, szVerbA, MAX_PATH))
	{
		if (szVerbW[0] != L'\0')
			strVerb = szVerbW;
		else if (szVerbA[0] != '\0')
			strVerb = szVerbA;
		return !strVerb.IsEmpty();
	}
	return false;
}

CShellContextMenu::CShellContextMenu()
	: nItems(0)
	, bDelete(FALSE)
	, m_pMenu(NULL)
	, m_psfFolder(NULL)
	, m_pidlArray(NULL)
{
}

CShellContextMenu::~CShellContextMenu()
{	
	Clean();
	if (m_pMenu)
		delete m_pMenu;
}

void CShellContextMenu::Clean ()
{
	if (m_psfFolder && bDelete)
		m_psfFolder->Release ();

	m_psfFolder = NULL;
	FreePIDLArray (m_pidlArray);
	m_pidlArray = NULL;
	nItems = 0;
	bDelete = FALSE;
}

BOOL CShellContextMenu::GetContextMenu (void ** ppContextMenu)
{
	if (!m_psfFolder || !m_pidlArray || nItems <= 0)
		return FALSE;

	*ppContextMenu = NULL;
	LPCONTEXTMENU icm1 = NULL;

	HRESULT hr = m_psfFolder->GetUIObjectOf (NULL, nItems, (LPCITEMIDLIST *) m_pidlArray, IID_IContextMenu, NULL, (void**) &icm1);
	if (FAILED(hr) || !icm1)
		return FALSE;
		
	if (icm1->QueryInterface (IID_IContextMenu3, ppContextMenu) == NOERROR)
	{
		icm1->Release(); 
		return TRUE;
	}

	if (icm1->QueryInterface (IID_IContextMenu2, ppContextMenu) == NOERROR)
	{
		icm1->Release();
		return TRUE;
	}

	*ppContextMenu = icm1;
	return TRUE;
}

LRESULT CALLBACK CShellContextMenu::HookWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	if (m_pCtxMenu3)
	{
		LRESULT lResult = 0;
		switch (message)
		{ 
			case WM_INITMENUPOPUP:
			case WM_MENUCHAR:
				if (SUCCEEDED(m_pCtxMenu3->HandleMenuMsg2(message, wParam, lParam, &lResult)))
					return lResult;
				break;

			case WM_DRAWITEM:
				if (lParam && ((DRAWITEMSTRUCT*)lParam)->CtlType == ODT_MENU)
				{
					if (SUCCEEDED(m_pCtxMenu3->HandleMenuMsg2(message, wParam, lParam, &lResult)))
						return TRUE;
				}
				break;

			case WM_MEASUREITEM:
				if (lParam && ((MEASUREITEMSTRUCT*)lParam)->CtlType == ODT_MENU)
				{
					if (SUCCEEDED(m_pCtxMenu3->HandleMenuMsg2(message, wParam, lParam, &lResult)))
						return TRUE;
				}
				break;

			default:
				break;
		}	
	}
	else if (m_pCtxMenu2)
	{
		switch (message)
		{
			case WM_INITMENUPOPUP:
				if (SUCCEEDED(m_pCtxMenu2->HandleMenuMsg(message, wParam, lParam)))
					return 0;
				break;

			case WM_DRAWITEM:
				if (lParam && ((DRAWITEMSTRUCT*)lParam)->CtlType == ODT_MENU)
				{
					if (SUCCEEDED(m_pCtxMenu2->HandleMenuMsg(message, wParam, lParam)))
						return TRUE;
				}
				break;

			case WM_MEASUREITEM:
				if (lParam && ((MEASUREITEMSTRUCT*)lParam)->CtlType == ODT_MENU)
				{
					if (SUCCEEDED(m_pCtxMenu2->HandleMenuMsg(message, wParam, lParam)))
						return TRUE;
				}
				break;

			default:
				break;
		}
	}
	
	return ::CallWindowProc (m_pOldWndProc, hWnd, message, wParam, lParam);
}

UINT CShellContextMenu::ShowContextMenu(CWnd *pWnd, CPoint pt)
{	
	LPCONTEXTMENU pContextMenu = NULL;	
   
	if (!GetContextMenu ((void**) &pContextMenu) || !pContextMenu)	
		return 0;

	m_pMenu = GetMenu ();

	UINT uFlags = CMF_NORMAL | CMF_EXPLORE | CMF_CANRENAME;
	if (GetKeyState(VK_SHIFT) < 0)
		uFlags |= CMF_EXTENDEDVERBS;

	HRESULT hResult = pContextMenu->QueryContextMenu (m_pMenu->m_hMenu, m_pMenu->GetMenuItemCount (), MIN_ID, MAX_ID, uFlags);

	if (FAILED(hResult)) 
	{
		pContextMenu->Release();
		return 0;
	}

	HWND hWnd = pWnd ? pWnd->GetSafeHwnd() : (AfxGetMainWnd() ? AfxGetMainWnd()->GetSafeHwnd() : NULL);

	m_pCtxMenu3 = NULL;
	m_pCtxMenu2 = NULL;
	pContextMenu->QueryInterface(IID_IContextMenu3, (void**)&m_pCtxMenu3);
	if (!m_pCtxMenu3)
		pContextMenu->QueryInterface(IID_IContextMenu2, (void**)&m_pCtxMenu2);
 			
	if (hWnd && (m_pCtxMenu2 || m_pCtxMenu3))
		m_pOldWndProc = (WNDPROC) SetWindowLongPtr (hWnd, GWLP_WNDPROC, (LONG_PTR)&CShellContextMenu::HookWndProc);
	
	UINT idCommand = m_pMenu->TrackPopupMenu (TPM_RETURNCMD | TPM_LEFTALIGN, pt.x, pt.y, pWnd ? pWnd : AfxGetMainWnd());

	if (hWnd && m_pOldWndProc)
	{
		SetWindowLongPtr (hWnd, GWLP_WNDPROC, (LONG_PTR) m_pOldWndProc);
		m_pOldWndProc = NULL;
	}

	if (m_pCtxMenu3)
	{
		m_pCtxMenu3->Release();
		m_pCtxMenu3 = NULL;
	}
	if (m_pCtxMenu2)
	{
		m_pCtxMenu2->Release();
		m_pCtxMenu2 = NULL;
	}

	if (idCommand >= MIN_ID && idCommand <= MAX_ID)	// see if returned idCommand belongs to shell menu entries
	{
		CString strVerb;
		GetCommandVerb (pContextMenu, idCommand - MIN_ID, strVerb);		
		
		if (!IsSpecialCommand (strVerb, idCommand))		
		{
			InvokeCommand (pContextMenu, idCommand - MIN_ID, hWnd, pt);	// execute related command
			idCommand = 0;
		}
	}
	
	pContextMenu->Release();
	return (idCommand);
}

void CShellContextMenu::InvokeCommand (LPCONTEXTMENU pContextMenu, UINT idCommand, HWND hWnd, CPoint pt, LPCTSTR pszDir)
{
	if (!pContextMenu)
		return;

	if (!hWnd)
		hWnd = AfxGetMainWnd() ? AfxGetMainWnd()->GetSafeHwnd() : NULL;

	CStringA strDirA;
	if (pszDir && *pszDir)
		strDirA = pszDir;

	CMINVOKECOMMANDINFOEX cmi;
	ZeroMemory (&cmi, sizeof (cmi));
	cmi.cbSize = sizeof (CMINVOKECOMMANDINFOEX);
	cmi.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE;
	if (GetKeyState(VK_CONTROL) < 0) cmi.fMask |= CMIC_MASK_CONTROL_DOWN;
	if (GetKeyState(VK_SHIFT) < 0)   cmi.fMask |= CMIC_MASK_SHIFT_DOWN;
	cmi.hwnd = hWnd;
	cmi.lpVerb = MAKEINTRESOURCEA(idCommand);
	cmi.lpVerbW = MAKEINTRESOURCEW(idCommand);
	cmi.nShow = SW_SHOWNORMAL;
	cmi.ptInvoke = pt;
	cmi.lpDirectory = strDirA.IsEmpty() ? NULL : (LPCSTR)strDirA;
	cmi.lpDirectoryW = (pszDir && *pszDir) ? pszDir : NULL;

	HRESULT hr = E_FAIL;
	try
	{
		hr = pContextMenu->InvokeCommand ((CMINVOKECOMMANDINFO*)&cmi);
	}
	catch (...)
	{
	}

	// If modern CMINVOKECOMMANDINFOEX fails, fallback to standard CMINVOKECOMMANDINFO
	if (FAILED(hr))
	{
		CMINVOKECOMMANDINFO cmiA;
		ZeroMemory (&cmiA, sizeof (cmiA));
		cmiA.cbSize = sizeof (CMINVOKECOMMANDINFO);
		if (GetKeyState(VK_CONTROL) < 0) cmiA.fMask |= CMIC_MASK_CONTROL_DOWN;
		if (GetKeyState(VK_SHIFT) < 0)   cmiA.fMask |= CMIC_MASK_SHIFT_DOWN;
		cmiA.hwnd = hWnd;
		cmiA.lpVerb = MAKEINTRESOURCEA(idCommand);
		cmiA.nShow = SW_SHOWNORMAL;
		cmiA.lpDirectory = strDirA.IsEmpty() ? NULL : (LPCSTR)strDirA;

		try
		{
			pContextMenu->InvokeCommand (&cmiA);
		}
		catch (...)
		{
		}
	}
}

void CShellContextMenu::InvokeCommand (const TCHAR *command)
{	
	if (!command || !*command)
		return;

	LPCONTEXTMENU pContextMenu = NULL;	
	if (!GetContextMenu ((void**) &pContextMenu) || !pContextMenu)	
		return;	

	HWND hWnd = AfxGetMainWnd() ? AfxGetMainWnd()->GetSafeHwnd() : NULL;
	CStringA strCommandA(command);

	CMINVOKECOMMANDINFOEX cmi;
	ZeroMemory (&cmi, sizeof (cmi));
	cmi.cbSize = sizeof (CMINVOKECOMMANDINFOEX);
	cmi.fMask = CMIC_MASK_UNICODE;
	if (GetKeyState(VK_CONTROL) < 0) cmi.fMask |= CMIC_MASK_CONTROL_DOWN;
	if (GetKeyState(VK_SHIFT) < 0)   cmi.fMask |= CMIC_MASK_SHIFT_DOWN;
	cmi.hwnd = hWnd;
	cmi.lpVerb = strCommandA;
	cmi.lpVerbW = command;
	cmi.nShow = SW_SHOWNORMAL;

	HRESULT hr = E_FAIL;
	try
	{
		hr = pContextMenu->InvokeCommand ((CMINVOKECOMMANDINFO*)&cmi);
	}
	catch (...)
	{
	}

	if (FAILED(hr))
	{
		CMINVOKECOMMANDINFO cmiA;
		ZeroMemory (&cmiA, sizeof (cmiA));
		cmiA.cbSize = sizeof (CMINVOKECOMMANDINFO);
		if (GetKeyState(VK_CONTROL) < 0) cmiA.fMask |= CMIC_MASK_CONTROL_DOWN;
		if (GetKeyState(VK_SHIFT) < 0)   cmiA.fMask |= CMIC_MASK_SHIFT_DOWN;
		cmiA.hwnd = hWnd;
		cmiA.lpVerb = strCommandA;
		cmiA.nShow = SW_SHOWNORMAL;

		try
		{
			hr = pContextMenu->InvokeCommand (&cmiA);
		}
		catch (...)
		{
		}
	}

	if (FAILED(hr))
	{
		try
		{
			m_pMenu = GetMenu();
			hr = pContextMenu->QueryContextMenu (m_pMenu->m_hMenu, m_pMenu->GetMenuItemCount (), MIN_ID, MAX_ID, CMF_NORMAL | CMF_CANRENAME);
			if (SUCCEEDED(hr))
			{
				int idCommand = -1;
				int count = m_pMenu->GetMenuItemCount();
				for (int i = 0; i < count; i++)
				{
					int id = m_pMenu->GetMenuItemID(i);
					if (id >= MIN_ID && id <= MAX_ID)
					{
						CString strVerb;
						if (GetCommandVerb(pContextMenu, id - MIN_ID, strVerb))
						{
							if (strVerb.CompareNoCase(command) == 0)
							{
								idCommand = id - MIN_ID;
								break;
							}
						}
					}
				}

				if (idCommand != -1)
				{
					InvokeCommand(pContextMenu, idCommand, hWnd);
				}
			}
		}
		catch (...)
		{
		}
	}

	pContextMenu->Release();
}

void CShellContextMenu::SetObjects(CStringArray &strArray)
{	
	Clean ();

	int count = static_cast<int>(strArray.GetSize());
	if (count <= 0)
		return;

	IShellFolder * psfDesktop = NULL;
	HRESULT hr = SHGetDesktopFolder (&psfDesktop);
	if (FAILED(hr) || !psfDesktop)
		return;

	LPITEMIDLIST pidlFirst = NULL;
	hr = psfDesktop->ParseDisplayName (NULL, 0, strArray.ElementAt (0).GetBuffer (0), NULL, &pidlFirst, NULL);
	if (FAILED(hr) || !pidlFirst)
	{
		psfDesktop->Release();
		return;
	}

	hr = SHBindToParent (pidlFirst, IID_IShellFolder, (void **) &m_psfFolder, NULL);
	CoTaskMemFree (pidlFirst);

	if (FAILED(hr) || !m_psfFolder)
	{
		psfDesktop->Release();
		return;
	}

	m_pidlArray = (LPITEMIDLIST *) malloc (count * sizeof (LPITEMIDLIST));
	if (!m_pidlArray)
	{
		m_psfFolder->Release();
		m_psfFolder = NULL;
		psfDesktop->Release();
		return;
	}
	ZeroMemory(m_pidlArray, count * sizeof (LPITEMIDLIST));

	int validItems = 0;
	for (int i = 0; i < count; i++)
	{
		LPITEMIDLIST pidl = NULL;
		if (SUCCEEDED(psfDesktop->ParseDisplayName(NULL, 0, strArray.ElementAt(i).GetBuffer(0), NULL, &pidl, NULL)) && pidl)
		{
			LPCITEMIDLIST pidlItem = NULL;
			IShellFolder * psfFolder = NULL;
			if (SUCCEEDED(SHBindToParent(pidl, IID_IShellFolder, (void **)&psfFolder, &pidlItem)) && psfFolder && pidlItem)
			{
				m_pidlArray[validItems++] = ILClone(pidlItem);
				psfFolder->Release();
			}
			CoTaskMemFree(pidl);
		}
	}
	
	psfDesktop->Release ();
	nItems = validItems;
	bDelete = TRUE;
}

void CShellContextMenu::SetObjects (CSelRowArray &ar)
{
	CStringArray strArray;

	for (unsigned int i = 0; i < ar.size () ; i++)
		strArray.Add (ar[i].m_Path);

	SetObjects (strArray);
}

void CShellContextMenu::SetObjects(IShellFolder * psfFolder, LPITEMIDLIST *pidlArray, int nItemCount)
{	
	Clean ();

	if (!psfFolder || !pidlArray || nItemCount <= 0)
		return;

	m_psfFolder = psfFolder;

	m_pidlArray = (LPITEMIDLIST *) malloc (nItemCount * sizeof (LPITEMIDLIST));
	if (!m_pidlArray)
		return;

	for (int i = 0; i < nItemCount; i++)
		m_pidlArray[i] = ILClone (pidlArray[i]);

	nItems = nItemCount;
	bDelete = FALSE;
}

void CShellContextMenu::FreePIDLArray(LPITEMIDLIST *pidlArray)
{
	if (!pidlArray)
		return;

	for (int i = 0; i < nItems; i++)
	{
		if (pidlArray[i])
			ILFree (pidlArray[i]);
	}
	free (pidlArray);
}

CMenu * CShellContextMenu::GetMenu()
{
	if (m_pMenu)
	{
		delete m_pMenu;
		m_pMenu = NULL;
	}

	m_pMenu = new CMenu;
	m_pMenu->CreatePopupMenu();
	return m_pMenu;
}

void CShellContextMenu::NewMenu (CString path, CPoint pt, CWnd *pWnd)
{
	IShellExtInit *newMenu = NULL;
	HRESULT hr = CoCreateInstance(CLSID_NewMenu, NULL, CLSCTX_INPROC_SERVER, IID_IShellExtInit, (LPVOID*)&newMenu);	
	if (FAILED(hr) || !newMenu)
		return;

	IShellFolder * psfDesktop = NULL;
	SHGetDesktopFolder (&psfDesktop);	
	if (!psfDesktop)
	{
		newMenu->Release();
		return;
	}

	LPITEMIDLIST pidl = NULL;
	psfDesktop->ParseDisplayName (NULL, 0, path.GetBuffer (0), NULL, &pidl, NULL);
	psfDesktop->Release();

	if (!pidl)
	{
		newMenu->Release();
		return;
	}

	hr = newMenu->Initialize(pidl, NULL, NULL);

	CMenu menu;
	menu.LoadMenu (IDR_EMPTY);
	CMenu *pPopup = menu.GetSubMenu (0);

	m_pMenu = GetMenu();
	
	LPCONTEXTMENU pContextMenu = NULL;	
	if (FAILED(newMenu->QueryInterface(IID_IContextMenu3, (void**)&pContextMenu)) || !pContextMenu)
	{
		if (FAILED(newMenu->QueryInterface(IID_IContextMenu2, (void**)&pContextMenu)) || !pContextMenu)
		{
			newMenu->QueryInterface(IID_IContextMenu, (void**)&pContextMenu);
		}
	}

	if (!pContextMenu)
	{
		CoTaskMemFree(pidl);
		newMenu->Release();
		return;
	}

	pContextMenu->QueryContextMenu (m_pMenu->m_hMenu, m_pMenu->GetMenuItemCount (), MIN_ID, MAX_ID, CMF_NORMAL);

	HWND hWnd = pWnd ? pWnd->GetSafeHwnd() : (AfxGetMainWnd() ? AfxGetMainWnd()->GetSafeHwnd() : NULL);

	m_pCtxMenu3 = NULL;
	m_pCtxMenu2 = NULL;
	pContextMenu->QueryInterface(IID_IContextMenu3, (void**)&m_pCtxMenu3);
	if (!m_pCtxMenu3)
		pContextMenu->QueryInterface(IID_IContextMenu2, (void**)&m_pCtxMenu2);

	if (hWnd && (m_pCtxMenu2 || m_pCtxMenu3))
		m_pOldWndProc = (WNDPROC) SetWindowLongPtr(hWnd, GWLP_WNDPROC, (LONG_PTR)&CShellContextMenu::HookWndProc);

	CMenu *newPopup = pPopup->GetSubMenu (10);
	if (m_pCtxMenu3)
	{
		LRESULT lResult = 0;
		m_pCtxMenu3->HandleMenuMsg2(WM_INITMENUPOPUP, (WPARAM)m_pMenu->m_hMenu, 0, &lResult);
	}
	else if (m_pCtxMenu2)
	{
		m_pCtxMenu2->HandleMenuMsg (WM_INITMENUPOPUP, (WPARAM)m_pMenu->m_hMenu, 0);
	}

	int count = m_pMenu->GetMenuItemCount ();	
	TCHAR buf[MAX_PATH];
	TCHAR menu_text[MAX_PATH];

	for (int i = 0; i < count; i++)
	{
		MENUITEMINFO info;
		ZeroMemory (&info, sizeof (info));
		info.cbSize = sizeof (MENUITEMINFO);
		
		info.dwItemData = (ULONG_PTR)buf;
		info.dwTypeData = menu_text;
		info.cch = MAX_PATH - 1;		
		info.fMask = MIIM_STATE | MIIM_STRING | MIIM_ID | MIIM_FTYPE | MIIM_BITMAP | MIIM_DATA | MIIM_SUBMENU;
		m_pMenu->GetMenuItemInfo(i, &info, TRUE);
		if (newPopup)
			newPopup->InsertMenuItem (i+1, &info, TRUE);
	}

	if (newPopup)
		newPopup->DeleteMenu (ID_NEW_XXX, MF_BYCOMMAND);

	int result = pPopup->TrackPopupMenu (TPM_RETURNCMD | TPM_LEFTALIGN | TPM_RIGHTBUTTON, pt.x, pt.y, pWnd ? pWnd : AfxGetMainWnd());

	if (hWnd && m_pOldWndProc)
	{
		SetWindowLongPtr (hWnd, GWLP_WNDPROC, (LONG_PTR) m_pOldWndProc);
		m_pOldWndProc = NULL;
	}

	if (m_pCtxMenu3)
	{
		m_pCtxMenu3->Release();
		m_pCtxMenu3 = NULL;
	}
	if (m_pCtxMenu2)
	{
		m_pCtxMenu2->Release();
		m_pCtxMenu2 = NULL;
	}

	bool bInvoked = false;
	if (result >= MIN_ID && result <= MAX_ID)
	{
		InvokeCommand(pContextMenu, result - MIN_ID, hWnd, pt, path);
		bInvoked = true;
	}
	
	pContextMenu->Release();
	newMenu->Release();
	CoTaskMemFree(pidl);

	if (result != 0 && !bInvoked && pWnd)
		pWnd->SendMessage(WM_COMMAND, result);
}
