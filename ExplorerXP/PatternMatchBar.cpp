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
#include "PatternMatchBar.h"
#include "globals.h"
#include "ExplorerXPView.h"
#include <uxtheme.h>
#pragma comment(lib, "uxtheme.lib")


CPatternMatchBar::CPatternMatchBar(CWnd* pParent /*=NULL*/)
    : CDialogBar(), m_bUpdating(false) {
    //{{AFX_DATA_INIT(CPatternMatchBar)
    // NOTE: the ClassWizard will add member initialization here
    //}}AFX_DATA_INIT
}

LRESULT CPatternMatchBar::OnInitDialog(WPARAM wParam, LPARAM lParam) {
    Default();
    if (!UpdateData(FALSE)) {
        TRACE0("Warning: UpdateData failed during dialog init.\n");
    }

    ModifyStyle(0, WS_CLIPCHILDREN);

    if (m_PatternEdit.GetSafeHwnd()) {
        m_PatternEdit.SendMessage(EM_SETCUEBANNER, FALSE, (LPARAM)L"Filter folder...");
    }

    if (m_ClearBtn.GetSafeHwnd()) {
        m_ClearBtn.SetWindowText(L"\u00D7");
        m_ClearBtn.ModifyStyle(0, BS_FLAT);
        m_ClearBtn.EnableWindow(FALSE);
    }

    return TRUE;
}

void CPatternMatchBar::DoDataExchange(CDataExchange* pDX) {
    CDialogBar::DoDataExchange(pDX);
    //{{AFX_DATA_MAP(CPatternMatchBar)
    DDX_Control(pDX, IDC_PATTERN, m_PatternEdit);
    DDX_Control(pDX, IDC_PATTERN_CLEAR, m_ClearBtn);
    //}}AFX_DATA_MAP
}

BEGIN_MESSAGE_MAP(CPatternMatchBar, CDialogBar)
    //{{AFX_MSG_MAP(CPatternMatchBar)
    ON_MESSAGE(WM_INITDIALOG, OnInitDialog)
    ON_WM_SIZE()
    ON_WM_ERASEBKGND()
    ON_EN_CHANGE(IDC_PATTERN, OnChangePattern)
    ON_BN_CLICKED(IDC_PATTERN_CLEAR, OnClearPattern)
    //}}AFX_MSG_MAP
END_MESSAGE_MAP()

/////////////////////////////////////////////////////////////////////////////
// CPatternMatchBar message handlers

void CPatternMatchBar::OnUpdateCmdUI(CFrameWnd* /*pTarget*/, BOOL /*bDisableIfNoHandler*/) {
    UpdateDialogControls(this, FALSE);
    if (::IsWindow(m_ClearBtn.GetSafeHwnd()) && ::IsWindow(m_PatternEdit.GetSafeHwnd())) {
        BOOL hasText = (m_PatternEdit.GetWindowTextLength() > 0);
        if (m_ClearBtn.IsWindowEnabled() != hasText) {
            m_ClearBtn.EnableWindow(hasText);
        }
    }
}

void CPatternMatchBar::OnSize(UINT nType, int cx, int cy) {
    CDialogBar::OnSize(nType, cx, cy);

    CWnd* pWnd = GetDlgItem(IDC_PATTERN);
    CWnd* pClearBtn = GetDlgItem(IDC_PATTERN_CLEAR);

    if (!pWnd)
        return;

    CRect rcAddr;
    CRect rcClient;
    GetClientRect(rcClient);

    pWnd->GetWindowRect(rcAddr);
    ScreenToClient(rcAddr);

    int btnWidth = pClearBtn ? rcAddr.Height() : 0;
    int spacing = pClearBtn ? 2 : 0;
    int width = max(0, rcClient.Width() - 8 - btnWidth - spacing);
    int yPos = (rcClient.Height() - rcAddr.Height()) / 2;

    pWnd->MoveWindow(4, yPos, width, rcAddr.Height());

    if (pClearBtn) {
        pClearBtn->MoveWindow(4 + width + spacing, yPos, btnWidth, rcAddr.Height());
    }
}

BOOL CPatternMatchBar::OnEraseBkgnd(CDC* pDC) {
    CRect rc;
    GetClientRect(rc);
    if (SUCCEEDED(::DrawThemeParentBackground(m_hWnd, pDC->GetSafeHdc(), &rc))) {
        return TRUE;
    }
    return CDialogBar::OnEraseBkgnd(pDC);
}

void CPatternMatchBar::OnClearPattern() {
    if (::IsWindow(m_PatternEdit.GetSafeHwnd())) {
        m_PatternEdit.SetWindowText(EMPTYSTR);
        OnChangePattern();
    }
}

void CPatternMatchBar::OnChangePattern() {
    if (m_bUpdating)
        return;

    CString pattern = GetPattern();
    CExplorerXPView* pView = GetCurrentView();
    if (pView) {
        pView->SetFilter(pattern);
    }
}

CString CPatternMatchBar::GetPattern() const {
    CString pattern;
    if (::IsWindow(m_PatternEdit.GetSafeHwnd())) {
        m_PatternEdit.GetWindowText(pattern);
    }
    return pattern;
}

void CPatternMatchBar::SetPattern(const TCHAR* pattern) {
    if (!::IsWindow(m_PatternEdit.GetSafeHwnd()))
        return;

    CString current;
    m_PatternEdit.GetWindowText(current);
    CString target = pattern ? pattern : EMPTYSTR;
    if (current == target)
        return;

    m_bUpdating = true;
    m_PatternEdit.SetWindowText(target);
    m_bUpdating = false;
}

void CPatternMatchBar::FocusOnPattern() {
    if (::IsWindow(m_PatternEdit.GetSafeHwnd())) {
        m_PatternEdit.SetFocus();
        m_PatternEdit.SetSel(0, -1);
    }
}

BOOL CPatternMatchBar::PreTranslateMessage(MSG* pMsg) {
    if (pMsg->message == WM_KEYDOWN) {
        if (pMsg->wParam == VK_ESCAPE) {
            CString current = GetPattern();
            if (!current.IsEmpty()) {
                m_PatternEdit.SetWindowText(EMPTYSTR);
            } else if (CExplorerXPView* pView = GetCurrentView()) {
                pView->SetFocus();
            }
            return TRUE;
        }

        if (pMsg->wParam == VK_RETURN) {
            if (CExplorerXPView* pView = GetCurrentView()) {
                pView->SetFocus();
            }
            return TRUE;
        }
    }

    if (pMsg->message >= WM_KEYFIRST && pMsg->message <= WM_KEYLAST) {
        // Dispatch keyboard messages directly to the edit control (skip main frame accelerators)
        ::TranslateMessage(pMsg);
        ::DispatchMessage(pMsg);
        return TRUE;
    }

    return CDialogBar::PreTranslateMessage(pMsg);
}
