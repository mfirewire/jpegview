/*  BatchCopyPath.h - the batch-rename path decisions, in a form the Linux
 *  CI can compile.
 *
 *  B9 (F-M05/F-M09/F-L11): IsCopyNeeded used to compare only a prefix of the
 *  target name against the current directory, so a target in an ancestor
 *  directory (C:\A is a prefix of C:\A\B) was misjudged as a same-directory
 *  rename; and the "outermost missing ancestor" walk for folder creation was
 *  inline in OnRename phase 2 while the confirmation dialog needed the same
 *  count, so the two could drift apart. Both now live here as plain C++17
 *  function templates over the character type (char on Linux, wchar_t under
 *  the Unicode MFC build), with no MFC dependency: BatchCopyDlg.cpp calls
 *  them with TCHAR strings, tests/batchcopy_path_test.cpp with char strings.
 *
 *  Inclusion rule: this header is included by BatchCopyDlg.cpp and by the
 *  Linux test TU. Everything here is a function template, so including it
 *  from more than one translation unit is safe (unlike FindEXIFBlock.h,
 *  whose function is non-inline and must stay single-TU).
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace Helpers {

namespace BatchCopyPathDetail {

// ASCII-only case folding: deterministic and identical on Linux and Windows.
// (Windows CompareNoCase folds more, but drive letters and the directory
// names this is compared against are ASCII in every case that matters here;
// non-ASCII characters compare exactly (the old _tcsnicmp code folded them per the locale).
inline char ToLowerAscii(char c) {
	return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}
inline wchar_t ToLowerAscii(wchar_t c) {
	return (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c;
}

inline bool IsSeparator(char c) { return c == '\\' || c == '/'; }
inline bool IsSeparator(wchar_t c) { return c == L'\\' || c == L'/'; }

} // namespace BatchCopyPathDetail

// One spelling of a directory for comparison: '/' becomes '\' and trailing
// separators are stripped, so "C:\", "C:" and "C:/" all compare as "C:" and
// "C:\A\" compares as "C:\A". A NULL input compares as the empty string.
template <typename CharT>
std::basic_string<CharT> NormalisedDirectory(const CharT* dir) {
	std::basic_string<CharT> s = (dir == nullptr) ? std::basic_string<CharT>() : std::basic_string<CharT>(dir);
	for (size_t i = 0; i < s.size(); i++) {
		if (BatchCopyPathDetail::IsSeparator(s[i])) {
			s[i] = (CharT)'\\';
		}
	}
	while (!s.empty() && s.back() == (CharT)'\\') {
		s.pop_back();
	}
	return s;
}

// True when both spell the same directory: full-string compare, case-
// insensitive, slash direction and trailing separators ignored. In
// particular "C:\A" and "C:\A\B" are NOT the same directory (the old prefix
// compare said they were, which is the F-M05 ancestor-direction bug).
template <typename CharT>
bool IsSameDirectory(const CharT* dirA, const CharT* dirB) {
	std::basic_string<CharT> a = NormalisedDirectory(dirA);
	std::basic_string<CharT> b = NormalisedDirectory(dirB);
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); i++) {
		if (BatchCopyPathDetail::ToLowerAscii(a[i]) != BatchCopyPathDetail::ToLowerAscii(b[i])) {
			return false;
		}
	}
	return true;
}

// The directory part of a path: everything up to (not including) the last
// separator. Empty when the path has no separator ("x.jpg" -> ""), and the
// drive-relative "C:" for a file directly in the root ("C:\x.jpg" -> "C:").
// A NULL input gives the empty string.
template <typename CharT>
std::basic_string<CharT> DirectoryOf(const CharT* path) {
	if (path == nullptr) {
		return std::basic_string<CharT>();
	}
	std::basic_string<CharT> s(path);
	size_t pos = std::basic_string<CharT>::npos;
	for (size_t i = 0; i < s.size(); i++) {
		if (BatchCopyPathDetail::IsSeparator(s[i])) {
			pos = i;
		}
	}
	if (pos == std::basic_string<CharT>::npos) {
		return std::basic_string<CharT>();
	}
	return s.substr(0, pos);
}

// The outermost missing ancestor of dir: walk up the parent chain while the
// parent does not exist, and return the highest directory that still has to
// be created. Empty when dir itself exists (nothing to create). `exists`
// takes a null-terminated path and answers whether it is present on disk.
// Exact port of the P1-13 walk in CBatchCopyDlg::OnRename phase 2 (which now
// calls this instead of walking inline): stop at the root (a separator at
// position 0) or when the parent exists.
template <typename CharT, typename ExistsFn>
std::basic_string<CharT> TopmostMissingAncestor(const CharT* dir, ExistsFn exists) {
	if (dir == nullptr || exists(dir)) {
		return std::basic_string<CharT>();
	}
	std::basic_string<CharT> topmost(dir);
	for (;;) {
		size_t slash = std::basic_string<CharT>::npos;
		for (size_t i = 0; i < topmost.size(); i++) {
			if (BatchCopyPathDetail::IsSeparator(topmost[i])) {
				slash = i;
			}
		}
		if (slash == std::basic_string<CharT>::npos || slash == 0) {
			break;
		}
		std::basic_string<CharT> parent = topmost.substr(0, slash);
		if (exists(parent.c_str())) {
			break;
		}
		topmost = parent;
	}
	return topmost;
}

// How many distinct folder chains would have to be created for these target
// directories: the outermost missing ancestor of each, deduplicated
// case-insensitively, so two files into "D:\New\Sub1" and "D:\New\Sub2"
// count as one folder, not two. Used by the F-M09 confirmation dialog;
// phase 2 creates exactly the chains counted here.
template <typename CharT, typename ExistsFn>
size_t CountMissingTopmostDirs(const std::vector<std::basic_string<CharT>>& targetDirs, ExistsFn exists) {
	std::vector<std::basic_string<CharT>> seen;
	size_t count = 0;
	for (size_t i = 0; i < targetDirs.size(); i++) {
		std::basic_string<CharT> top = TopmostMissingAncestor(targetDirs[i].c_str(), exists);
		if (top.empty()) {
			continue;
		}
		std::basic_string<CharT> key = NormalisedDirectory(top.c_str());
		for (size_t k = 0; k < key.size(); k++) {
			key[k] = BatchCopyPathDetail::ToLowerAscii(key[k]);
		}
		bool duplicate = false;
		for (size_t j = 0; j < seen.size(); j++) {
			if (seen[j] == key) {
				duplicate = true;
				break;
			}
		}
		if (!duplicate) {
			seen.push_back(key);
			count++;
		}
	}
	return count;
}

} // namespace Helpers
