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


#ifndef _TEXT_UTIL_H_
#define _TEXT_UTIL_H_

#include <string>
#include <vector>

void ConvertSpaces (int iCmd, CString &str, bool bExtentions);
void ChangeCase (int iCmd , CString &str);

void ParseHighlightTerms(const TCHAR *pattern,
                         std::vector<std::wstring> &outTerms,
                         bool splitWildcards = false);

void DrawHighlightedText(CDC *pDC, const CRect &rect, LPCTSTR text,
                         const std::vector<std::wstring> &terms,
                         UINT nFormat, bool bSelected);

#endif _TEXT_UTIL_H_

