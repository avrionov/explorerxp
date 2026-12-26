#pragma once

#include <windows.h>
#include <atlstr.h>
#include <tchar.h>

inline void SureBackSlash(CString& cs) {
  if (!cs.IsEmpty() && cs[cs.GetLength() - 1] != _T('\\')) {
    cs += _T('\\');
  }
}

inline bool IsDots(const TCHAR* name) {
  return name && name[0] == _T('.') &&
         (name[1] == _T('\0') || (name[1] == _T('.') && name[2] == _T('\0')));
}

inline bool ifNotJunctionPoint(DWORD fAttribs) {
  return (fAttribs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}
