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

#ifndef __WINDOW_TAB_CONTROL_H__
#define __WINDOW_TAB_CONTROL_H__

#pragma once

#include <vector>

#include "ExplorerXPView.h"
#include "TabDropTarget.h"

class CWindowTabCtrl : public CWnd
{
public:
	CWindowTabCtrl();
	virtual ~CWindowTabCtrl();

	BOOL Create(DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, UINT nID);

	int GetItemCount() const { return static_cast<int>(m_Tabs.size()); }
	int GetCurSel() const { return m_nCurSel; }
	void SetCurSel(int nIndex);

	int InsertTab(int nIndex, const CString& label, const CString& fullPath,
	              CMDIChildWnd* pChild, int iconIndex);
	void DeleteTab(int nIndex);
	void DeleteAllTabs();
	void SetTabText(int nIndex, const CString& label, const CString& fullPath);
	void GetTabText(int nIndex, CString& text) const;
	CString GetTabFullPath(int nIndex) const;

	CExplorerXPView* GetView(int iID) const;
	CMDIChildWnd* GetMDIChild(int iID) const;

	int GetIdealHeight() const;
	void SetTabsOnBottom(bool bBottom);

	// Drag-and-drop callbacks from CTabDropTarget
	virtual DROPEFFECT OnDragEnter(COleDataObject* pDataObject, DWORD dwKeyState, CPoint point);
	virtual DROPEFFECT OnDragOver(COleDataObject* pDataObject, DWORD dwKeyState, CPoint point);
	virtual void OnDragLeave();
	virtual BOOL OnDrop(COleDataObject* pDataObject, DROPEFFECT dropEffect, CPoint point);

protected:
	struct TabItem {
		CString label;
		CString fullPath;
		CMDIChildWnd* pChild = nullptr;
		int iconIndex = -1;
		CRect rect;
		CRect closeRect;
	};

	std::vector<TabItem> m_Tabs;
	int m_nCurSel;
	int m_nHoverTab;
	bool m_bHoverClose;
	int m_nDropTab;
	int m_nScrollOffset;
	int m_nTotalTabsWidth;
	int m_nHoverScroll; // -1 = left, 1 = right, 0 = none
	bool m_bTabsOnBottom;
	bool m_bTrackingMouse;

	CRect m_rcTabsArea;
	CRect m_rcScrollLeft;
	CRect m_rcScrollRight;

	CFont m_SelFont;
	CFont m_UnselFont;
	int m_nIdealHeight;
	int m_nDpi;

	CToolTipCtrl m_ToolTip;
	int m_nToolTipTab;
	bool m_bToolTipClose;

	CTabDropTarget m_DropTarget;
	CString m_LastDropFolder;
	CString m_DropFolder;
	CSelRowArray m_DropFiles;
	bool m_bDragDataAcceptable = false;

	void InitFonts();
	void RecalcLayout();
	void EnsureVisible(int nIndex);
	int HitTestTab(CPoint pt, bool* pbOnClose = nullptr) const;
	void CloseTab(int nIndex);
	void ActivateTab(int nIndex);
	void UpdateToolTip(CPoint pt);

	virtual BOOL PreTranslateMessage(MSG* pMsg);

	afx_msg int OnCreate(LPCREATESTRUCT lpCreateStruct);
	afx_msg void OnDestroy();
	afx_msg void OnSize(UINT nType, int cx, int cy);
	afx_msg BOOL OnEraseBkgnd(CDC* pDC);
	afx_msg void OnPaint();
	afx_msg void OnLButtonDown(UINT nFlags, CPoint point);
	afx_msg void OnLButtonDblClk(UINT nFlags, CPoint point);
	afx_msg void OnMButtonDown(UINT nFlags, CPoint point);
	afx_msg void OnRButtonDown(UINT nFlags, CPoint point);
	afx_msg void OnMouseMove(UINT nFlags, CPoint point);
	afx_msg LRESULT OnMouseLeave(WPARAM wParam, LPARAM lParam);
	afx_msg BOOL OnMouseWheel(UINT nFlags, short zDelta, CPoint pt);

	DECLARE_MESSAGE_MAP()
};

#endif // __WINDOW_TAB_CONTROL_H__
