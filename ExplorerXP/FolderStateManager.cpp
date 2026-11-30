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
#include "Folderstatemanager.h"
#include "SimpleFile.h"

CFolderStateManager gFolderStateMan;

#define DEFAULT_FOLDER _T("**DEFAULT")

namespace {

CString NormalizeFolderKey(const TCHAR *folder) {
  if (!folder || !folder[0])
    return EMPTYSTR;

  CString key(folder);
  key.TrimLeft();
  key.TrimRight();

  if (key == DEFAULT_FOLDER || key == CONST_MYCOMPUTER ||
      key == CONST_RECYCLEBIN) {
    return key;
  }

  SureBackSlash(key);
  key.MakeLower();
  return key;
}

void WriteStateEntry(CSimpleFile &file, const CString &folder,
                     const CFolderState &state) {
  file.write_line("[Folder]\r\n \r\n");
  file.write_line("Folder|*|");
  char pszA[4096];

  ::WideCharToMultiByte(CP_ACP, 0, folder, folder.GetLength() + 1, pszA, 4096,
                        NULL, NULL);

  file.write_line(pszA);
  file.write_line("\r\n");

  file.write_line("Visible|*|");
  sprintf(pszA, "%lX", state.m_Visible);
  file.write_line(pszA);
  file.write_line("\r\n");

  char *start = pszA;
  pszA[0] = 0;

  for (int i = 0; i < MAX_FOLDERCOLONMS; i++) {
    int written = sprintf(start, "%04lu ", static_cast<unsigned long>(state.m_Widths[i]));
    if (written > 0)
      start += written;
  }

  file.write_line("Widths|*|");
  file.write_line(pszA);
  file.write_line("\r\n");

  file.write_line("SortColumn|*|");
  sprintf(pszA, "%lX", static_cast<unsigned long>(state.m_nSortColumn));
  file.write_line(pszA);
  file.write_line("\r\n");

  file.write_line("Asceding|*|");
  sprintf(pszA, "%lX", state.m_bAscending ? 1UL : 0UL);
  file.write_line(pszA);
  file.write_line("\r\n");

  file.write_line("\r\n\r\n");
}

} // namespace


CFolderState::CFolderState ()
:m_bAscending (true),
 m_nSortColumn (0),
 m_Visible (0x1B)
{
	memset (m_Widths, 0, sizeof (m_Widths));
}

bool CFolderState::operator != (const CFolderState &state)
{
	if (m_bAscending != state.m_bAscending)
		return true;

	if (m_nSortColumn != state.m_nSortColumn)
		return true;

	if (m_Visible != state.m_Visible)
		return true;

	for (int i = 0; i < MAX_FOLDERCOLONMS; i++)
		if (m_Widths[i] != state.m_Widths[i])
			return true;

	return false;
}

void CFolderState::LimitedEq (const CFolderState &state) 
{
	memcpy (&m_Widths,  state.m_Widths, sizeof (m_Widths));
	m_Visible = state.m_Visible;
	m_bAscending = state.m_bAscending;
	m_nSortColumn = state.m_nSortColumn;
}

CFolderStateManager::CFolderStateManager(void)
{
	InitDefaults ();
}

CFolderStateManager::~CFolderStateManager(void)
{
}

void CFolderStateManager::InitDefaults ()
{
	m_Default.m_Widths[0] = 200;
	m_Default.m_Widths[1] = 120;
	m_Default.m_Widths[2] = 120;
	m_Default.m_Widths[3] = 140;
	m_Default.m_Widths[4] = 120;
	m_Default.m_Widths[5] = 70;
}

void CFolderStateManager::SaveState (const TCHAR *folder, CFolderState &state)
{
	CString key = NormalizeFolderKey(folder);
	if (key.IsEmpty())
		return;

	CFolderState_it it = m_Map.find (key);
	if (it != m_Map.end ())	
		m_Map.erase (it);
	
	if (state != m_Default)
		m_Map.insert (CFolderState_value (key, state));			 
}


bool CFolderStateManager::IsIn (const TCHAR *folder)
{
	CString key = NormalizeFolderKey(folder);
	if (key.IsEmpty())
		return false;

	CFolderState_it it = m_Map.find (key);
	return it != m_Map.end ();
}

void CFolderStateManager::LoadState (const TCHAR *folder, CFolderState &state)
{
	CString key = NormalizeFolderKey(folder);
	CFolderState_it it = m_Map.find (key);
	if (it != m_Map.end ())	
		state.LimitedEq(it->second);
	else
		state.LimitedEq ( m_Default);
}

void CFolderStateManager::Save ()
{
	TRFUN (_T("CFolderStateManager:Save"));

	CSimpleFile file(GetStateFileName(), "wb");
	if (!file.isValid())
		return;

	CFolderState_it it = m_Map.begin ();	
	while (it != m_Map.end ())
	{			
		if (it->first != DEFAULT_FOLDER)
			WriteStateEntry(file, it->first, it->second);
		++it;
	}

	WriteStateEntry(file, CString(DEFAULT_FOLDER), m_Default);
}

void CFolderStateManager::AddSection (PropContainer &folder_props, int count, const TCHAR *name, CFolderState &state) 
{	
	TCHAR buf[200];
	CString widths;
	wsprintf (buf, _T("Folder %d"), count);
	PropSection *section = folder_props.addSectionSimple (buf);
	section->addValues (2, _T("Folder"), name);
	section->addValue (_T("Visible"), state.m_Visible);	
	for (int i = 0; i < MAX_FOLDERCOLONMS; i++)
		{
			wsprintf (buf, _T("%04d "), state.m_Widths[i]);
			widths += buf;
		}
	section->addValues (2, _T("Widths"), static_cast<LPCTSTR>(widths));
}

void loadStrAr (CString &line, CStringAr &ar, CString delim) {
	CString rest = line;
	int  pos;

	while ( (pos =  rest.Find (delim)) != -1) 	{
		CString extr = rest.Left (pos);
		ar.push_back (extr);
		rest.Delete (0, pos + delim.GetLength ());
	}
	ar.push_back (rest);
}

void CFolderStateManager::Load ()
{
	InOut in(_T("CFolderStateManager:Load"));
	CSimpleFile file (GetStateFileName(), "rb");

	m_Map.clear(); // CDriveViewer already adds values in the constructor

	if (!file.isValid())
		return;

	file.read_all();

	char *line = NULL;
	int len = 0;
	line = file.read_line(len);
	
	while (line != 0)
	{
		CFolderState state;
				
		CString folder ;	

		if (len < 1) goto next_line;

		if (line[0] == '[')
		{
			file.read_line(len);
		//	int len_folder, len_visible, len_widhts;
			line = file.read_line (len);
			if (line && len > 9)
				if (line[0] == 'F')
				{
					folder = (char*) (line+ 9);
					folder.TrimRight();
					folder.TrimLeft();
				}	

			line = file.read_line (len);

			if (line && len > 9)
				if (line[0] == 'V')
				{
					sscanf (line+10, "%lX", &state.m_Visible);
				}

			line = file.read_line (len);
			if (line && len > 9 )
				if (line[0] == 'W')
				{					
					char *p = line + 9;
					for (unsigned int i = 0; i < MAX_FOLDERCOLONMS && *p; i++) 
					{
						char *endPtr = NULL;
						long width = strtol(p, &endPtr, 10);
						if (endPtr == p)
							break;
						state.m_Widths[i] = (width > 0) ? static_cast<DWORD>(width) : 0;
						p = endPtr;
					}
				}

			line = file.read_line(len);

			if (line && len > 13)
				if (line[0] == 'S')
				{
					sscanf(line + 13, "%lX", &state.m_nSortColumn);
				}

			line = file.read_line(len);

			if (line && len > 11)
				if (line[0] == 'A')
				{
					unsigned long tempVal = 0;
                    if (sscanf(line + 11, "%lX", &tempVal) == 1) {
                    state.m_bAscending = (tempVal != 0);
                    }
				}

			if (!folder.IsEmpty ())
			{
				CString key = NormalizeFolderKey(folder);
				m_Map[key] = state;
			}
		}

next_line:		
		line = file.read_line(len);
	}

	CFolderState_it it= m_Map.find (DEFAULT_FOLDER);
	if (it != m_Map.end ())	
	{
		m_Default.LimitedEq(it->second);
		m_Map.erase(it);
		bool allzero =  true;
		for (unsigned int i = 0; i < MAX_FOLDERCOLONMS; i++) 
			if (m_Default.m_Widths[i] != 0)
			{
				allzero = false;
				break;
			}

		if (allzero)
			InitDefaults();
	}
}

char* CFolderStateManager::GetStateFileName ()
{
	return GetLocalFile("FolderStates", ".dat");
}


void CFolderStateManager::ResetAllFolders () 
{
	CFolderStateMap map;

	CFolderState_it it= m_Map.find (CONST_MYCOMPUTER);
	if (it != m_Map.end ())	
		map.insert (CFolderState_value (CONST_MYCOMPUTER, it->second));

	it= m_Map.find (CONST_RECYCLEBIN);
	if (it != m_Map.end ())	
		map.insert (CFolderState_value (CONST_RECYCLEBIN, it->second));

	m_Map = map;

	CFolderState state;
	m_Default = state;
	InitDefaults ();
}



void CFolderStateManager::MakeAllAs (CFolderState &state)
{

	CFolderStateMap map;

	CFolderState_it it= m_Map.find (CONST_MYCOMPUTER);
	if (it != m_Map.end ())	
		map.insert (CFolderState_value (CONST_MYCOMPUTER, it->second));

	it= m_Map.find (CONST_RECYCLEBIN);
	if (it != m_Map.end ())	
		map.insert (CFolderState_value (CONST_RECYCLEBIN, it->second));

	m_Map = map;

	m_Default = state;
}
