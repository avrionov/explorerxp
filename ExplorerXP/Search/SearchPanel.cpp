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
#include "SearchPanel.h"
#include "SearchQuery.h"
#include "ExplorerXPView.h"
#include "InOut.h"
#include "ShellContextMenu.h"
#include "TextUtil.h"

#include <algorithm>
#include <chrono>
#include <shlwapi.h>
#include <thread>

#ifdef _DEBUG
#define new DEBUG_NEW
#endif

namespace {

int GetFastFileIcon(const MftFileInfo& info) {
  SHFILEINFO sfi = {0};
  DWORD attrs = (info.type == FileType::Folder) ? FILE_ATTRIBUTE_DIRECTORY
                                                : FILE_ATTRIBUTE_NORMAL;
  LPCTSTR pszName =
      (info.type == FileType::Folder) ? _T("folder") : info.name.c_str();
  if (::SHGetFileInfo(pszName, attrs, &sfi, sizeof(sfi),
                      SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX |
                          SHGFI_SMALLICON)) {
    return sfi.iIcon;
  }
  return 0;
}

CString FormatCountWithCommas(size_t value) {
  CString raw;
  raw.Format(_T("%llu"), static_cast<unsigned long long>(value));

  TCHAR formatted[64] = {0};
  NUMBERFMT nf = {0};
  TCHAR decSep[8] = _T(".");
  TCHAR thouSep[8] = _T(",");
  ::GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, decSep, 7);
  ::GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, thouSep, 7);
  nf.NumDigits = 0;
  nf.LeadingZero = 0;
  nf.Grouping = 3;
  nf.lpDecimalSep = decSep;
  nf.lpThousandSep = thouSep;
  nf.NegativeOrder = 1;

  if (::GetNumberFormat(LOCALE_USER_DEFAULT, 0, raw, &nf, formatted, 63) > 0) {
    return formatted;
  }
  return raw;
}

enum {
  ID_SEARCH_CTX_OPEN_FOLDER = MAX_ID + 101,
  ID_SEARCH_CTX_COPY_TO_ACTIVE = MAX_ID + 102,
  ID_SEARCH_CTX_MOVE_TO_ACTIVE = MAX_ID + 103,
  ID_SEARCH_CTX_RESCAN = MAX_ID + 104
};

} // namespace

/////////////////////////////////////////////////////////////////////////////
// CSearchDropTarget

CSearchDropTarget::CSearchDropTarget()
    : m_pPanel(nullptr), m_bRegistered(FALSE) {}

CSearchDropTarget::~CSearchDropTarget() {}

BOOL CSearchDropTarget::Register(CSearchPanel* pPanel, CWnd* pTargetWnd) {
  if (m_bRegistered || !pPanel || !pTargetWnd)
    return FALSE;

  m_pPanel = pPanel;
  m_bRegistered = COleDropTarget::Register(pTargetWnd);
  return m_bRegistered;
}

void CSearchDropTarget::Revoke() {
  if (m_bRegistered) {
    m_bRegistered = FALSE;
    COleDropTarget::Revoke();
  }
}

DROPEFFECT CSearchDropTarget::OnDragEnter(CWnd* /*pWnd*/,
                                          COleDataObject* pDataObject,
                                          DWORD dwKeyState, CPoint point) {
  if (!m_pPanel)
    return DROPEFFECT_NONE;
  return m_pPanel->OnListDragOver(pDataObject, dwKeyState, point);
}

void CSearchDropTarget::OnDragLeave(CWnd* /*pWnd*/) {
  if (m_pPanel)
    m_pPanel->OnListDragLeave();
}

DROPEFFECT CSearchDropTarget::OnDragOver(CWnd* /*pWnd*/,
                                         COleDataObject* pDataObject,
                                         DWORD dwKeyState, CPoint point) {
  if (!m_pPanel)
    return DROPEFFECT_NONE;
  return m_pPanel->OnListDragOver(pDataObject, dwKeyState, point);
}

BOOL CSearchDropTarget::OnDrop(CWnd* /*pWnd*/, COleDataObject* pDataObject,
                               DROPEFFECT dropEffect, CPoint point) {
  if (!m_pPanel)
    return FALSE;
  return m_pPanel->OnListDrop(pDataObject, dropEffect, point);
}

/////////////////////////////////////////////////////////////////////////////
// CSearchPanel

CSearchPanel::CSearchPanel()
    : m_nDropHiliteItem(-1),
      m_pCollector(std::make_shared<CFileCollector>()),
      m_pAlive(std::make_shared<std::atomic<bool>>(true)),
      m_pSearchGen(std::make_shared<std::atomic<uint64_t>>(0)),
      m_bHasPendingSearch(false),
      m_bStopSearchThread(false),
      m_bStopWatcher(false),
      m_ActiveCategory(SearchCategory::Everything),
      m_bScanning(false),
      m_bHasScanned(false),
      m_nSortCol(0),
      m_bSortAsc(true) {}

CSearchPanel::~CSearchPanel() {
  if (m_pSearchGen) {
    ++(*m_pSearchGen);
  }
  if (m_pAlive) {
    m_pAlive->store(false);
  }
  StopSearchWorker();
  StopUsnWatcher();
}

BEGIN_MESSAGE_MAP(CSearchPanel, CWnd)
  ON_WM_CREATE()
  ON_WM_DESTROY()
  ON_WM_SIZE()
  ON_WM_CTLCOLOR()
  ON_WM_TIMER()
  ON_EN_CHANGE(IDC_SEARCH_EDIT, OnEnChangeSearch)
  ON_BN_CLICKED(IDC_SEARCH_CLEAR, OnClearSearch)
  ON_CBN_SELCHANGE(IDC_SEARCH_CATEGORY, OnCategoryChanged)
  ON_MESSAGE(WM_SEARCH_SCAN_DONE, OnScanDone)
  ON_MESSAGE(WM_SEARCH_INDEX_UPDATED, OnIndexUpdated)
  ON_MESSAGE(WM_SEARCH_RESULTS_READY, OnSearchResultsReady)
  ON_NOTIFY(LVN_GETDISPINFO, IDC_SEARCH_LIST, OnGetDispInfo)
  ON_NOTIFY(LVN_COLUMNCLICK, IDC_SEARCH_LIST, OnColumnClick)
  ON_NOTIFY(NM_DBLCLK, IDC_SEARCH_LIST, OnDblClkList)
  ON_NOTIFY(LVN_BEGINDRAG, IDC_SEARCH_LIST, OnBeginDragList)
  ON_NOTIFY(NM_RCLICK, IDC_SEARCH_LIST, OnRClickList)
  ON_NOTIFY(NM_CUSTOMDRAW, IDC_SEARCH_LIST, OnCustomDrawList)
END_MESSAGE_MAP()

BOOL CSearchPanel::Create(CWnd* pParentWnd, UINT nID) {
  CString clsName = AfxRegisterWndClass(
      CS_DBLCLKS, ::LoadCursor(NULL, IDC_ARROW),
      reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1), NULL);
  return CWnd::Create(clsName, _T("Search"),
                      WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                      CRect(0, 0, 0, 0), pParentWnd, nID);
}

int CSearchPanel::OnCreate(LPCREATESTRUCT lpCreateStruct) {
  if (CWnd::OnCreate(lpCreateStruct) == -1)
    return -1;

  NONCLIENTMETRICS ncm = {0};
  ncm.cbSize = sizeof(ncm);
  if (::SystemParametersInfo(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
    m_Font.CreateFontIndirect(&ncm.lfMessageFont);
  } else {
    m_Font.CreateStockObject(DEFAULT_GUI_FONT);
  }

  m_SearchEdit.CreateEx(WS_EX_CLIENTEDGE, _T("EDIT"), _T(""),
                        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                        CRect(0, 0, 0, 0), this, IDC_SEARCH_EDIT);
  m_SearchEdit.SetFont(&m_Font);
  m_SearchEdit.SendMessage(EM_SETCUEBANNER, FALSE,
                           reinterpret_cast<LPARAM>(L"Search all drives..."));

  m_ClearBtn.Create(L"\u00D7",
                    WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON | BS_FLAT,
                    CRect(0, 0, 0, 0), this, IDC_SEARCH_CLEAR);
  m_ClearBtn.SetFont(&m_Font);
  m_ClearBtn.EnableWindow(FALSE);

  m_CategoryCombo.Create(WS_CHILD | WS_VISIBLE | WS_TABSTOP | CBS_DROPDOWNLIST |
                             WS_VSCROLL,
                         CRect(0, 0, 0, 200), this, IDC_SEARCH_CATEGORY);
  m_CategoryCombo.SetFont(&m_Font);
  m_CategoryCombo.AddString(_T("Everything"));
  m_CategoryCombo.AddString(_T("Video"));
  m_CategoryCombo.AddString(_T("Audio"));
  m_CategoryCombo.AddString(_T("Folders"));
  m_CategoryCombo.AddString(_T("Documents"));
  m_CategoryCombo.AddString(_T("Compressed"));
  m_CategoryCombo.AddString(_T("Executable"));
  m_CategoryCombo.AddString(_T("Pictures"));
  m_CategoryCombo.SetCurSel(0);

  m_List.CreateEx(0,
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | LVS_REPORT |
                      LVS_OWNERDATA | LVS_SHOWSELALWAYS,
                  CRect(0, 0, 0, 0), this, IDC_SEARCH_LIST);
  m_List.SetFont(&m_Font);
  m_List.SetExtendedStyle(LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER |
                          LVS_EX_HEADERDRAGDROP);
  m_List.SetImageList(GetSysImageList(), LVSIL_SMALL);

  {
    CClientDC dc(this);
    int dpi = dc.GetDeviceCaps(LOGPIXELSX);
    m_List.InsertColumn(0, _T("Name"), LVCFMT_LEFT, ::MulDiv(200, dpi, 96));
    m_List.InsertColumn(1, _T("Path"), LVCFMT_LEFT, ::MulDiv(240, dpi, 96));
    m_List.InsertColumn(2, _T("Size"), LVCFMT_RIGHT, ::MulDiv(85, dpi, 96));
    m_List.InsertColumn(3, _T("Modified"), LVCFMT_LEFT, ::MulDiv(135, dpi, 96));
  }

  m_Status.Create(_T("Ready"),
                  WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_ENDELLIPSIS |
                      SS_CENTERIMAGE,
                  CRect(0, 0, 0, 0), this, IDC_SEARCH_STATUS);
  m_Status.SetFont(&m_Font);

  if (m_ToolTip.Create(this)) {
    m_ToolTip.AddTool(&m_ClearBtn, _T("Clear search"));
    m_ToolTip.AddTool(&m_CategoryCombo, _T("Filter by file category"));
    m_ToolTip.AddTool(&m_Status, _T("Press F5 to rescan NTFS drives"));
    m_ToolTip.Activate(TRUE);
  }

  m_DropTarget.Register(this, &m_List);

  CRect rc;
  GetClientRect(rc);
  LayoutControls(rc.Width(), rc.Height());

  return 0;
}

void CSearchPanel::OnDestroy() {
  if (m_pSearchGen) {
    ++(*m_pSearchGen);
  }
  if (m_pAlive) {
    m_pAlive->store(false);
  }
  StopSearchWorker();
  StopUsnWatcher();
  KillTimer(TIMER_SEARCH_DEBOUNCE);
  KillTimer(TIMER_BG_REFRESH);
  m_DropTarget.Revoke();
  CWnd::OnDestroy();
}

void CSearchPanel::OnSize(UINT nType, int cx, int cy) {
  CWnd::OnSize(nType, cx, cy);
  LayoutControls(cx, cy);
}

HBRUSH CSearchPanel::OnCtlColor(CDC* pDC, CWnd* pWnd, UINT nCtlColor) {
  HBRUSH hbr = CWnd::OnCtlColor(pDC, pWnd, nCtlColor);
  if (pWnd && pWnd->GetSafeHwnd() == m_Status.GetSafeHwnd()) {
    pDC->SetTextColor(::GetSysColor(COLOR_GRAYTEXT));
    pDC->SetBkMode(TRANSPARENT);
    return ::GetSysColorBrush(COLOR_BTNFACE);
  }
  return hbr;
}

void CSearchPanel::LayoutControls(int cx, int cy) {
  if (!::IsWindow(m_SearchEdit.GetSafeHwnd()))
    return;

  CClientDC dc(this);
  CFont* pOldFont = dc.SelectObject(&m_Font);
  TEXTMETRIC tm = {0};
  dc.GetTextMetrics(&tm);
  CSize szCombo = dc.GetTextExtent(_T("Compressed"));
  CString statusText;
  if (::IsWindow(m_Status.GetSafeHwnd())) {
    m_Status.GetWindowText(statusText);
  }
  CSize szStatus = dc.GetTextExtent(
      statusText.IsEmpty() ? _T("0 matches") : static_cast<LPCTSTR>(statusText));
  if (pOldFont)
    dc.SelectObject(pOldFont);

  const int dpi = dc.GetDeviceCaps(LOGPIXELSX);
  const int margin = ::MulDiv(4, dpi, 96);
  const int rightMargin = ::MulDiv(8, dpi, 96);
  const int spacing = ::MulDiv(4, dpi, 96);
  const int padX = ::MulDiv(8, dpi, 96);
  const int padY = ::MulDiv(5, dpi, 96);

  const int textH = tm.tmHeight + tm.tmExternalLeading;
  const int rowH = textH + padY + ::GetSystemMetrics(SM_CYEDGE) * 2;
  const int clearW = (std::max)(rowH, static_cast<int>(tm.tmAveCharWidth * 3));
  const int comboW = static_cast<int>(szCombo.cx) + padX * 2 +
                     ::GetSystemMetrics(SM_CXVSCROLL);
  const int maxStatusW = (std::max)(0, cx * 2 / 5);
  const int statusW = (std::min)(
      maxStatusW, static_cast<int>((szStatus.cx + padX) * 1.4));

  // Single compact toolbar row:
  // [ Everything v ] [ query ...  x ] [ 2,406 matches ]
  int x = margin;
  m_CategoryCombo.MoveWindow(x, margin, comboW, rowH + textH * 10);
  {
    CRect rcCombo;
    m_CategoryCombo.GetWindowRect(&rcCombo);
    int curItemH = static_cast<int>(
        m_CategoryCombo.SendMessage(CB_GETITEMHEIGHT, static_cast<WPARAM>(-1), 0));
    int diff = rowH - rcCombo.Height();
    if (diff != 0 && curItemH + diff > 0) {
      m_CategoryCombo.SendMessage(CB_SETITEMHEIGHT, static_cast<WPARAM>(-1),
                                  static_cast<LPARAM>(curItemH + diff));
    }
  }
  x += comboW + spacing;

  int editW = (std::max)(
      40, cx - rightMargin - x - clearW - spacing - statusW - 1);
  m_SearchEdit.MoveWindow(x, margin, editW, rowH);
  x += editW + 1;

  m_ClearBtn.MoveWindow(x, margin, clearW, rowH);
  x += clearW + spacing;

  int actualStatusW = (std::max)(0, cx - rightMargin - x);
  m_Status.MoveWindow(x, margin, actualStatusW, rowH);

  // Results list directly below the single toolbar row
  int listTop = margin + rowH + margin;
  int listH = (std::max)(0, cy - listTop - margin);
  m_List.MoveWindow(margin, listTop, (std::max)(0, cx - margin * 2), listH);
}

void CSearchPanel::FocusSearchEdit() {
  EnsureScanned();
  if (::IsWindow(m_SearchEdit.GetSafeHwnd())) {
    m_SearchEdit.SetFocus();
    m_SearchEdit.SetSel(0, -1);
  }
}

void CSearchPanel::EnsureScanned() {
  if (!m_bHasScanned && !m_bScanning) {
    StartScan();
  }
}

void CSearchPanel::StartUsnWatcher() {
  StopUsnWatcher();
  if (!m_pCollector || m_pCollector->getIndexedDriveCount() == 0)
    return;

  m_bStopWatcher.store(false);
  HWND hWnd = GetSafeHwnd();
  auto alive = m_pAlive;
  CFileCollector* pCollector = m_pCollector.get();

  m_WatcherThread = std::thread([this, pCollector, hWnd, alive]() {
    while (!m_bStopWatcher.load() && alive->load()) {
      for (int step = 0; step < 10; ++step) {
        if (m_bStopWatcher.load() || !alive->load())
          return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }

      if (m_bStopWatcher.load() || !alive->load())
        return;

      std::wstring activeQuery;
      SearchCategory activeCategory = SearchCategory::Everything;
      {
        std::lock_guard<std::mutex> lock(m_QueryMutex);
        activeQuery = m_ActiveQuery;
        activeCategory = m_ActiveCategory;
      }

      bool affectsQuery = false;
      size_t changes =
          pCollector->poll_usn_changes(activeQuery, activeCategory, affectsQuery);
      if (changes > 0 && affectsQuery && alive->load() && ::IsWindow(hWnd)) {
        ::PostMessage(hWnd, WM_SEARCH_INDEX_UPDATED,
                      static_cast<WPARAM>(changes), 0);
      }
    }
  });
}

void CSearchPanel::StopUsnWatcher() {
  m_bStopWatcher.store(true);
  if (m_WatcherThread.joinable()) {
    m_WatcherThread.join();
  }
}

void CSearchPanel::StartScan() {
  if (m_bScanning)
    return;

  StopUsnWatcher();
  if (m_pSearchGen) {
    ++(*m_pSearchGen);
  }
  m_bScanning = true;
  m_Matches.clear();
  if (::IsWindow(m_List.GetSafeHwnd())) {
    m_List.SetItemCountEx(0, LVSICF_NOSCROLL);
  }
  UpdateStatus(_T("Indexing..."));

  HWND hWnd = GetSafeHwnd();
  auto alive = m_pAlive;

  std::thread([hWnd, alive]() {
    auto t0 = std::chrono::steady_clock::now();
    auto pCollector = std::make_unique<CFileCollector>();
    pCollector->scan_all();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::steady_clock::now() - t0)
                         .count();
    CString span;
    span.Format(_T("%.2f"), elapsedMs / 1000.0);

    if (!alive->load())
      return;

    auto* pResult = new std::pair<std::unique_ptr<CFileCollector>, CString>(
        std::move(pCollector), span);
    if (!::PostMessage(hWnd, WM_SEARCH_SCAN_DONE, 0,
                       reinterpret_cast<LPARAM>(pResult))) {
      delete pResult;
    }
  }).detach();
}

LRESULT CSearchPanel::OnScanDone(WPARAM /*wParam*/, LPARAM lParam) {
  std::unique_ptr<std::pair<std::unique_ptr<CFileCollector>, CString>> pResult(
      reinterpret_cast<std::pair<std::unique_ptr<CFileCollector>, CString>*>(
          lParam));

  m_bScanning = false;
  m_bHasScanned = true;

  if (pResult && pResult->first) {
    m_pCollector = std::shared_ptr<CFileCollector>(std::move(pResult->first));
    m_ScanSpan = pResult->second;
  }

  if (!m_pCollector || (m_pCollector->getCount() == 0 &&
                        m_pCollector->getFailedDriveCount() > 0)) {
    UpdateStatus(_T("Admin required"));
    return 0;
  }

  StartUsnWatcher();

  CString query;
  if (::IsWindow(m_SearchEdit.GetSafeHwnd())) {
    m_SearchEdit.GetWindowText(query);
  }

  if (!query.IsEmpty() || GetSelectedCategory() != SearchCategory::Everything) {
    RunSearch();
  } else {
    CString msg;
    msg.Format(
        _T("%s indexed"),
        static_cast<LPCTSTR>(FormatCountWithCommas(m_pCollector->getCount())));
    UpdateStatus(msg);
  }

  return 0;
}

LRESULT CSearchPanel::OnIndexUpdated(WPARAM /*wParam*/, LPARAM /*lParam*/) {
  if (m_bScanning || !m_pCollector)
    return 0;

  SetTimer(TIMER_BG_REFRESH, 150, NULL);
  return 0;
}

void CSearchPanel::OnEnChangeSearch() {
  if (m_pSearchGen) {
    ++(*m_pSearchGen);
  }
  int len = 0;
  if (::IsWindow(m_ClearBtn.GetSafeHwnd()) &&
      ::IsWindow(m_SearchEdit.GetSafeHwnd())) {
    len = m_SearchEdit.GetWindowTextLength();
    m_ClearBtn.EnableWindow(len > 0);
  }
  UINT debounceMs = (len > 0 && len <= 2) ? 200 : 120;
  SetTimer(TIMER_SEARCH_DEBOUNCE, debounceMs, NULL);
}

void CSearchPanel::OnTimer(UINT_PTR nIDEvent) {
  if (nIDEvent == TIMER_SEARCH_DEBOUNCE) {
    KillTimer(TIMER_SEARCH_DEBOUNCE);
    RunSearch(true);
    return;
  }
  if (nIDEvent == TIMER_BG_REFRESH) {
    KillTimer(TIMER_BG_REFRESH);
    RunSearch(false);
    return;
  }
  CWnd::OnTimer(nIDEvent);
}

void CSearchPanel::OnClearSearch() {
  if (::IsWindow(m_SearchEdit.GetSafeHwnd())) {
    m_SearchEdit.SetWindowText(_T(""));
    m_SearchEdit.SetFocus();
  }
  KillTimer(TIMER_SEARCH_DEBOUNCE);
  RunSearch();
}

void CSearchPanel::OnCategoryChanged() {
  KillTimer(TIMER_SEARCH_DEBOUNCE);
  RunSearch();
}

SearchCategory CSearchPanel::GetSelectedCategory() const {
  if (!::IsWindow(m_CategoryCombo.GetSafeHwnd()))
    return SearchCategory::Everything;

  int sel = m_CategoryCombo.GetCurSel();
  if (sel < 0 || sel > static_cast<int>(SearchCategory::Pictures))
    return SearchCategory::Everything;

  return static_cast<SearchCategory>(sel);
}

struct AsyncSearchResult {
  uint64_t gen = 0;
  TMftFileInfofoVector matches;
};

void CSearchPanel::StartSearchWorker() {
  if (m_SearchThread.joinable())
    return;

  m_bStopSearchThread = false;
  HWND hWnd = GetSafeHwnd();
  auto alive = m_pAlive;
  auto pSearchGen = m_pSearchGen;

  m_SearchThread = std::thread([this, hWnd, alive, pSearchGen]() {
    for (;;) {
      PendingSearchRequest req;
      {
        std::unique_lock<std::mutex> lock(m_SearchMutex);
        m_SearchCv.wait(lock, [this]() {
          return m_bStopSearchThread || m_bHasPendingSearch;
        });
        if (m_bStopSearchThread)
          return;
        req = std::move(m_PendingSearch);
        m_bHasPendingSearch = false;
      }

      if (!req.collector || !alive->load() ||
          pSearchGen->load(std::memory_order_relaxed) != req.gen) {
        continue;
      }

      auto pRes = std::make_unique<AsyncSearchResult>();
      pRes->gen = req.gen;

      if (!req.collector->match_string(req.query.c_str(), pRes->matches,
                                       req.category, pSearchGen.get(),
                                       req.gen)) {
        continue;
      }

      if (req.sortCol != 0 || !req.sortAsc) {
        if (!req.collector->sort_matches(pRes->matches, req.sortCol,
                                         req.sortAsc, pSearchGen.get(),
                                         req.gen)) {
          continue;
        }
      }

      if (!alive->load() ||
          pSearchGen->load(std::memory_order_relaxed) != req.gen ||
          !::IsWindow(hWnd)) {
        continue;
      }

      AsyncSearchResult* raw = pRes.release();
      if (!::PostMessage(hWnd, WM_SEARCH_RESULTS_READY, 0,
                         reinterpret_cast<LPARAM>(raw))) {
        delete raw;
      }
    }
  });
}

void CSearchPanel::StopSearchWorker() {
  if (m_pSearchGen) {
    ++(*m_pSearchGen);
  }
  {
    std::lock_guard<std::mutex> lock(m_SearchMutex);
    m_bStopSearchThread = true;
    m_bHasPendingSearch = false;
    m_PendingSearch.collector.reset();
  }
  m_SearchCv.notify_all();
  if (m_SearchThread.joinable()) {
    m_SearchThread.join();
  }
}

void CSearchPanel::RunSearch(bool /*bShowWaitCursor*/) {
  if (!m_bHasScanned) {
    if (!m_bScanning) {
      StartScan();
    }
    return;
  }

  if (m_bScanning)
    return;

  CString query;
  if (::IsWindow(m_SearchEdit.GetSafeHwnd())) {
    m_SearchEdit.GetWindowText(query);
  }
  query.Trim();

  SearchCategory category = GetSelectedCategory();
  SearchQuery(static_cast<LPCWSTR>(query)).extractHighlightTerms(m_HighlightTerms);
  {
    std::lock_guard<std::mutex> lock(m_QueryMutex);
    m_ActiveQuery = static_cast<LPCWSTR>(query);
    m_ActiveCategory = category;
  }

  const uint64_t gen = ++(*m_pSearchGen);

  if (query.IsEmpty() && category == SearchCategory::Everything) {
    m_Matches.clear();
    m_List.SetItemCountEx(0, LVSICF_NOSCROLL);
    if (m_pCollector->getCount() == 0 && m_pCollector->getFailedDriveCount() > 0) {
      UpdateStatus(_T("Admin required"));
    } else if (m_bHasScanned) {
      CString msg;
      msg.Format(_T("%s indexed"),
                 static_cast<LPCTSTR>(FormatCountWithCommas(m_pCollector->getCount())));
      UpdateStatus(msg);
    }
    return;
  }

  StartSearchWorker();
  {
    std::lock_guard<std::mutex> lock(m_SearchMutex);
    m_PendingSearch.collector = m_pCollector;
    m_PendingSearch.query.assign(static_cast<LPCWSTR>(query));
    m_PendingSearch.category = category;
    m_PendingSearch.sortCol = m_nSortCol;
    m_PendingSearch.sortAsc = m_bSortAsc;
    m_PendingSearch.gen = gen;
    m_bHasPendingSearch = true;
  }
  m_SearchCv.notify_one();
}

LRESULT CSearchPanel::OnSearchResultsReady(WPARAM /*wParam*/, LPARAM lParam) {
  std::unique_ptr<AsyncSearchResult> pRes(
      reinterpret_cast<AsyncSearchResult*>(lParam));
  if (!pRes)
    return 0;

  if (pRes->gen != m_pSearchGen->load(std::memory_order_relaxed))
    return 0;

  m_Matches.swap(pRes->matches);
  m_List.SetItemCountEx(static_cast<int>(m_Matches.size()), LVSICF_NOSCROLL);
  m_List.Invalidate();

  CString msg;
  msg.Format(m_Matches.size() == 1 ? _T("%s match") : _T("%s matches"),
             static_cast<LPCTSTR>(FormatCountWithCommas(m_Matches.size())));
  UpdateStatus(msg);
  return 0;
}

void CSearchPanel::SortMatches() {
  if (m_pCollector) {
    m_pCollector->sort_matches(m_Matches, m_nSortCol, m_bSortAsc);
  }
}

void CSearchPanel::UpdateStatus(const CString& text) {
  if (::IsWindow(m_Status.GetSafeHwnd())) {
    CString current;
    m_Status.GetWindowText(current);
    if (current != text) {
      m_Status.SetWindowText(text);
      CRect rc;
      GetClientRect(rc);
      LayoutControls(rc.Width(), rc.Height());
      m_Status.Invalidate();
    }
  }
}

void CSearchPanel::OnGetDispInfo(NMHDR* pNMHDR, LRESULT* pResult) {
  NMLVDISPINFO* pDispInfo = reinterpret_cast<NMLVDISPINFO*>(pNMHDR);
  LV_ITEM* pItem = &pDispInfo->item;
  int idx = pItem->iItem;

  if (idx < 0 || static_cast<size_t>(idx) >= m_Matches.size()) {
    *pResult = 0;
    return;
  }

  const MftFileInfo& info = m_Matches[idx];

  if (pItem->mask & LVIF_TEXT) {
    CString text;
    switch (pItem->iSubItem) {
      case 0:
        text = info.name.c_str();
        break;
      case 1:
        text = m_pCollector->getPath(info).c_str();
        break;
      case 2:
        if (info.type != FileType::Folder) {
          TCHAR buf[64] = {0};
          ::StrFormatByteSize64(info.fileSize, buf, 63);
          text = buf;
        }
        break;
      case 3:
        if (info.lastWriteTime.dwLowDateTime != 0 ||
            info.lastWriteTime.dwHighDateTime != 0) {
          FILETIME localFt = {0};
          SYSTEMTIME st = {0};
          ::FileTimeToLocalFileTime(&info.lastWriteTime, &localFt);
          ::FileTimeToSystemTime(&localFt, &st);
          TCHAR szDate[64] = {0};
          TCHAR szTime[64] = {0};
          ::GetDateFormat(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, NULL,
                          szDate, 63);
          ::GetTimeFormat(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, NULL,
                          szTime, 63);
          text.Format(_T("%s %s"), szDate, szTime);
        }
        break;
    }
    ::lstrcpyn(pItem->pszText, text, pItem->cchTextMax);
  }

  if ((pItem->mask & LVIF_IMAGE) && pItem->iSubItem == 0) {
    pItem->iImage = GetFastFileIcon(info);
  }

  *pResult = 0;
}

void CSearchPanel::OnColumnClick(NMHDR* pNMHDR, LRESULT* pResult) {
  LPNMLISTVIEW pNMLV = reinterpret_cast<LPNMLISTVIEW>(pNMHDR);
  if (pNMLV->iSubItem == m_nSortCol) {
    m_bSortAsc = !m_bSortAsc;
  } else {
    m_nSortCol = pNMLV->iSubItem;
    m_bSortAsc = true;
  }

  if (m_Matches.size() > 25000) {
    RunSearch(false);
  } else {
    SortMatches();
    m_List.Invalidate();
  }
  *pResult = 0;
}

CString CSearchPanel::GetItemFullPath(int index) const {
  if (index < 0 || static_cast<size_t>(index) >= m_Matches.size())
    return EMPTYSTR;
  return CString(m_pCollector->getFullPath(m_Matches[index]).c_str());
}

CString CSearchPanel::GetItemFolderPath(int index) const {
  if (index < 0 || static_cast<size_t>(index) >= m_Matches.size())
    return EMPTYSTR;
  const MftFileInfo& info = m_Matches[index];
  if (info.type == FileType::Folder) {
    return CString(m_pCollector->getFullPath(info).c_str());
  }
  return CString(m_pCollector->getPath(info).c_str());
}

void CSearchPanel::GetSelectedRows(CSelRowArray& ar) const {
  ar.clear();
  POSITION pos = m_List.GetFirstSelectedItemPosition();
  while (pos) {
    int idx = m_List.GetNextSelectedItem(pos);
    if (idx >= 0 && static_cast<size_t>(idx) < m_Matches.size()) {
      CString fullPath = GetItemFullPath(idx);
      ar.push_back(CSelectRow(fullPath, m_Matches[idx].name.c_str(), idx));
    }
  }
}

void CSearchPanel::OnDblClkList(NMHDR* pNMHDR, LRESULT* pResult) {
  LPNMITEMACTIVATE pAct = reinterpret_cast<LPNMITEMACTIVATE>(pNMHDR);
  if (pAct->iItem >= 0) {
    bool bForceFolder = (pAct->iSubItem == 1);
    bool bNewTab = IsCTRLpressed();
    OpenItem(pAct->iItem, bForceFolder, bNewTab);
  }
  *pResult = 0;
}

void CSearchPanel::OpenItem(int index, bool bForceFolder, bool bNewTab) {
  if (index < 0 || static_cast<size_t>(index) >= m_Matches.size())
    return;

  const MftFileInfo& info = m_Matches[index];
  if (bForceFolder || info.type == FileType::Folder) {
    CString folder = GetItemFolderPath(index);
    SureBackSlash(folder);
    if (bNewTab) {
      OpenFolder(folder);
    } else {
      SetRoot(folder);
      if (!bForceFolder) {
        return;
      }
      if (CExplorerXPView* pView = GetCurrentView()) {
        pView->SendMessage(WM_EXP_SYNC,
                           reinterpret_cast<WPARAM>(static_cast<LPCTSTR>(folder)),
                           reinterpret_cast<LPARAM>(info.name.c_str()));
      }
    }
  } else {
    CString fullPath = GetItemFullPath(index);
    CString parentDir(m_pCollector->getPath(info).c_str());
    ::ShellExecute(GetSafeHwnd(), _T("open"), fullPath, NULL, parentDir,
                   SW_SHOWNORMAL);
  }
}

void CSearchPanel::OnBeginDragList(NMHDR* /*pNMHDR*/, LRESULT* pResult) {
  BeginDragSelection();
  *pResult = 0;
}

void CSearchPanel::BeginDragSelection() {
  CSelRowArray ar;
  GetSelectedRows(ar);
  if (ar.empty())
    return;

  DoDragDrop(ar);
}

CString CSearchPanel::GetDropTargetFolder(CPoint listPt, int& outHitItem) const {
  LVHITTESTINFO hti = {0};
  hti.pt = listPt;
  outHitItem = m_List.HitTest(&hti);
  if (outHitItem < 0 || static_cast<size_t>(outHitItem) >= m_Matches.size()) {
    outHitItem = -1;
    return EMPTYSTR;
  }
  CString folder = GetItemFolderPath(outHitItem);
  if (!folder.IsEmpty()) {
    SureBackSlash(folder);
  }
  return folder;
}

void CSearchPanel::SetDropHilite(int nItem) {
  if (m_nDropHiliteItem == nItem)
    return;

  if (m_nDropHiliteItem >= 0) {
    m_List.SetItemState(m_nDropHiliteItem, 0, LVIS_DROPHILITED);
  }
  m_nDropHiliteItem = nItem;
  if (m_nDropHiliteItem >= 0) {
    m_List.SetItemState(m_nDropHiliteItem, LVIS_DROPHILITED, LVIS_DROPHILITED);
  }
}

DROPEFFECT CSearchPanel::OnListDragOver(COleDataObject* pDataObject,
                                        DWORD dwKeyState, CPoint point) {
  if (!pDataObject) {
    SetDropHilite(-1);
    return DROPEFFECT_NONE;
  }

  bool hasHDrop = pDataObject->IsDataAvailable(CF_HDROP) != FALSE;
  bool hasVirtual = !hasHDrop && HasVirtualFileData(pDataObject);
  if (!hasHDrop && !hasVirtual) {
    SetDropHilite(-1);
    return DROPEFFECT_NONE;
  }

  int hitItem = -1;
  CString destFolder = GetDropTargetFolder(point, hitItem);
  if (destFolder.IsEmpty()) {
    SetDropHilite(-1);
    return DROPEFFECT_NONE;
  }

  CSelRowArray ar;
  CString sourceFolder;
  if (hasHDrop) {
    if (!ReadHDropData(pDataObject, ar, sourceFolder) || ar.empty()) {
      SetDropHilite(-1);
      return DROPEFFECT_NONE;
    }
  }

  SetDropHilite(hitItem);
  return CalcDropEffect(ar, destFolder, sourceFolder, dwKeyState);
}

void CSearchPanel::OnListDragLeave() {
  SetDropHilite(-1);
}

BOOL CSearchPanel::OnListDrop(COleDataObject* pDataObject,
                              DROPEFFECT dropEffect, CPoint point) {
  SetDropHilite(-1);

  if (!pDataObject)
    return FALSE;

  int hitItem = -1;
  CString destFolder = GetDropTargetFolder(point, hitItem);
  if (destFolder.IsEmpty())
    return FALSE;

  CSelRowArray ar;
  CString sourceFolder;
  if (!ReadHDropData(pDataObject, ar, sourceFolder) || ar.empty()) {
    if (HasVirtualFileData(pDataObject)) {
      return DropVirtualFiles(pDataObject, destFolder) ? TRUE : FALSE;
    }
    return FALSE;
  }

  if (dropEffect == DROPEFFECT_LINK) {
    return CreateShortcuts(ar, destFolder) ? TRUE : FALSE;
  }

  UINT wFunc = (dropEffect == DROPEFFECT_MOVE) ? FO_MOVE : FO_COPY;
  return FileOperation(this, ar, wFunc, FOF_ALLOWUNDO, destFolder) ? TRUE
                                                                   : FALSE;
}

void CSearchPanel::CopySelection(DWORD dropEffect) {
  CSelRowArray ar;
  GetSelectedRows(ar);
  if (!ar.empty()) {
    CopyToClipboard(ar, dropEffect);
  }
}

void CSearchPanel::PasteIntoSelection() {
  POSITION pos = m_List.GetFirstSelectedItemPosition();
  if (!pos)
    return;

  int idx = m_List.GetNextSelectedItem(pos);
  CString destFolder = GetItemFolderPath(idx);
  if (destFolder.IsEmpty())
    return;
  SureBackSlash(destFolder);

  COleDataObject dataObj;
  if (!dataObj.AttachClipboard() || !dataObj.IsDataAvailable(CF_HDROP))
    return;

  CSelRowArray ar;
  CString sourceFolder;
  if (!ReadHDropData(&dataObj, ar, sourceFolder) || ar.empty())
    return;

  DROPEFFECT dropEffect = DROPEFFECT_COPY;
  ReadDropEffect(&dataObj, dropEffect);

  UINT wFunc = (dropEffect & DROPEFFECT_MOVE) ? FO_MOVE : FO_COPY;
  FileOperation(this, ar, wFunc, FOF_ALLOWUNDO, destFolder);
}

void CSearchPanel::DeleteSelection() {
  CSelRowArray ar;
  GetSelectedRows(ar);
  if (ar.empty())
    return;

  FILEOP_FLAGS flags = IsSHIFTpressed() ? 0 : FOF_ALLOWUNDO;
  FileOperation(this, ar, FO_DELETE, flags, NULL);
}

void CSearchPanel::TransferToActiveFolder(UINT wFunc) {
  CExplorerXPView* pView = GetCurrentView();
  if (!pView)
    return;

  CString destFolder = pView->GetRoot();
  if (destFolder.IsEmpty() || !IsDirectory(destFolder))
    return;
  SureBackSlash(destFolder);

  CSelRowArray ar;
  GetSelectedRows(ar);
  if (ar.empty())
    return;

  FileOperation(this, ar, wFunc, FOF_ALLOWUNDO, destFolder);
}

void CSearchPanel::OnRClickList(NMHDR* pNMHDR, LRESULT* pResult) {
  LPNMITEMACTIVATE pAct = reinterpret_cast<LPNMITEMACTIVATE>(pNMHDR);
  CPoint pt;
  ::GetCursorPos(&pt);
  if (pAct->iItem >= 0) {
    if (!(m_List.GetItemState(pAct->iItem, LVIS_SELECTED) & LVIS_SELECTED)) {
      m_List.SetItemState(-1, 0, LVIS_SELECTED);
      m_List.SetItemState(pAct->iItem, LVIS_SELECTED | LVIS_FOCUSED,
                          LVIS_SELECTED | LVIS_FOCUSED);
    }
    ShowItemContextMenu(pt);
  } else {
    CMenu menu;
    if (menu.CreatePopupMenu()) {
      menu.AppendMenu(MF_STRING, ID_SEARCH_CTX_RESCAN,
                      _T("Rescan NTFS Drives\tF5"));
      UINT cmd = menu.TrackPopupMenu(TPM_LEFTALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                     pt.x, pt.y, this);
      if (cmd == ID_SEARCH_CTX_RESCAN) {
        StartScan();
      }
    }
  }
  *pResult = 0;
}

void CSearchPanel::OnCustomDrawList(NMHDR* pNMHDR, LRESULT* pResult) {
  LPNMLVCUSTOMDRAW pCD = reinterpret_cast<LPNMLVCUSTOMDRAW>(pNMHDR);
  *pResult = CDRF_DODEFAULT;

  if (m_HighlightTerms.empty())
    return;

  if (pCD->nmcd.dwDrawStage == CDDS_PREPAINT) {
    *pResult = CDRF_NOTIFYITEMDRAW;
    return;
  }

  if (pCD->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
    *pResult = CDRF_NOTIFYSUBITEMDRAW;
    return;
  }

  if (pCD->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM) &&
      pCD->iSubItem == 0) {
    int idx = static_cast<int>(pCD->nmcd.dwItemSpec);
    if (idx < 0 || static_cast<size_t>(idx) >= m_Matches.size())
      return;

    CDC* pDC = CDC::FromHandle(pCD->nmcd.hdc);
    if (!pDC)
      return;

    const MftFileInfo& info = m_Matches[idx];
    UINT state = m_List.GetItemState(idx, LVIS_SELECTED | LVIS_DROPHILITED);
    bool bSelected = (state & (LVIS_SELECTED | LVIS_DROPHILITED)) != 0;
    bool bListFocused = (::GetFocus() == m_List.GetSafeHwnd());

    CRect rcSub, rcIcon, rcLabel;
    m_List.GetSubItemRect(idx, 0, LVIR_BOUNDS, rcSub);
    m_List.GetSubItemRect(idx, 0, LVIR_ICON, rcIcon);
    m_List.GetSubItemRect(idx, 0, LVIR_LABEL, rcLabel);

    // For subitem 0, LVIR_BOUNDS spans the entire row; clamp strictly to column 0
    CRect rcCol0(rcSub.left, rcSub.top, rcLabel.right, rcSub.bottom);
    rcLabel.left += 2;
    rcLabel.right = (std::max)(rcLabel.left, rcCol0.right - 2);

    COLORREF bgClr = ::GetSysColor(COLOR_WINDOW);
    COLORREF txtClr = ::GetSysColor(COLOR_WINDOWTEXT);
    if (bSelected) {
      if (bListFocused) {
        bgClr = ::GetSysColor(COLOR_HIGHLIGHT);
        txtClr = ::GetSysColor(COLOR_HIGHLIGHTTEXT);
      } else {
        bgClr = ::GetSysColor(COLOR_BTNFACE);
        txtClr = ::GetSysColor(COLOR_WINDOWTEXT);
      }
    }

    int savedDC = pDC->SaveDC();
    pDC->IntersectClipRect(rcCol0);
    pDC->FillSolidRect(rcCol0, bgClr);

    if (CImageList* pIL = GetSysImageList()) {
      int iconIdx = GetFastFileIcon(info);
      int iconY = rcIcon.top + (rcIcon.Height() - 16) / 2;
      pIL->Draw(pDC, iconIdx, CPoint(rcIcon.left, iconY), ILD_TRANSPARENT);
    }

    pDC->SelectObject(&m_Font);
    pDC->SetTextColor(txtClr);
    DrawHighlightedText(pDC, rcLabel, info.name.c_str(), m_HighlightTerms,
                        DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS,
                        bSelected && bListFocused);
    pDC->RestoreDC(savedDC);

    *pResult = CDRF_SKIPDEFAULT;
  }
}

void CSearchPanel::ShowItemContextMenu(CPoint screenPt) {
  CSelRowArray ar;
  GetSelectedRows(ar);
  if (ar.empty())
    return;

  CShellContextMenu scm;
  scm.SetObjects(ar);

  CMenu* pMenu = scm.GetMenu();
  if (pMenu) {
    int insertPos = 0;
    if (ar.size() == 1) {
      pMenu->InsertMenu(insertPos++, MF_BYPOSITION | MF_STRING,
                        ID_SEARCH_CTX_OPEN_FOLDER,
                        _T("Open Containing Folder"));
    }

    CExplorerXPView* pView = GetCurrentView();
    if (pView && IsDirectory(pView->GetRoot())) {
      pMenu->InsertMenu(insertPos++, MF_BYPOSITION | MF_STRING,
                        ID_SEARCH_CTX_COPY_TO_ACTIVE,
                        _T("Copy to Active Folder"));
      pMenu->InsertMenu(insertPos++, MF_BYPOSITION | MF_STRING,
                        ID_SEARCH_CTX_MOVE_TO_ACTIVE,
                        _T("Move to Active Folder"));
    }

    pMenu->InsertMenu(insertPos++, MF_BYPOSITION | MF_STRING,
                      ID_SEARCH_CTX_RESCAN,
                      _T("Rescan NTFS Drives\tF5"));

    if (insertPos > 0) {
      pMenu->InsertMenu(insertPos, MF_BYPOSITION | MF_SEPARATOR);
    }
  }

  UINT idCmd = scm.ShowContextMenu(this, screenPt);
  if (idCmd == ID_SEARCH_CTX_OPEN_FOLDER && ar.size() == 1) {
    OpenItem(ar[0].m_nRow, true, false);
  } else if (idCmd == ID_SEARCH_CTX_COPY_TO_ACTIVE) {
    TransferToActiveFolder(FO_COPY);
  } else if (idCmd == ID_SEARCH_CTX_MOVE_TO_ACTIVE) {
    TransferToActiveFolder(FO_MOVE);
  } else if (idCmd == ID_SEARCH_CTX_RESCAN) {
    StartScan();
  }
}

BOOL CSearchPanel::PreTranslateMessage(MSG* pMsg) {
  if (::IsWindow(m_ToolTip.GetSafeHwnd())) {
    m_ToolTip.RelayEvent(pMsg);
  }

  if (pMsg->message == WM_KEYDOWN) {
    if (pMsg->wParam == VK_F5) {
      StartScan();
      return TRUE;
    }

    HWND hFocus = ::GetFocus();
    if (hFocus == m_SearchEdit.GetSafeHwnd()) {
      if (pMsg->wParam == VK_ESCAPE) {
        CString text;
        m_SearchEdit.GetWindowText(text);
        if (!text.IsEmpty()) {
          OnClearSearch();
        } else if (CExplorerXPView* pView = GetCurrentView()) {
          pView->SetFocus();
        }
        return TRUE;
      }
      if (pMsg->wParam == VK_RETURN) {
        KillTimer(TIMER_SEARCH_DEBOUNCE);
        RunSearch();
        if (!m_Matches.empty()) {
          m_List.SetFocus();
          m_List.SetItemState(0, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
        }
        return TRUE;
      }
      if (pMsg->wParam == VK_DOWN && !m_Matches.empty()) {
        m_List.SetFocus();
        m_List.SetItemState(0, LVIS_SELECTED | LVIS_FOCUSED,
                            LVIS_SELECTED | LVIS_FOCUSED);
        return TRUE;
      }
      // Dispatch keys directly to edit box so MainFrame accelerators don't hijack them
      ::TranslateMessage(pMsg);
      ::DispatchMessage(pMsg);
      return TRUE;
    }

    if (hFocus == m_List.GetSafeHwnd()) {
      if (IsCTRLpressed()) {
        if (pMsg->wParam == 'C') {
          CopySelection(DROPEFFECT_COPY);
          return TRUE;
        }
        if (pMsg->wParam == 'X') {
          CopySelection(DROPEFFECT_MOVE);
          return TRUE;
        }
        if (pMsg->wParam == 'V') {
          PasteIntoSelection();
          return TRUE;
        }
        if (pMsg->wParam == 'A') {
          m_List.SetItemState(-1, LVIS_SELECTED, LVIS_SELECTED);
          return TRUE;
        }
        if (pMsg->wParam == 'F') {
          FocusSearchEdit();
          return TRUE;
        }
      }
      if (pMsg->wParam == VK_DELETE) {
        DeleteSelection();
        return TRUE;
      }
      if (pMsg->wParam == VK_RETURN) {
        int focusItem = m_List.GetNextItem(-1, LVNI_FOCUSED);
        if (focusItem >= 0) {
          OpenItem(focusItem, false, IsCTRLpressed());
        }
        return TRUE;
      }
      if (pMsg->wParam == VK_ESCAPE) {
        FocusSearchEdit();
        return TRUE;
      }
    }
  }

  return CWnd::PreTranslateMessage(pMsg);
}
