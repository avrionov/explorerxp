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

#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

#include "FileCollector.h"
#include "globals.h"

#define WM_SEARCH_SCAN_DONE (WM_APP + 107)
#define WM_SEARCH_INDEX_UPDATED (WM_APP + 108)
#define WM_SEARCH_RESULTS_READY (WM_APP + 109)

class CSearchPanel;

class CSearchDropTarget : public COleDropTarget {
 public:
  CSearchDropTarget();
  virtual ~CSearchDropTarget();

  BOOL Register(CSearchPanel* pPanel, CWnd* pTargetWnd);
  virtual void Revoke();

  virtual DROPEFFECT OnDragEnter(CWnd* pWnd, COleDataObject* pDataObject,
                                 DWORD dwKeyState, CPoint point);
  virtual void OnDragLeave(CWnd* pWnd);
  virtual DROPEFFECT OnDragOver(CWnd* pWnd, COleDataObject* pDataObject,
                                DWORD dwKeyState, CPoint point);
  virtual BOOL OnDrop(CWnd* pWnd, COleDataObject* pDataObject,
                      DROPEFFECT dropEffect, CPoint point);

 protected:
  CSearchPanel* m_pPanel;
  BOOL m_bRegistered;
};

class CSearchPanel : public CWnd {
 public:
  CSearchPanel();
  virtual ~CSearchPanel();

  BOOL Create(CWnd* pParentWnd, UINT nID);
  void FocusSearchEdit();
  void EnsureScanned();
  void StartScan();

  // Drop target callbacks from CSearchDropTarget
  DROPEFFECT OnListDragOver(COleDataObject* pDataObject, DWORD dwKeyState,
                            CPoint point);
  void OnListDragLeave();
  BOOL OnListDrop(COleDataObject* pDataObject, DROPEFFECT dropEffect,
                  CPoint point);

 protected:
  enum {
    IDC_SEARCH_EDIT = 4101,
    IDC_SEARCH_CLEAR = 4102,
    IDC_SEARCH_LIST = 4104,
    IDC_SEARCH_STATUS = 4105,
    IDC_SEARCH_CATEGORY = 4106,
    TIMER_SEARCH_DEBOUNCE = 1,
    TIMER_BG_REFRESH = 2
  };

  CFont m_Font;
  CEdit m_SearchEdit;
  CButton m_ClearBtn;
  CComboBox m_CategoryCombo;
  CListCtrl m_List;
  CStatic m_Status;
  CToolTipCtrl m_ToolTip;

  CSearchDropTarget m_DropTarget;
  int m_nDropHiliteItem;

  std::shared_ptr<CFileCollector> m_pCollector;
  TMftFileInfofoVector m_Matches;

  struct PendingSearchRequest {
    std::shared_ptr<CFileCollector> collector;
    std::wstring query;
    SearchCategory category = SearchCategory::Everything;
    int sortCol = 0;
    bool sortAsc = true;
    uint64_t gen = 0;
  };

  std::shared_ptr<std::atomic<bool>> m_pAlive;
  std::shared_ptr<std::atomic<uint64_t>> m_pSearchGen;
  std::mutex m_SearchMutex;
  std::condition_variable m_SearchCv;
  PendingSearchRequest m_PendingSearch;
  bool m_bHasPendingSearch;
  bool m_bStopSearchThread;
  std::thread m_SearchThread;
  std::atomic<bool> m_bStopWatcher;
  std::thread m_WatcherThread;
  std::mutex m_QueryMutex;
  std::wstring m_ActiveQuery;
  SearchCategory m_ActiveCategory;
  std::vector<std::wstring> m_HighlightTerms;
  bool m_bScanning;
  bool m_bHasScanned;
  int m_nSortCol;
  bool m_bSortAsc;
  CString m_ScanSpan;

  void StartUsnWatcher();
  void StopUsnWatcher();
  void StartSearchWorker();
  void StopSearchWorker();
  void LayoutControls(int cx, int cy);
  SearchCategory GetSelectedCategory() const;
  void RunSearch(bool bShowWaitCursor = true);
  void SortMatches();
  void UpdateStatus(const CString& text);
  void GetSelectedRows(CSelRowArray& ar) const;
  CString GetItemFullPath(int index) const;
  CString GetItemFolderPath(int index) const;
  CString GetDropTargetFolder(CPoint listPt, int& outHitItem) const;
  void SetDropHilite(int nItem);
  void BeginDragSelection();
  void CopySelection(DWORD dropEffect);
  void PasteIntoSelection();
  void DeleteSelection();
  void OpenItem(int index, bool bForceFolder, bool bNewTab);
  void ShowItemContextMenu(CPoint screenPt);
  void TransferToActiveFolder(UINT wFunc);

  virtual BOOL PreTranslateMessage(MSG* pMsg);

  afx_msg int OnCreate(LPCREATESTRUCT lpCreateStruct);
  afx_msg void OnDestroy();
  afx_msg void OnSize(UINT nType, int cx, int cy);
  afx_msg HBRUSH OnCtlColor(CDC* pDC, CWnd* pWnd, UINT nCtlColor);
  afx_msg void OnEnChangeSearch();
  afx_msg void OnClearSearch();
  afx_msg void OnCategoryChanged();
  afx_msg void OnTimer(UINT_PTR nIDEvent);
  afx_msg LRESULT OnScanDone(WPARAM wParam, LPARAM lParam);
  afx_msg LRESULT OnIndexUpdated(WPARAM wParam, LPARAM lParam);
  afx_msg LRESULT OnSearchResultsReady(WPARAM wParam, LPARAM lParam);
  afx_msg void OnGetDispInfo(NMHDR* pNMHDR, LRESULT* pResult);
  afx_msg void OnColumnClick(NMHDR* pNMHDR, LRESULT* pResult);
  afx_msg void OnDblClkList(NMHDR* pNMHDR, LRESULT* pResult);
  afx_msg void OnBeginDragList(NMHDR* pNMHDR, LRESULT* pResult);
  afx_msg void OnRClickList(NMHDR* pNMHDR, LRESULT* pResult);
  afx_msg void OnCustomDrawList(NMHDR* pNMHDR, LRESULT* pResult);

  DECLARE_MESSAGE_MAP()
};
