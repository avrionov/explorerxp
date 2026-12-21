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
#include "resource.h"
#include "docselect.h"
#include "menubutton.h"
#include "Globals.h"
#include "Themes.h"
#include "SplitPath.h"
#include "Options.h"
#include "shlwapi.h"
#include "ExplorerXPDoc.h"

#include "debug_new.h"

#define ID_TABHEIGHT_OLD 44
//#define DS_HEIGHT				ID_TABHEIGHT+4		// Default
//is 22.
//#define DS_WIDTH				110		// Default is
//110.
#define DS_LEFT_MARGIN 2 // Default is 2.
//#define DS_TIMER_ID				1		// Default is 1.
#define ID_VIEWTAB 1005
#define ID_CLOSEBTN 1006

CDocSelector::CDocSelector() {
  m_iNextButtonStart = DS_LEFT_MARGIN;
  m_iSelectedButton = 0;
  m_TabHeight = m_ViewTabCtrl.GetIdealHeight();
}

CDocSelector::~CDocSelector() {}

BEGIN_MESSAGE_MAP(CDocSelector, CControlBar)
//{{AFX_MSG_MAP(CDocSelector)
ON_WM_SIZE()
ON_WM_CREATE()
ON_WM_ERASEBKGND()
ON_WM_PAINT()
ON_WM_TIMER()
ON_WM_DESTROY()
ON_WM_LBUTTONDBLCLK()
//}}AFX_MSG_MAP
END_MESSAGE_MAP()

void CDocSelector::OnDestroy() {
  RemoveAll();
  CControlBar::OnDestroy();
}

void CDocSelector::RemoveAll() {
  m_iNextButtonStart = 0;
  m_iSelectedButton = -1;
}

void CDocSelector::OnSize(UINT nType, int cx, int cy) {
  CControlBar::OnSize(nType, cx, cy);

  if (!m_ViewTabCtrl.GetSafeHwnd())
    return;

  CRect rect;
  GetClientRect(rect);
  m_ViewTabCtrl.SetTabsOnBottom((GetBarStyle() & CBRS_ALIGN_BOTTOM) != 0);
  m_ViewTabCtrl.MoveWindow(0, 0, rect.Width(), rect.Height(), FALSE);
}

int CDocSelector::OnCreate(LPCREATESTRUCT lpCreateStruct) {
  if (CControlBar::OnCreate(lpCreateStruct) == -1)
    return -1;

  m_ViewTabCtrl.Create(WS_CHILD | WS_VISIBLE, CRect(0, 0, 0, 0), this,
                       ID_VIEWTAB);
  m_TabHeight = m_ViewTabCtrl.GetIdealHeight();

  ModifyStyle(0, WS_CLIPCHILDREN);
  return 0;
}

CSize CDocSelector::CalcFixedLayout(BOOL bStretch, BOOL bHorz) {
  // Get border size (values will be negative)
  CRect rBorder;
  rBorder.SetRectEmpty();
  CalcInsideRect(rBorder, bHorz);

  // The Y value is the sum of the calculated height from DrawText,
  // plus the top and bottom border.
  CSize size;
  size.cx = 32767;
  size.cy = m_TabHeight;
  size.cy += (-rBorder.Height());

  return size;
}

void CDocSelector::OnUpdateCmdUI(CFrameWnd *pTarget, BOOL bDisableIfNoHndler) {
  CMDIFrameWnd *pFrame = static_cast<CMDIFrameWnd *>(AfxGetApp()->m_pMainWnd);

  if (pFrame == NULL)
    return;

  CMDIChildWnd *pChild = static_cast<CMDIChildWnd *>(pFrame->GetActiveFrame());
  CView *pActiveView = reinterpret_cast<CView *>(pChild->GetActiveView());

  if (pActiveView == NULL) {
    m_ViewTabCtrl.ShowWindow(SW_HIDE);
    return;
  } else {
    if (!m_ViewTabCtrl.IsWindowVisible())
      m_ViewTabCtrl.ShowWindow(SW_SHOW);
  }

  int iSel = -1;
  if (pChild->IsKindOf(RUNTIME_CLASS(CMDIChildWnd))) {
    CString strWin;
    for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); ++nTabs) {
      CString szLabel;

      CMDIChildWnd *pViewAt = GetTabInfo(nTabs, szLabel);
      ASSERT_KINDOF(CMDIChildWnd, pViewAt);

      pViewAt->GetWindowText(strWin);

      CString tabText;
      m_ViewTabCtrl.GetTabText(nTabs, tabText);

      CString newTabText = MakeTabName(strWin);

      if (newTabText != tabText)
        SetViewName(strWin, pViewAt);

      if (pViewAt == pChild)
        iSel = nTabs;
    }
  }

  m_ViewTabCtrl.SetCurSel(iSel);

  //	UpdateDialogControls(pTarget, bDisableIfNoHndler);
}

BOOL CDocSelector::OnEraseBkgnd(CDC *pDC) { return TRUE; }

void CDocSelector::OnPaint() {
  CPaintDC dc(this); // device context for painting
  CRect r;
  GetClientRect(r);
  // Draw Seperator line from others controls.
  dc.FillSolidRect(r, ::GetSysColor(COLOR_3DFACE));
  // dc.Draw3dRect( r.left, r.top, r.right, r.top + 2, GetSysColor(
  // COLOR_3DSHADOW ), GetSysColor( COLOR_3DHILIGHT ) );
}

CString CDocSelector::MakeTabName(const TCHAR *name) {
  CString cs;
  TCHAR path[_SPLIT_MAX_PATH];
  wcsncpy(path, name, _SPLIT_MAX_PATH);

  //	'path' is Output from 'wcsncpy', which may not zero-terminate it
  //223
  path[_SPLIT_MAX_PATH - 1] = 0;

  if (gOptions.m_bStripPath)
    PathStripPath(path);

  PathRemoveBackslash(path);

  cs = path;

  if (gOptions.m_bLimitChars)
    if (cs.GetLength() > static_cast<int>(gOptions.m_CharLimit)) {
      cs = cs.Right(gOptions.m_CharLimit);
      cs.Insert(0, _T("..."));
    }
  return cs;
}

CMDIChildWnd *CDocSelector::GetTabInfo(int nTab, CString &szLabel) {
  CMDIChildWnd *pView = m_ViewTabCtrl.GetMDIChild(nTab);
  if (pView)
    pView->GetWindowText(szLabel);
  return pView;
}

int GetFolderIconEx(const TCHAR *folder);

void CDocSelector::AddView(const TCHAR *csName, CMDIChildWnd *pView) {
  if (!m_ViewTabCtrl.GetSafeHwnd())
    return;

  CString cs = MakeTabName(csName);
  m_ViewTabCtrl.InsertTab(m_ViewTabCtrl.GetItemCount(), cs, CString(csName),
                          pView, GetFolderIconEx(csName));
}

void CDocSelector::RemoveView(CMDIChildWnd *pView) {
  ASSERT(pView->IsKindOf(RUNTIME_CLASS(CMDIChildWnd)));

  if (!m_ViewTabCtrl.GetSafeHwnd())
    return;

  for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); nTabs++) {
    if (m_ViewTabCtrl.GetMDIChild(nTabs) == pView) {
      m_ViewTabCtrl.DeleteTab(nTabs);
      break;
    }
  }
}

void CDocSelector::UpdateTabs() {
  for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); nTabs++) {
    CString szLabel;
    GetTabInfo(nTabs, szLabel);
    CString csName = MakeTabName(szLabel);
    m_ViewTabCtrl.SetTabText(nTabs, csName, szLabel);
  }
  m_ViewTabCtrl.Invalidate(FALSE);
}

void CDocSelector::SetViewName(const TCHAR *cs, CMDIChildWnd *pView) {
  ASSERT(pView->IsKindOf(RUNTIME_CLASS(CMDIChildWnd)));

  if (!m_ViewTabCtrl.GetSafeHwnd())
    return;

  CString csName = MakeTabName(cs);
  for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); nTabs++) {
    if (m_ViewTabCtrl.GetMDIChild(nTabs) == pView) {
      m_ViewTabCtrl.SetTabText(nTabs, csName, CString(cs));
      break;
    }
  }
}

int CDocSelector::GetWindowNum() { return m_ViewTabCtrl.GetItemCount(); }

bool CDocSelector::SelectDocument(const TCHAR *document_name) {
  CString strWin;

  if (m_ViewTabCtrl.m_hWnd == NULL)
    return false;

  for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); ++nTabs) {
    CString szLabel;

    CMDIChildWnd *pViewAt = GetTabInfo(nTabs, szLabel);
    ASSERT_KINDOF(CMDIChildWnd, pViewAt);

    if (_tcsicmp(szLabel, document_name) == 0) {
    //  BOOL bMaximized;
      CMDIFrameWnd *pMDIFrame = static_cast<CMDIFrameWnd *>(AfxGetMainWnd());
      //CMDIChildWnd *pActiveChild = pMDIFrame->MDIGetActive(&bMaximized);

      /*if (bMaximized) {
        DisableSync();
        if (pViewAt)
          while (pActiveChild != pViewAt) {
            pMDIFrame->MDINext();
            pActiveChild = pMDIFrame->MDIGetActive(&bMaximized);
          }
        EnableSync();
        SyncUI(document_name);
      } else */
          if (pViewAt)
                pMDIFrame->MDIActivate(pViewAt);
      return true;
    }
  }
  return false;
}

void CDocSelector::GetTabs(CStringAr &tabs) {
  tabs.clear();

  CString strWin;
  if (m_ViewTabCtrl.m_hWnd == NULL)
    return;

  for (int nTabs = 0; nTabs < m_ViewTabCtrl.GetItemCount(); ++nTabs) {
    CString szLabel;
    GetTabInfo(nTabs, szLabel);
    tabs.push_back(szLabel);
  }
}

void CDocSelector::reDraw() {
  if (m_ViewTabCtrl.GetSafeHwnd()) {
    m_ViewTabCtrl.SetTabsOnBottom((GetBarStyle() & CBRS_ALIGN_BOTTOM) != 0);
    m_ViewTabCtrl.Invalidate(FALSE);
  }
}

void CDocSelector::OnLButtonDblClk(UINT nFlags, CPoint pt) {
  AfxGetMainWnd()->SendMessage(WM_COMMAND, ID_FILE_NEW);
}