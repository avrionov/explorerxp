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
#include "WindowTabCtrl.h"
#include "globals.h"
#include "ExplorerXPView.h"
#include "ExplorerXPDoc.h"
#include "SplitPath.h"
#include "FileShellAttributes.h"

#include <algorithm>

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

namespace {

constexpr COLORREF CLR_STRIP_BG        = RGB(238, 238, 238);
constexpr COLORREF CLR_STRIP_BORDER    = RGB(204, 204, 204);
constexpr COLORREF CLR_TAB_DIVIDER     = RGB(208, 208, 208);
constexpr COLORREF CLR_TAB_ACTIVE_BG   = RGB(255, 255, 255);
constexpr COLORREF CLR_TAB_HOVER_BG    = RGB(224, 224, 224);
constexpr COLORREF CLR_TAB_DROP_BG     = RGB(204, 228, 247);
constexpr COLORREF CLR_ACCENT_BLUE     = RGB(0, 120, 215);
constexpr COLORREF CLR_TEXT_ACTIVE     = RGB(16, 16, 16);
constexpr COLORREF CLR_TEXT_INACTIVE   = RGB(64, 64, 64);
constexpr COLORREF CLR_CLOSE_ICON      = RGB(105, 105, 105);
constexpr COLORREF CLR_CLOSE_HOVER_BG  = RGB(232, 17, 35);
constexpr COLORREF CLR_CLOSE_HOVER_FG  = RGB(255, 255, 255);
constexpr COLORREF CLR_SCROLL_ENABLED  = RGB(60, 60, 60);
constexpr COLORREF CLR_SCROLL_DISABLED = RGB(175, 175, 175);

} // namespace

int GetFolderIconEx(const TCHAR* folder) {
	if (_tcsicmp(folder, CONST_MYCOMPUTER) == 0)
		return gnMyComputer;

	if (_tcsicmp(folder, CONST_RECYCLEBIN) == 0) {
		ITEMIDLIST* pidl_recycle = nullptr;
		if (SUCCEEDED(::SHGetSpecialFolderLocation(NULL, CSIDL_BITBUCKET, &pidl_recycle)) &&
		    pidl_recycle) {
			SHFILEINFO sfi = {};
			::SHGetFileInfo(reinterpret_cast<LPCTSTR>(pidl_recycle), 0, &sfi, sizeof(sfi),
			                SHGFI_PIDL | SHGFI_DISPLAYNAME | SHGFI_SYSICONINDEX |
			                    SHGFI_SMALLICON | SHGFI_LINKOVERLAY);
			::CoTaskMemFree(pidl_recycle);
			return sfi.iIcon;
		}
	}
	return CFileShellAttributes::GetFileIcon(folder);
}

/////////////////////////////////////////////////////////////////////////////
// CWindowTabCtrl

CWindowTabCtrl::CWindowTabCtrl()
    : m_nCurSel(-1),
      m_nHoverTab(-1),
      m_bHoverClose(false),
      m_nDropTab(-1),
      m_nScrollOffset(0),
      m_nTotalTabsWidth(0),
      m_nHoverScroll(0),
      m_bTabsOnBottom(false),
      m_bTrackingMouse(false),
      m_nIdealHeight(30),
      m_nDpi(96),
      m_nToolTipTab(-1),
      m_bToolTipClose(false) {
	InitFonts();
}

CWindowTabCtrl::~CWindowTabCtrl() {
	m_SelFont.DeleteObject();
	m_UnselFont.DeleteObject();
}

BEGIN_MESSAGE_MAP(CWindowTabCtrl, CWnd)
	ON_WM_CREATE()
	ON_WM_DESTROY()
	ON_WM_SIZE()
	ON_WM_ERASEBKGND()
	ON_WM_PAINT()
	ON_WM_LBUTTONDOWN()
	ON_WM_LBUTTONDBLCLK()
	ON_WM_MBUTTONDOWN()
	ON_WM_RBUTTONDOWN()
	ON_WM_MOUSEMOVE()
	ON_MESSAGE(WM_MOUSELEAVE, OnMouseLeave)
	ON_WM_MOUSEWHEEL()
END_MESSAGE_MAP()

void CWindowTabCtrl::InitFonts() {
	m_SelFont.DeleteObject();
	m_UnselFont.DeleteObject();

	HDC hScreenDC = ::GetDC(NULL);
	m_nDpi = hScreenDC ? ::GetDeviceCaps(hScreenDC, LOGPIXELSX) : 96;

	LOGFONT lf = {};
	NONCLIENTMETRICS ncm = {};
	ncm.cbSize = sizeof(ncm);
	if (::SystemParametersInfo(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
		lf = ncm.lfMessageFont;
	} else {
		_tcscpy_s(lf.lfFaceName, _T("Segoe UI"));
	}

	// Use the standard system UI message font so tab text matches the rest of the UI
	lf.lfQuality = CLEARTYPE_QUALITY;

	lf.lfWeight = FW_NORMAL;
	m_UnselFont.CreateFontIndirect(&lf);

	lf.lfWeight = FW_BOLD;
	m_SelFont.CreateFontIndirect(&lf);

	if (hScreenDC) {
		HFONT hOld = static_cast<HFONT>(::SelectObject(hScreenDC, m_SelFont.GetSafeHandle()));
		TEXTMETRIC tm = {};
		::GetTextMetrics(hScreenDC, &tm);
		if (hOld)
			::SelectObject(hScreenDC, hOld);
		::ReleaseDC(NULL, hScreenDC);

		int padY = ::MulDiv(10, m_nDpi, 96);
		m_nIdealHeight = (std::max)(::MulDiv(24, m_nDpi, 96),
		                            static_cast<int>(tm.tmHeight + tm.tmExternalLeading) + padY);
	}
}

BOOL CWindowTabCtrl::Create(DWORD dwStyle, const RECT& rect, CWnd* pParentWnd, UINT nID) {
	CString clsName = AfxRegisterWndClass(
	    CS_DBLCLKS, ::LoadCursor(NULL, IDC_ARROW), NULL, NULL);
	return CWnd::Create(clsName, _T(""), dwStyle, rect, pParentWnd, nID);
}

int CWindowTabCtrl::OnCreate(LPCREATESTRUCT lpCreateStruct) {
	if (CWnd::OnCreate(lpCreateStruct) == -1)
		return -1;

	InitFonts();

	if (m_ToolTip.Create(this, TTS_ALWAYSTIP | TTS_NOPREFIX)) {
		m_ToolTip.AddTool(this, _T(""));
		m_ToolTip.SetMaxTipWidth(600);
		m_ToolTip.Activate(TRUE);
	}

	m_DropTarget.Register(this);
	return 0;
}

void CWindowTabCtrl::OnDestroy() {
	m_DropTarget.Revoke();
	CWnd::OnDestroy();
}

int CWindowTabCtrl::GetIdealHeight() const {
	return m_nIdealHeight;
}

void CWindowTabCtrl::SetTabsOnBottom(bool bBottom) {
	if (m_bTabsOnBottom != bBottom) {
		m_bTabsOnBottom = bBottom;
		if (::IsWindow(m_hWnd)) {
			RecalcLayout();
			Invalidate(FALSE);
		}
	}
}

void CWindowTabCtrl::SetCurSel(int nIndex) {
	if (nIndex < -1 || nIndex >= static_cast<int>(m_Tabs.size()))
		return;
	if (m_nCurSel == nIndex)
		return;

	m_nCurSel = nIndex;
	RecalcLayout();
	if (m_nCurSel >= 0) {
		EnsureVisible(m_nCurSel);
	}
	if (::IsWindow(m_hWnd))
		Invalidate(FALSE);
}

int CWindowTabCtrl::InsertTab(int nIndex, const CString& label, const CString& fullPath,
                              CMDIChildWnd* pChild, int iconIndex) {
	if (nIndex < 0 || nIndex > static_cast<int>(m_Tabs.size()))
		nIndex = static_cast<int>(m_Tabs.size());

	TabItem item;
	item.label = label;
	item.fullPath = fullPath;
	item.pChild = pChild;
	item.iconIndex = iconIndex;
	m_Tabs.insert(m_Tabs.begin() + nIndex, std::move(item));

	if (m_nCurSel >= nIndex)
		++m_nCurSel;

	RecalcLayout();
	if (::IsWindow(m_hWnd))
		Invalidate(FALSE);
	return nIndex;
}

void CWindowTabCtrl::DeleteTab(int nIndex) {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size()))
		return;

	m_Tabs.erase(m_Tabs.begin() + nIndex);
	if (m_nCurSel == nIndex) {
		m_nCurSel = -1;
	} else if (m_nCurSel > nIndex) {
		--m_nCurSel;
	}
	if (m_nHoverTab == nIndex) {
		m_nHoverTab = -1;
		m_bHoverClose = false;
	} else if (m_nHoverTab > nIndex) {
		--m_nHoverTab;
	}
	if (m_nDropTab == nIndex)
		m_nDropTab = -1;

	RecalcLayout();
	if (::IsWindow(m_hWnd))
		Invalidate(FALSE);
}

void CWindowTabCtrl::DeleteAllTabs() {
	m_Tabs.clear();
	m_nCurSel = -1;
	m_nHoverTab = -1;
	m_bHoverClose = false;
	m_nDropTab = -1;
	m_nScrollOffset = 0;
	m_nTotalTabsWidth = 0;
	if (::IsWindow(m_hWnd))
		Invalidate(FALSE);
}

void CWindowTabCtrl::SetTabText(int nIndex, const CString& label, const CString& fullPath) {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size()))
		return;

	if (m_Tabs[nIndex].label != label || m_Tabs[nIndex].fullPath != fullPath) {
		m_Tabs[nIndex].label = label;
		m_Tabs[nIndex].fullPath = fullPath;
		RecalcLayout();
		if (::IsWindow(m_hWnd))
			Invalidate(FALSE);
	}
}

void CWindowTabCtrl::GetTabText(int nIndex, CString& text) const {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size())) {
		text.Empty();
		return;
	}
	text = m_Tabs[nIndex].label;
}

CString CWindowTabCtrl::GetTabFullPath(int nIndex) const {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size()))
		return EMPTYSTR;
	return m_Tabs[nIndex].fullPath;
}

CExplorerXPView* CWindowTabCtrl::GetView(int iID) const {
	CMDIChildWnd* pChild = GetMDIChild(iID);
	if (!pChild)
		return nullptr;
	return reinterpret_cast<CExplorerXPView*>(pChild->GetActiveView());
}

CMDIChildWnd* CWindowTabCtrl::GetMDIChild(int iID) const {
	if (iID < 0 || iID >= static_cast<int>(m_Tabs.size()))
		return nullptr;
	return m_Tabs[iID].pChild;
}

void CWindowTabCtrl::OnSize(UINT nType, int cx, int cy) {
	CWnd::OnSize(nType, cx, cy);
	RecalcLayout();
	Invalidate(FALSE);
}

void CWindowTabCtrl::RecalcLayout() {
	if (!::IsWindow(m_hWnd))
		return;

	CRect rcClient;
	GetClientRect(rcClient);
	if (rcClient.IsRectEmpty())
		return;

	CClientDC dc(this);
	CFont* pOldFont = dc.SelectObject(&m_SelFont);

	const int padLeft = ::MulDiv(10, m_nDpi, 96);
	const int padRight = ::MulDiv(6, m_nDpi, 96);
	const int closeSize = ::MulDiv(16, m_nDpi, 96);
	const int closeGap = ::MulDiv(6, m_nDpi, 96);
	const int minTabW = ::MulDiv(72, m_nDpi, 96);
	const int maxTabW = ::MulDiv(260, m_nDpi, 96);
	const int scrollBtnW = ::MulDiv(22, m_nDpi, 96);
	const int startX = ::MulDiv(2, m_nDpi, 96);

	std::vector<int> widths;
	widths.reserve(m_Tabs.size());
	int totalW = 0;

	for (const auto& tab : m_Tabs) {
		CSize sz = dc.GetTextExtent(tab.label);
		int w = padLeft + sz.cx + closeGap + closeSize + padRight;
		w = (std::max)(minTabW, (std::min)(maxTabW, w));
		widths.push_back(w);
		totalW += w;
	}

	if (pOldFont)
		dc.SelectObject(pOldFont);

	m_nTotalTabsWidth = totalW;

	bool bNeedsScroll = (startX + totalW > rcClient.Width() - 2);
	if (bNeedsScroll) {
		int rightEdge = rcClient.Width() - 2;
		m_rcScrollRight = CRect(rightEdge - scrollBtnW, 2, rightEdge, rcClient.Height() - 2);
		m_rcScrollLeft = CRect(m_rcScrollRight.left - scrollBtnW, 2, m_rcScrollRight.left,
		                       rcClient.Height() - 2);
		m_rcTabsArea = CRect(startX, 0, m_rcScrollLeft.left - 2, rcClient.Height());

		int maxScroll = (std::max)(0, totalW - m_rcTabsArea.Width());
		m_nScrollOffset = (std::max)(0, (std::min)(m_nScrollOffset, maxScroll));
	} else {
		m_rcScrollLeft.SetRectEmpty();
		m_rcScrollRight.SetRectEmpty();
		m_rcTabsArea = CRect(startX, 0, rcClient.Width() - 2, rcClient.Height());
		m_nScrollOffset = 0;
	}

	int x = m_rcTabsArea.left - m_nScrollOffset;
	int tabTop = m_bTabsOnBottom ? 0 : 2;
	int tabBottom = m_bTabsOnBottom ? rcClient.Height() - 2 : rcClient.Height();

	for (size_t i = 0; i < m_Tabs.size(); ++i) {
		int w = widths[i];
		m_Tabs[i].rect = CRect(x, tabTop, x + w, tabBottom);

		int cyMid = (tabTop + tabBottom) / 2;
		int cxRight = x + w - padRight;
		m_Tabs[i].closeRect = CRect(cxRight - closeSize, cyMid - closeSize / 2,
		                            cxRight, cyMid - closeSize / 2 + closeSize);
		x += w;
	}
}

void CWindowTabCtrl::EnsureVisible(int nIndex) {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size()))
		return;
	if (m_rcTabsArea.IsRectEmpty())
		return;

	const CRect& rcTab = m_Tabs[nIndex].rect;
	int delta = 0;
	if (rcTab.left < m_rcTabsArea.left) {
		delta = rcTab.left - m_rcTabsArea.left;
	} else if (rcTab.right > m_rcTabsArea.right) {
		delta = rcTab.right - m_rcTabsArea.right;
	}
	if (delta != 0) {
		m_nScrollOffset += delta;
		RecalcLayout();
	}
}

int CWindowTabCtrl::HitTestTab(CPoint pt, bool* pbOnClose) const {
	if (pbOnClose)
		*pbOnClose = false;

	if (!m_rcTabsArea.PtInRect(pt))
		return -1;

	for (size_t i = 0; i < m_Tabs.size(); ++i) {
		if (m_Tabs[i].rect.PtInRect(pt)) {
			if (pbOnClose && m_Tabs[i].closeRect.PtInRect(pt)) {
				*pbOnClose = true;
			}
			return static_cast<int>(i);
		}
	}
	return -1;
}

BOOL CWindowTabCtrl::OnEraseBkgnd(CDC* /*pDC*/) {
	return TRUE;
}

void CWindowTabCtrl::OnPaint() {
	CPaintDC paintDC(this);
	CRect rcClient;
	GetClientRect(rcClient);
	if (rcClient.IsRectEmpty())
		return;

	CDC dc;
	dc.CreateCompatibleDC(&paintDC);
	CBitmap bmp;
	bmp.CreateCompatibleBitmap(&paintDC, rcClient.Width(), rcClient.Height());
	CBitmap* pOldBmp = dc.SelectObject(&bmp);

	// 1. Strip background & separating border line
	dc.FillSolidRect(rcClient, CLR_STRIP_BG);
	if (m_bTabsOnBottom) {
		dc.FillSolidRect(0, 0, rcClient.Width(), 1, CLR_STRIP_BORDER);
	} else {
		dc.FillSolidRect(0, rcClient.Height() - 1, rcClient.Width(), 1, CLR_STRIP_BORDER);
	}

	// 2. Draw tabs clipped to m_rcTabsArea
	int savedDC = dc.SaveDC();
	dc.IntersectClipRect(m_rcTabsArea);
	dc.SetBkMode(TRANSPARENT);

	const int padLeft = ::MulDiv(10, m_nDpi, 96);
	const int closeGap = ::MulDiv(4, m_nDpi, 96);
	const int accentH = (std::max)(2, ::MulDiv(2, m_nDpi, 96));

	for (int i = 0; i < static_cast<int>(m_Tabs.size()); ++i) {
		const TabItem& tab = m_Tabs[i];
		if (tab.rect.right <= m_rcTabsArea.left || tab.rect.left >= m_rcTabsArea.right)
			continue;

		const bool bSelected = (i == m_nCurSel);
		const bool bHovered = (i == m_nHoverTab);
		const bool bDropTarget = (i == m_nDropTab);

		CRect rcTab = tab.rect;

		if (bDropTarget) {
			dc.FillSolidRect(rcTab, CLR_TAB_DROP_BG);
			CPen pen(PS_SOLID, 1, CLR_ACCENT_BLUE);
			CPen* pOldPen = dc.SelectObject(&pen);
			CBrush* pOldBrush = static_cast<CBrush*>(dc.SelectStockObject(NULL_BRUSH));
			dc.Rectangle(rcTab);
			dc.SelectObject(pOldBrush);
			dc.SelectObject(pOldPen);
		} else if (bSelected) {
			dc.FillSolidRect(rcTab, CLR_TAB_ACTIVE_BG);

			// Side borders
			dc.FillSolidRect(rcTab.left, rcTab.top, 1, rcTab.Height(), CLR_STRIP_BORDER);
			dc.FillSolidRect(rcTab.right - 1, rcTab.top, 1, rcTab.Height(), CLR_STRIP_BORDER);

			// Accent bar along outer edge
			if (m_bTabsOnBottom) {
				dc.FillSolidRect(rcTab.left, rcTab.bottom - accentH, rcTab.Width(), accentH,
				                 CLR_ACCENT_BLUE);
			} else {
				dc.FillSolidRect(rcTab.left, rcTab.top, rcTab.Width(), accentH,
				                 CLR_ACCENT_BLUE);
			}
		} else {
			if (bHovered) {
				CRect rcHover = rcTab;
				if (!m_bTabsOnBottom)
					rcHover.bottom -= 1;
				else
					rcHover.top += 1;
				dc.FillSolidRect(rcHover, CLR_TAB_HOVER_BG);
			}

			// Subtle vertical divider between adjacent inactive tabs
			bool bNextActiveOrHover = (i + 1 == m_nCurSel) || (i + 1 == m_nHoverTab);
			if (!bHovered && !bNextActiveOrHover && i + 1 < static_cast<int>(m_Tabs.size())) {
				int divInset = ::MulDiv(6, m_nDpi, 96);
				dc.FillSolidRect(rcTab.right - 1, rcTab.top + divInset, 1,
				                 (std::max)(2, rcTab.Height() - divInset * 2), CLR_TAB_DIVIDER);
			}
		}

		// Tab label
		CFont* pOldFont = dc.SelectObject(bSelected ? &m_SelFont : &m_UnselFont);
		dc.SetTextColor(bSelected ? CLR_TEXT_ACTIVE : CLR_TEXT_INACTIVE);

		CRect rcText = rcTab;
		rcText.left += padLeft;
		rcText.right = tab.closeRect.left - closeGap;
		if (!m_bTabsOnBottom && bSelected)
			rcText.top += 1;

		if (rcText.Width() > 4) {
			dc.DrawText(tab.label, rcText,
			            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
		}
		if (pOldFont)
			dc.SelectObject(pOldFont);

		// Per-tab close button (shown on selected or hovered tab)
		if (bSelected || bHovered) {
			CRect rcClose = tab.closeRect;
			bool bCloseHot = bHovered && m_bHoverClose;
			if (bCloseHot) {
				dc.FillSolidRect(rcClose, CLR_CLOSE_HOVER_BG);
			}
			CPen xPen(PS_SOLID, (std::max)(1, ::MulDiv(1, m_nDpi, 96)),
			          bCloseHot ? CLR_CLOSE_HOVER_FG : CLR_CLOSE_ICON);
			CPen* pOldPen = dc.SelectObject(&xPen);
			int inset = ::MulDiv(4, m_nDpi, 96);
			int x1 = rcClose.left + inset;
			int y1 = rcClose.top + inset;
			int x2 = rcClose.right - inset - 1;
			int y2 = rcClose.bottom - inset - 1;
			dc.MoveTo(x1, y1);
			dc.LineTo(x2 + 1, y2 + 1);
			dc.MoveTo(x2, y1);
			dc.LineTo(x1 - 1, y2 + 1);
			dc.SelectObject(pOldPen);
		}
	}

	dc.RestoreDC(savedDC);

	// 3. Draw overflow scroll buttons if needed
	if (!m_rcScrollLeft.IsRectEmpty() && !m_rcScrollRight.IsRectEmpty()) {
		int maxScroll = (std::max)(0, m_nTotalTabsWidth - m_rcTabsArea.Width());
		bool canLeft = (m_nScrollOffset > 0);
		bool canRight = (m_nScrollOffset < maxScroll);

		auto drawArrowBtn = [&](const CRect& rcBtn, bool bLeft, bool bEnabled, bool bHot) {
			if (bHot && bEnabled) {
				dc.FillSolidRect(rcBtn, CLR_TAB_HOVER_BG);
			}
			COLORREF clr = bEnabled ? CLR_SCROLL_ENABLED : CLR_SCROLL_DISABLED;
			CPen pen(PS_SOLID, (std::max)(1, ::MulDiv(1, m_nDpi, 96)), clr);
			CPen* pOldPen = dc.SelectObject(&pen);
			int cx = (rcBtn.left + rcBtn.right) / 2;
			int cy = (rcBtn.top + rcBtn.bottom) / 2;
			int d = ::MulDiv(3, m_nDpi, 96);
			if (bLeft) {
				dc.MoveTo(cx + d / 2, cy - d);
				dc.LineTo(cx - d / 2 - 1, cy);
				dc.MoveTo(cx - d / 2, cy);
				dc.LineTo(cx + d / 2 + 1, cy + d + 1);
			} else {
				dc.MoveTo(cx - d / 2, cy - d);
				dc.LineTo(cx + d / 2 + 1, cy);
				dc.MoveTo(cx + d / 2, cy);
				dc.LineTo(cx - d / 2 - 1, cy + d + 1);
			}
			dc.SelectObject(pOldPen);
		};

		drawArrowBtn(m_rcScrollLeft, true, canLeft, m_nHoverScroll == -1);
		drawArrowBtn(m_rcScrollRight, false, canRight, m_nHoverScroll == 1);
	}

	paintDC.BitBlt(0, 0, rcClient.Width(), rcClient.Height(), &dc, 0, 0, SRCCOPY);
	dc.SelectObject(pOldBmp);
}

void CWindowTabCtrl::ActivateTab(int nIndex) {
	if (nIndex < 0 || nIndex >= static_cast<int>(m_Tabs.size()))
		return;

	SetCurSel(nIndex);
	if (::IsWindow(m_hWnd))
		UpdateWindow();

	CMDIChildWnd* pChild = m_Tabs[nIndex].pChild;
	CMDIFrameWnd* pMDIFrame = static_cast<CMDIFrameWnd*>(AfxGetMainWnd());
	if (pMDIFrame && pChild && pMDIFrame->MDIGetActive() != pChild) {
		HWND hMdiClient = pMDIFrame->m_hWndMDIClient;
		if (hMdiClient)
			::SendMessage(hMdiClient, WM_SETREDRAW, FALSE, 0);

		pMDIFrame->MDIActivate(pChild);

		if (hMdiClient) {
			::SendMessage(hMdiClient, WM_SETREDRAW, TRUE, 0);
			::RedrawWindow(hMdiClient, NULL, NULL,
			               RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
		}
	}
}

void CWindowTabCtrl::CloseTab(int nIndex) {
	CExplorerXPView* pView = GetView(nIndex);
	if (pView) {
		CExplorerXPDoc* pDoc = pView->GetDocument();
		if (pDoc) {
			pDoc->OnCloseDocument();
		}
	}
}

void CWindowTabCtrl::OnLButtonDown(UINT nFlags, CPoint point) {
	if (!m_rcScrollLeft.IsRectEmpty() && m_rcScrollLeft.PtInRect(point)) {
		int step = ::MulDiv(120, m_nDpi, 96);
		m_nScrollOffset = (std::max)(0, m_nScrollOffset - step);
		RecalcLayout();
		Invalidate(FALSE);
		return;
	}
	if (!m_rcScrollRight.IsRectEmpty() && m_rcScrollRight.PtInRect(point)) {
		int step = ::MulDiv(120, m_nDpi, 96);
		int maxScroll = (std::max)(0, m_nTotalTabsWidth - m_rcTabsArea.Width());
		m_nScrollOffset = (std::min)(maxScroll, m_nScrollOffset + step);
		RecalcLayout();
		Invalidate(FALSE);
		return;
	}

	bool bOnClose = false;
	int idx = HitTestTab(point, &bOnClose);
	if (idx >= 0) {
		if (bOnClose) {
			CloseTab(idx);
		} else {
			ActivateTab(idx);
		}
		return;
	}

	CWnd::OnLButtonDown(nFlags, point);
}

void CWindowTabCtrl::OnLButtonDblClk(UINT nFlags, CPoint point) {
	int idx = HitTestTab(point);
	if (idx < 0 && m_rcScrollLeft.PtInRect(point) == FALSE &&
	    m_rcScrollRight.PtInRect(point) == FALSE) {
		AfxGetMainWnd()->SendMessage(WM_COMMAND, ID_FILE_NEW);
		return;
	}
	CWnd::OnLButtonDblClk(nFlags, point);
}

void CWindowTabCtrl::OnMButtonDown(UINT nFlags, CPoint point) {
	int idx = HitTestTab(point);
	if (idx >= 0) {
		CloseTab(idx);
		return;
	}
	CWnd::OnMButtonDown(nFlags, point);
}

void CWindowTabCtrl::OnRButtonDown(UINT nFlags, CPoint point) {
	int item = HitTestTab(point);
	CExplorerXPView* pView = (item >= 0) ? GetView(item) : nullptr;

	POINT ptScreen = point;
	ClientToScreen(&ptScreen);

	CMenu menu;
	menu.LoadMenu(IDR_TABMENU);
	CMenu* pPopup = menu.GetSubMenu(0);
	CWnd* pWnd = AfxGetMainWnd();

	if (pPopup && pWnd) {
		DWORD result = pPopup->TrackPopupMenu(
		    TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD, ptScreen.x, ptScreen.y, pWnd);

		switch (result) {
			case 0:
				break;
			case ID_FILE_CLOSE:
				if (pView) {
					CExplorerXPDoc* pDoc = pView->GetDocument();
					pDoc->OnCloseDocument();
					return;
				}
				break;
			case ID_XX_CLOSEOTHERTABS:
				if (pView) {
					CExplorerXPDoc* pDoc = pView->GetDocument();
					pDoc->CanClose(FALSE);
					pWnd->SendMessage(WM_COMMAND, ID_WINDOWS_CLOSE_ALL);
					pDoc->CanClose(TRUE);
				}
				break;
			default:
				pWnd->SendMessage(WM_COMMAND, result);
				break;
		}
	}

	CWnd::OnRButtonDown(nFlags, point);
}

void CWindowTabCtrl::UpdateToolTip(CPoint pt) {
	if (!::IsWindow(m_ToolTip.GetSafeHwnd()))
		return;

	bool bOnClose = false;
	int idx = HitTestTab(pt, &bOnClose);
	if (idx == m_nToolTipTab && bOnClose == m_bToolTipClose)
		return;

	m_nToolTipTab = idx;
	m_bToolTipClose = bOnClose;

	if (idx >= 0) {
		CString tip = bOnClose ? _T("Close tab")
		                       : static_cast<LPCTSTR>(m_Tabs[idx].fullPath);
		m_ToolTip.UpdateTipText(tip, this);
	} else {
		m_ToolTip.UpdateTipText(_T(""), this);
	}
}

void CWindowTabCtrl::OnMouseMove(UINT nFlags, CPoint point) {
	if (!m_bTrackingMouse) {
		TRACKMOUSEEVENT tme = {};
		tme.cbSize = sizeof(tme);
		tme.dwFlags = TME_LEAVE;
		tme.hwndTrack = m_hWnd;
		if (::_TrackMouseEvent(&tme)) {
			m_bTrackingMouse = true;
		}
	}

	int newHoverScroll = 0;
	if (!m_rcScrollLeft.IsRectEmpty() && m_rcScrollLeft.PtInRect(point))
		newHoverScroll = -1;
	else if (!m_rcScrollRight.IsRectEmpty() && m_rcScrollRight.PtInRect(point))
		newHoverScroll = 1;

	bool newHoverClose = false;
	int newHoverTab = (newHoverScroll == 0) ? HitTestTab(point, &newHoverClose) : -1;

	if (newHoverTab != m_nHoverTab || newHoverClose != m_bHoverClose ||
	    newHoverScroll != m_nHoverScroll) {
		m_nHoverTab = newHoverTab;
		m_bHoverClose = newHoverClose;
		m_nHoverScroll = newHoverScroll;
		Invalidate(FALSE);
	}

	UpdateToolTip(point);
	CWnd::OnMouseMove(nFlags, point);
}

LRESULT CWindowTabCtrl::OnMouseLeave(WPARAM /*wParam*/, LPARAM /*lParam*/) {
	m_bTrackingMouse = false;
	if (m_nHoverTab != -1 || m_bHoverClose || m_nHoverScroll != 0) {
		m_nHoverTab = -1;
		m_bHoverClose = false;
		m_nHoverScroll = 0;
		Invalidate(FALSE);
	}
	m_nToolTipTab = -1;
	m_bToolTipClose = false;
	return 0;
}

BOOL CWindowTabCtrl::OnMouseWheel(UINT /*nFlags*/, short zDelta, CPoint /*pt*/) {
	if (m_rcScrollLeft.IsRectEmpty())
		return FALSE;

	int step = ::MulDiv(80, m_nDpi, 96);
	int maxScroll = (std::max)(0, m_nTotalTabsWidth - m_rcTabsArea.Width());
	if (zDelta > 0) {
		m_nScrollOffset = (std::max)(0, m_nScrollOffset - step);
	} else {
		m_nScrollOffset = (std::min)(maxScroll, m_nScrollOffset + step);
	}
	RecalcLayout();
	Invalidate(FALSE);
	return TRUE;
}

BOOL CWindowTabCtrl::PreTranslateMessage(MSG* pMsg) {
	if (::IsWindow(m_ToolTip.GetSafeHwnd())) {
		m_ToolTip.RelayEvent(pMsg);
	}
	return CWnd::PreTranslateMessage(pMsg);
}

DROPEFFECT CWindowTabCtrl::OnDragEnter(COleDataObject* pDataObject, DWORD dwKeyState,
                                       CPoint point) {
	m_DropFiles.clear();
	m_DropFolder.Empty();
	m_bDragDataAcceptable =
		ReadHDropData(pDataObject, m_DropFiles, m_DropFolder) ||
		HasVirtualFileData(pDataObject);

	int item = HitTestTab(point);
	if (item != m_nDropTab) {
		m_nDropTab = item;
		Invalidate(FALSE);
	}
	if (item < 0 || !m_bDragDataAcceptable)
		return DROPEFFECT_NONE;

	CExplorerXPView* pView = GetView(item);
	if (!pView)
		return DROPEFFECT_NONE;

	m_LastDropFolder = pView->GetViewer()->GetTitle();
	return pView->GetViewer()->CalcDropEffect(m_DropFiles, m_LastDropFolder,
	                                          m_DropFolder, dwKeyState);
}

DROPEFFECT CWindowTabCtrl::OnDragOver(COleDataObject* /*pDataObject*/, DWORD dwKeyState,
                                      CPoint point) {
	int item = HitTestTab(point);
	if (item != m_nDropTab) {
		m_nDropTab = item;
		Invalidate(FALSE);
	}
	if (item < 0 || !m_bDragDataAcceptable)
		return DROPEFFECT_NONE;

	CExplorerXPView* pView = GetView(item);
	if (!pView)
		return DROPEFFECT_NONE;

	m_LastDropFolder = pView->GetViewer()->GetTitle();
	return pView->GetViewer()->CalcDropEffect(m_DropFiles, m_LastDropFolder,
	                                          m_DropFolder, dwKeyState);
}

void CWindowTabCtrl::OnDragLeave() {
	m_DropFolder.Empty();
	m_DropFiles.clear();
	m_bDragDataAcceptable = false;
	if (m_nDropTab != -1) {
		m_nDropTab = -1;
		Invalidate(FALSE);
	}
}

BOOL CWindowTabCtrl::OnDrop(COleDataObject* pDataObject, DROPEFFECT dropEffect,
                            CPoint point) {
	int item = HitTestTab(point);
	if (m_nDropTab != -1) {
		m_nDropTab = -1;
		Invalidate(FALSE);
	}
	if (item < 0)
		return FALSE;

	CExplorerXPView* pView = GetView(item);
	if (!pView)
		return FALSE;

	m_LastDropFolder = pView->GetViewer()->GetTitle();
	pView->GetViewer()->OnDrop(pDataObject, dropEffect, m_LastDropFolder);
	return TRUE;
}
