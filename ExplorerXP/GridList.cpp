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
#include "explorerxp.h"
#include "GridList.h"

#ifdef _DEBUG
#undef THIS_FILE
static char THIS_FILE[]=__FILE__;
#define new DEBUG_NEW
#endif

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

BEGIN_MESSAGE_MAP(CGridList, CGridCtrl)
//{{AFX_MSG_MAP(CGridCtrl)
//  ON_WM_SIZE()
    ON_WM_KEYDOWN()    
//}}AFX_MSG_MAP
 END_MESSAGE_MAP()

CGridList::CGridList()
{

}

CGridList::~CGridList()
{

}


void CGridList::OnBeginDrag()
{
	m_MouseMode = MOUSE_NOTHING;
	SendMessageToParent (-1,-1, GVN_BEGINRDRAG);
}


void CGridList::OnKeyDown(UINT nChar, UINT nRepCnt, UINT nFlags)
{
	if (IsAltpressed () || IsCTRLpressed ())
	{
		CGridCtrl::OnKeyDown (nChar, nRepCnt, nFlags);	
		m_LookStr = "";
		return;
	}

	if (((nChar >= 'A') && (nChar <= 'Z')) ||
	    ((nChar >= '0') && (nChar <= '9')) ||
	    ((nChar >= VK_NUMPAD0) && (nChar <= VK_NUMPAD9)))
	{
		int nFixedRows = GetFixedRowCount();
		int nRowCount = GetRowCount();
		int nDataRows = nRowCount - nFixedRows;
		if (nDataRows <= 0)
			return;

		TCHAR chTarget;
		if (nChar >= VK_NUMPAD0 && nChar <= VK_NUMPAD9)
			chTarget = static_cast<TCHAR>(_T('0') + (nChar - VK_NUMPAD0));
		else
			chTarget = static_cast<TCHAR>(_totlower(static_cast<TCHAR>(nChar)));

		int curRow = m_idCurrentCell.row;
		if (curRow < nFixedRows || curRow >= nRowCount)
		{
			CCellRange selRange = GetSelectedCellRange();
			if (IsValid(selRange) && selRange.GetMinRow() >= nFixedRows)
				curRow = selRange.GetMinRow();
		}

		int startRow = nFixedRows;
		if (curRow >= nFixedRows && curRow < nRowCount)
		{
			startRow = curRow + 1;
			if (startRow >= nRowCount)
				startRow = nFixedRows;
		}

		BOOL bFoundVisible = FALSE;
		int foundRow = -1;

		for (int i = 0; i < nDataRows; i++)
		{
			int row = nFixedRows + ((startRow - nFixedRows + i) % nDataRows);
			if (GetRowHeight(row) <= 0)
				continue;

			CString cellText = GetItemText(row, 0);
			if (!cellText.IsEmpty() && _totlower(static_cast<unsigned short>(cellText[0])) == chTarget)
			{
				bFoundVisible = TRUE;
				foundRow = row;
				break;
			}
		}

		if (bFoundVisible)
		{
			CCellID next(foundRow, 0);
			if (m_MouseMode == MOUSE_NOTHING)
			{
				m_PrevSelectedCellMap.RemoveAll();
				m_MouseMode = m_bListMode ? MOUSE_SELECT_ROW : MOUSE_SELECT_CELLS;
				m_SelectionStartCell = next;

				// Notify parent that selection is changing - Arthur Westerman/Scot Brennecke 
				SendMessageToParent(next.row, next.col, GVN_SELCHANGING);
				OnSelecting(next);
				SendMessageToParent(next.row, next.col, GVN_SELCHANGED);

				m_MouseMode = MOUSE_NOTHING;
			}

			SetFocusCell(next);
			EnsureVisible(next);
			Invalidate();
		}

		return;
	}
	
	CGridCtrl::OnKeyDown (nChar, nRepCnt, nFlags);	
}

