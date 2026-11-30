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
#include "TextUtil.h"
#include "SplitPath.h"
#include "Resource.h"
#include "globals.h"

void  MakeUpper (CString &str)
{
	int last = str.GetLength ();

	/*int ext_pos = str.ReverseFind ('.');

	if (ext_pos != -1)
		last = ext_pos;*/

	for (int i = 0; i < last; i++)	
			str.SetAt (i, _totupper (str[i]));
				
}

void TitleCase (CString& str)
{
	if (str.GetLength () == 0)
		return;

	str.MakeLower ();	
	bool bNewWord = true;

	int last = str.GetLength ();

/*	int ext_pos = str.ReverseFind ('.');

	if (ext_pos != -1)
		last = ext_pos;*/

	for (int i = 0; i < last; i++)
	{
		if (_istalpha (str[i]))
		{
			if (bNewWord)
			{
				bNewWord = false;
				str.SetAt (i, _totupper (str[i]));
			}
		}
		else
			bNewWord = true;
	}
}

void ToggleCase (CString& str)
{
	if (str.GetLength () == 0)
		return;

	MakeUpper (str);	
	bool bNewWord = true;

	int last = str.GetLength ();

	/*int ext_pos = str.ReverseFind ('.');

	if (ext_pos != -1)
		last = ext_pos;*/

	for (int i = 0; i < last; i++)	
	{
		if (_istalpha (str[i]))
		{
			if (bNewWord)
			{
				bNewWord = false;
				str.SetAt (i, _tolower (str[i]));
			}
		}
		else
			bNewWord = true;
	}
}

void SentenceCase (CString& str)
{
	if (str.GetLength () == 0)
		return;

	str.MakeLower ();	
	str.SetAt (0, _toupper (str[0]));
}


void ChangeCase (int iCmd , CString &str)
{
 switch	(iCmd)
	{
		case ID_SENTENCECASE:
			SentenceCase (str);
			break;
			
		case ID_LOWERCASE:	
			str.MakeLower ();
			break;

		case ID_UPPERCASE:
			MakeUpper (str);
			break;

		case ID_TITLECASE:
			TitleCase (str);
			break;

		case ID_TOGGLECASE:
			ToggleCase (str);
			break;
	}
}


void Space2Underscore (CString & str)
{
	while (str.Replace (' ','_'));
}

void Underscore2Space (CString & str)
{
	while (str.Replace ('_',' '));
}

void Convert202Space (CString & str)
{
	while (str.Replace (_T("%20"), _T(" ")));
}

void ConvertPoint2Space (CString & str, bool bExtentions)
{
	if (bExtentions)
	{
		CSplitPath path (str);
		CString tmp;
		tmp = path.GetDrive();
		tmp += path.GetDir();
		tmp += path.GetFName();
		while (tmp.Replace (_T("."), _T(" ")));

		tmp += path.GetExt();
		str = tmp;
	}
	else
		while (str.Replace (_T("."), _T(" ")));		
}
void ConvertSpaces (int iCmd, CString &str, bool bExtentions)
{
	switch	(iCmd)
	{
		case ID_CONVERT20TOSPACE:
			Convert202Space (str);
			break;
			
		case ID_CONVERTUNDERSCORETOSPACE:	
			Underscore2Space (str);
			break;

		case ID_CONVERTSPACETOUNDERSCORE:
			Space2Underscore (str);
			break;	
		case ID_CONVERTPOINTTOSPACE:
			ConvertPoint2Space (str, bExtentions);
			break;
	}
}

void ParseHighlightTerms(const TCHAR *pattern,
                         std::vector<std::wstring> &outTerms,
                         bool splitWildcards)
{
	outTerms.clear();
	if (!pattern || !pattern[0])
		return;

	std::wstring_view src(pattern);
	size_t i = 0;
	auto isSep = [splitWildcards](wchar_t ch) {
		if (ch == L' ' || ch == L'\t')
			return true;
		if (splitWildcards && (ch == L';' || ch == L'*' || ch == L'?'))
			return true;
		return false;
	};

	while (i < src.length())
	{
		while (i < src.length() && isSep(src[i]))
			++i;
		if (i >= src.length())
			break;
		size_t start = i;
		while (i < src.length() && !isSep(src[i]))
			++i;
		if (i > start)
			outTerms.emplace_back(src.substr(start, i - start));
	}
}

void DrawHighlightedText(CDC *pDC, const CRect &rect, LPCTSTR text,
                         const std::vector<std::wstring> &terms,
                         UINT nFormat, bool bSelected)
{
	if (!pDC || !text || !text[0] || rect.Width() <= 0 || rect.Height() <= 0)
		return;

	if (terms.empty())
	{
		::DrawText(pDC->m_hDC, text, -1, const_cast<LPRECT>(static_cast<LPCRECT>(&rect)),
		           nFormat | DT_NOPREFIX);
		return;
	}

	std::wstring_view sv(text);
	std::vector<std::pair<size_t, size_t>> spans;

	for (const auto &term : terms)
	{
		if (term.empty() || term.length() > sv.length())
			continue;

		const size_t maxPos = sv.length() - term.length();
		for (size_t pos = 0; pos <= maxPos; ++pos)
		{
			if (::CompareStringOrdinal(sv.data() + pos, static_cast<int>(term.length()),
			                           term.data(), static_cast<int>(term.length()),
			                           TRUE) == CSTR_EQUAL)
			{
				spans.emplace_back(pos, pos + term.length());
				pos += term.length() - 1;
			}
		}
	}

	if (spans.empty())
	{
		::DrawText(pDC->m_hDC, text, -1, const_cast<LPRECT>(static_cast<LPCRECT>(&rect)),
		           nFormat | DT_NOPREFIX);
		return;
	}

	std::sort(spans.begin(), spans.end());
	std::vector<std::pair<size_t, size_t>> merged;
	for (const auto &sp : spans)
	{
		if (merged.empty() || sp.first > merged.back().second)
			merged.push_back(sp);
		else if (sp.second > merged.back().second)
			merged.back().second = sp.second;
	}

	int oldBkMode = pDC->SetBkMode(TRANSPARENT);
	COLORREF oldTextClr = pDC->GetTextColor();
	const COLORREF hlBg = bSelected ? RGB(255, 224, 102) : RGB(255, 240, 140);

	// Compute vertical band matching text height
	TEXTMETRIC tm = {0};
	pDC->GetTextMetrics(&tm);
	int textTop = rect.top;
	int textBot = rect.bottom;
	if (nFormat & DT_VCENTER)
	{
		int pad = (rect.Height() - tm.tmHeight) / 2;
		if (pad > 1)
		{
			textTop = rect.top + pad - 1;
			textBot = rect.bottom - pad + 1;
		}
	}

	if (!bSelected)
	{
		// Draw highlight pills behind the text, then draw full text once
		for (const auto &[s, e] : merged)
		{
			int x0 = rect.left + (s > 0 ? pDC->GetTextExtent(text, static_cast<int>(s)).cx : 0);
			int x1 = rect.left + pDC->GetTextExtent(text, static_cast<int>(e)).cx;
			if (x0 >= rect.right)
				break;
			if (x1 > rect.right)
				x1 = rect.right;
			if (x1 > x0)
			{
				pDC->FillSolidRect(x0, textTop, x1 - x0, textBot - textTop, hlBg);
			}
		}
		CRect rcDraw = rect;
		::DrawText(pDC->m_hDC, text, -1, &rcDraw, nFormat | DT_NOPREFIX);
	}
	else
	{
		// On selected rows, draw full text first, then overdraw matched spans
		// with dark text on the highlight pill so contrast stays crisp
		CRect rcDraw = rect;
		::DrawText(pDC->m_hDC, text, -1, &rcDraw, nFormat | DT_NOPREFIX);

		pDC->SetTextColor(RGB(0, 0, 0));
		for (const auto &[s, e] : merged)
		{
			int x0 = rect.left + (s > 0 ? pDC->GetTextExtent(text, static_cast<int>(s)).cx : 0);
			int x1 = rect.left + pDC->GetTextExtent(text, static_cast<int>(e)).cx;
			if (x0 >= rect.right)
				break;
			if (x1 > rect.right)
				x1 = rect.right;
			if (x1 > x0)
			{
				pDC->FillSolidRect(x0, textTop, x1 - x0, textBot - textTop, hlBg);
				CRect rcSeg(x0, rect.top, x1, rect.bottom);
				::DrawText(pDC->m_hDC, text + s, static_cast<int>(e - s), &rcSeg,
				           (nFormat & ~(DT_END_ELLIPSIS | DT_PATH_ELLIPSIS)) | DT_NOPREFIX);
			}
		}
		pDC->SetTextColor(oldTextClr);
	}

	pDC->SetBkMode(oldBkMode);
}
