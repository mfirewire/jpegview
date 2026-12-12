#include "StdAfx.h"
#include "FileList.h"
#include "SettingsProvider.h"
#include "Helpers.h"
#include "NLS.h"
#include "DirectoryWatcher.h"
#include "Shlwapi.h"
#include <stdlib.h>
#include <new> // ST-10: std::nothrow
#include <vector>
#include <memory> // std::unique_ptr

///////////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////////

// static initializers
Helpers::ESorting CFileDesc::sm_eSorting = Helpers::FS_LastModTime;
bool CFileDesc::sm_bSortAscending = true;
Helpers::ENavigationMode CFileList::sm_eMode = Helpers::NM_LoopDirectory;

// Helper to add the current file of filefind object to the list
static void AddToFileList(std::list<CFileDesc> & fileList, CFindFile & fileFind, LPCTSTR expectedExtension) {
	if (!fileFind.IsDirectory()) {
		if (expectedExtension != NULL) {
			// compare if the extension is the expected extension
			// this is required because a strange behavior of CFindFile: If searching for "*.tif", .tiff files are also found
			CString fileName = fileFind.GetFileName();
			int lastDot = fileName.ReverseFind(_T('.'));
			if (_tcsicmp(((LPCTSTR)fileName) + lastDot + 1, expectedExtension) != 0) {
				return;
			}
		}
		FILETIME lastWriteTime, creationTime;
		fileFind.GetLastWriteTime(&lastWriteTime);
		fileFind.GetCreationTime(&creationTime);
		CFileDesc thisFile(fileFind.GetFilePath(), &lastWriteTime, &creationTime, fileFind.GetFileSize());
		fileList.push_back(thisFile);
	}
}

// F-M10: a directory is traversable only if it is a real directory
// (not . / ..) without the hidden or system attributes. A reparse point
// is traversable only when it is a genuine volume mount point (P3-5);
// junctions and symlinks are still blocked. The discriminator is
// ::GetVolumeNameForVolumeMountPoint, not the reparse tag: junctions and
// mount points share IO_REPARSE_TAG_MOUNT_POINT, so the tag cannot tell
// them apart. The attributes come from ::GetFileAttributes on the
// full path (one stat per directory): CFindFile is WTL's atlfile.h wrapper
// and its attribute helpers were not relied on, so the check does not
// depend on the WTL version (no atlfile.h is available in this repo to
// verify against). A failed GetFileAttributes (e.g. the directory vanished
// between FindFirstFile and this call) fails open: the directory is still
// listed and the later TryCreateFileList simply finds no images in it.
// Residual: a cross-volume mount loop (volume A mounts volume B, volume B
// mounts volume A) is possible in principle and is not intercepted by the
// visited set or the chain checks in TryCreateFileList, which both compare
// spellings; traversal is bounded by MAX_PATH.
static bool IsTraversableDirectory(CFindFile& fileFind) {
	if (!fileFind.IsDirectory() || fileFind.IsDots()) {
		return false;
	}
	DWORD dwAttrs = ::GetFileAttributes(fileFind.GetFilePath());
	if (dwAttrs == INVALID_FILE_ATTRIBUTES) {
		return true;
	}
	if (dwAttrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) {
		return false;
	}
	if (dwAttrs & FILE_ATTRIBUTE_REPARSE_POINT) {
		// P3-5: only a genuine volume mount point is traversable.
		// GetVolumeNameForVolumeMountPoint succeeds only for real volume
		// mount points and fails for junctions and symlinks; the path
		// must end in a backslash. A failure fails closed (blocked).
		TCHAR szVolumeName[MAX_PATH];
		return ::GetVolumeNameForVolumeMountPoint(fileFind.GetFilePath() + _T("\\"), szVolumeName, MAX_PATH) != 0;
	}
	return true;
}

// F-M10: normalize a directory path into a visited-set key: resolve '.'
// and '..' with GetFullPathName, strip a trailing backslash (except the
// root "C:\"), and lowercase, so spelling variants of the same directory
// compare equal. GetFullPathName does NOT resolve junctions/symlinks, so
// this key only guards spelling variants. If the path does not fit in
// MAX_PATH the unnormalized path is used as the key (fail open: the set
// still dedups exact repeats).
static CString NormalizeDirPathForVisited(const CString& sDirectory) {
	TCHAR szFull[MAX_PATH];
	DWORD nLen = ::GetFullPathName(sDirectory, MAX_PATH, szFull, NULL);
	CString sNorm;
	if (nLen > 0 && nLen < MAX_PATH) {
		sNorm = szFull;
	} else {
		sNorm = sDirectory;
	}
	while (sNorm.GetLength() > 3 && sNorm[sNorm.GetLength() - 1] == _T('\\')) {
		sNorm = sNorm.Left(sNorm.GetLength() - 1);
	}
	sNorm.MakeLower();
	return sNorm;
}

static bool s_bUseLogicalStringCompare = true;
static bool s_bUseLogicalStringCompareValid = false;

// Used by method below
static bool IsNoLogicalStrCmpSetInRegistryHive(HKEY hKeyRoot) {
	HKEY key;
	if (RegOpenKeyEx(hKeyRoot, _T("Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer"), 0, KEY_READ, &key) == ERROR_SUCCESS) {
		DWORD value;
		DWORD size = sizeof(DWORD);
		DWORD type;
		if (RegQueryValueEx(key, _T("NoStrCmpLogical"), NULL, &type, (LPBYTE)&value, &size) == ERROR_SUCCESS) {
			if (type == REG_DWORD) {
				RegCloseKey(key);
				return value == 1;
			}
		}
		RegCloseKey(key);
	}
	return false;
}

// Queries the registry if logical string comparing (file9.txt before file10.txt) shall be used.
// This is default in Windows XP and later.
static bool UseLogicalStringCompare() {
	if (!s_bUseLogicalStringCompareValid) {
		s_bUseLogicalStringCompareValid = true;
		s_bUseLogicalStringCompare = !(IsNoLogicalStrCmpSetInRegistryHive(HKEY_LOCAL_MACHINE) || 
			IsNoLogicalStrCmpSetInRegistryHive(HKEY_CURRENT_USER));
	}
	return s_bUseLogicalStringCompare;
}

// F-L07: folder names sort by the same rules as file names
// (CFileDesc::SortAscending / operator<): logical string compare
// (StrCmpLogicalW, or _tcsicoll when the registry disables it) and
// the sort direction from sm_bSortAscending. Strict weak ordering
// like operator<: compare ascending first, then the reverse; equal
// keys compare equal in both directions (never "a<b ^ invert").
static bool CompareDirNamesAscending(const CString& sA, const CString& sB) {
	if (UseLogicalStringCompare()) {
		return StrCmpLogicalW(sA, sB) < 0;
	} else {
		return _tcsicoll(sA, sB) < 0;
	}
}

static bool CompareDirNames(const CString& sA, const CString& sB) {
	if (CompareDirNamesAscending(sA, sB)) {
		return CFileDesc::IsSortedAscending();
	}
	if (CompareDirNamesAscending(sB, sA)) {
		return !CFileDesc::IsSortedAscending();
	}
	return false; // equal names
}

///////////////////////////////////////////////////////////////////////////////////
// CFileDesc
///////////////////////////////////////////////////////////////////////////////////

CFileDesc::CFileDesc(const CString & sName, const FILETIME* lastModTime, const FILETIME* creationTime, __int64 fileSize) {
	m_sName = sName;
	m_sTitle = (LPCTSTR)m_sName + sName.ReverseFind(_T('\\')) + 1;
	memcpy(&m_lastModTime, lastModTime, sizeof(FILETIME));
	memcpy(&m_creationTime, creationTime, sizeof(FILETIME));
	m_nRandomOrderNumber = rand();
	m_fileSize = fileSize;
}

CFileDesc::CFileDesc() {
	m_sName = _T("");
	m_sTitle = (LPCTSTR)m_sName;
	memset(&m_lastModTime, 0, sizeof(FILETIME));
	memset(&m_creationTime, 0, sizeof(FILETIME));
	m_nRandomOrderNumber = rand();
	m_fileSize = 0;
}

bool CFileDesc::SortAscending(const CFileDesc& other) const {
	if (sm_eSorting == Helpers::FS_CreationTime || sm_eSorting == Helpers::FS_LastModTime) {
		const FILETIME* pTime = (sm_eSorting == Helpers::FS_LastModTime) ? &m_lastModTime : &m_creationTime;
		const FILETIME* pTimeOther = (sm_eSorting == Helpers::FS_LastModTime) ? &(other.m_lastModTime) : &(other.m_creationTime);
		if (pTime->dwHighDateTime < pTimeOther->dwHighDateTime) {
			return true;
		} else if (pTime->dwHighDateTime > pTimeOther->dwHighDateTime) {
			return false;
		} else {
			return pTime->dwLowDateTime < pTimeOther->dwLowDateTime;
		}
	} else if (sm_eSorting == Helpers::FS_Random) {
		return m_nRandomOrderNumber < other.m_nRandomOrderNumber;
	} else if (sm_eSorting == Helpers::FS_FileSize) {
		return m_fileSize < other.m_fileSize;
	} else {
		if (UseLogicalStringCompare()) {
			// If the filename contains numbers, we want to sort the files
			// according to the numbers to place 'File9' before 'File10'
			return StrCmpLogicalW(m_sTitle, other.m_sTitle) < 0;
		} else {
			return _tcsicoll(m_sTitle, other.m_sTitle) < 0;
		}
	}
}

bool CFileDesc::operator < (const CFileDesc& other) const {
	// Must be a strict weak ordering: with the old "SortAscending(other) ^ invert"
	// form two files comparing equal in descending order were both less than each
	// other, which std::sort is allowed to turn into out-of-bounds writes and
	// list::sort into an arbitrary order.
	if (SortAscending(other)) {
		return sm_bSortAscending;
	}
	if (other.SortAscending(*this)) {
		return !sm_bSortAscending;
	}
	return false; // equal sort keys
}


void CFileDesc::SetName(LPCTSTR sNewName) {
	m_sName = sNewName;
	m_sTitle = (LPCTSTR)m_sName + m_sName.ReverseFind(_T('\\')) + 1;
}

void CFileDesc::SetModificationDate(const FILETIME& lastModDate) {
	memcpy(&m_lastModTime, &lastModDate, sizeof(FILETIME));
}

///////////////////////////////////////////////////////////////////////////////////
// Public interface
///////////////////////////////////////////////////////////////////////////////////

// image file types supported internally (there are additional endings for RAW, WIC and Extra - these come from INI file)
// NOTE: when adding more supported filetypes, update installer to add another extension for "SupportedTypes"
static const int cnNumEndingsInternal = 47;
static const TCHAR* csFileEndingsInternal[cnNumEndingsInternal] = {_T("jpg"), _T("jpeg"), _T("jpe"), _T("jfif"), _T("jps"), _T("jfi"), _T("jif"), _T("mpo"), _T("bmp"), _T("png"), _T("apng"),
	_T("tif"), _T("tiff"), _T("gif"), _T("webp"), _T("jxl"), _T("avif"), _T("avifs"), _T("avis"), _T("heif"), _T("heic"), _T("hif"), _T("tga"), _T("icb"), _T("vda"), _T("vst"), _T("qoi"), _T("psd"), _T("psb"), _T("ppm"), _T("pgm"), _T("pnm"), 
	_T("ico"), _T("cur"), _T("wmf"), _T("emf"), _T("hdr"), _T("rgbe"), _T("pbm"), _T("pam"), _T("jp2"), _T("j2k"), _T("j2c"), _T("jpx"), _T("jpf"), _T("exr"), _T("svg") };
// supported camera RAW formats
static const TCHAR* csFileEndingsRAW = _T("*.pef;*.dng;*.crw;*.nef;*.cr2;*.mrw;*.rw2;*.orf;*.x3f;*.arw;*.kdc;*.nrw;*.dcr;*.sr2;*.srf;*.raf;*.kc2;*.erf;*.3fr;*.raw;*.mef;*.mos;*.mdc;*.cr3;*.srw");


// Supported file endings, unbounded (F-H03): the old MAX_ENDINGS = 128 cap
// truncated long user FileEndingsExtra lists. Entries point at strings
// owned by the INI copy buffers or the internal table; the list only grows.
static std::vector<LPCTSTR> sFileEndings;

__declspec(dllimport) bool __stdcall WICPresent(void);

// Check if Windows Image Codecs library is present
static bool WICPresentGuarded(void) {
	try {
		return WICPresent();
	} catch (...) {
		return false;
	}
}

// Parses a semicolon separated list of file endings of the form "*.nef;*.cr2;*.dng"
// Returns true if at least one new ending was added. F-H03: the list is
// unbounded, so no ending is ever dropped for being past a cap; duplicates
// are skipped case-insensitively instead of consuming a slot.
static bool ParseAndAddFileEndings(LPCTSTR sEndings) {
	bool bAdded = false;
	if (_tcslen(sEndings) > 2) {
		LPTSTR buffer = new TCHAR[_tcslen(sEndings) + 1]; // this buffer will not be freed deliberately!
		_tcscpy(buffer, sEndings);
		LPTSTR sStart = buffer, sCurrent = buffer;
		while (*sCurrent != 0) {
			while (*sCurrent != 0 && *sCurrent != _T(';')) {
				sCurrent++;
			}
			if (*sCurrent == _T(';')) {
				*sCurrent = 0;
				sCurrent++;
			}
			if (_tcslen(sStart) > 2) {
				LPCTSTR sEnding = sStart + 2;
				bool bDuplicate = false;
				for (int i = 0; i < (int)sFileEndings.size(); i++) {
					if (_tcsicmp(sFileEndings[i], sEnding) == 0) {
						bDuplicate = true;
						break;
					}
				}
				if (bDuplicate) {
					// already in the list: do not add it again
				} else {
					sFileEndings.push_back(sEnding);
					bAdded = true;
				}
			}
			sStart = sCurrent;
		}
	}
	return bAdded;
}

// Gets all supported file endings, including the ones from WIC.
// The length of the returned list is (int)sFileEndings.size()
static LPCTSTR* GetSupportedFileEndingList() {
	if (sFileEndings.empty()) {
		sFileEndings.assign(csFileEndingsInternal, csFileEndingsInternal + cnNumEndingsInternal);

		LPCTSTR sFileEndingsWIC = CSettingsProvider::This().FilesProcessedByWIC();
		if (_tcslen(sFileEndingsWIC) > 2 && WICPresentGuarded()) {
			ParseAndAddFileEndings(sFileEndingsWIC);
		}
		ParseAndAddFileEndings(CSettingsProvider::This().FileEndingsRAW());
		ParseAndAddFileEndings(CSettingsProvider::This().FileEndingsExtra());
	}
	return sFileEndings.data();
}

// E4: sorted index over the supported file endings, for O(log n) lookup
// instead of a linear scan (one entry per ending in the unbounded list)
// per file in FindFiles / per IsImageFile call. The entries point into
// the same
// storage as sFileEndings, so no ending string is ever copied; the index
// is rebuilt whenever ParseAndAddFileEndings grows the list (e.g. a
// temporarily added RAW ending, O-05), detected by the count. The list
// only ever grows and duplicates are skipped case-insensitively when
// adding, so the count is enough to detect staleness.
struct SFileEndingEntry {
	LPCTSTR pszEnding; // extension without dot, e.g. "nef"
	int nOriginalIndex; // position in sFileEndings (E9 match priority)
};
static SFileEndingEntry* sSortedFileEndings = NULL; // freed and rebuilt when the list grows
static int s_nSortedFileEndings = -1; // (int)sFileEndings.size() the index was built from

static int __cdecl CompareFileEndings(const void* pA, const void* pB) {
	return _tcsicmp(((const SFileEndingEntry*)pA)->pszEnding, ((const SFileEndingEntry*)pB)->pszEnding);
}

// ST-10: returns false when the sorted index cannot be built (out of
// memory). The old plain new threw bad_alloc to the UI thread; with
// nothrow the caller fails closed instead (FindSupportedEndingRun
// reports "no match", so FindFiles lists nothing and IsImageFile
// returns false) and retries the allocation on the next call, since
// s_nSortedFileEndings stays -1. On a rebuild (the list grew) the new
// index is allocated before the old one is freed, so a failed
// allocation keeps the previous, still-valid index.
static bool EnsureSortedFileEndings() {
	LPCTSTR* allFileEndings = GetSupportedFileEndingList();
	int nNumEndings = (int)sFileEndings.size();
	if (s_nSortedFileEndings != nNumEndings) {
		// Rebuild the index sized to the current list (F-H03: unbounded).
		// Allocate the new index before freeing the old one, so a failed
		// allocation keeps the previous index and fails closed (ST-10).
		SFileEndingEntry* pNewIndex = new(std::nothrow) SFileEndingEntry[nNumEndings];
		if (pNewIndex == NULL) {
			return false;
		}
		delete[] sSortedFileEndings;
		sSortedFileEndings = pNewIndex;
		for (int i = 0; i < nNumEndings; i++) {
			sSortedFileEndings[i].pszEnding = allFileEndings[i];
			sSortedFileEndings[i].nOriginalIndex = i;
		}
		qsort(sSortedFileEndings, nNumEndings, sizeof(SFileEndingEntry), CompareFileEndings);
		s_nSortedFileEndings = nNumEndings;
	}
	return true;
}

// Compares an ending against a (pointer, length) extension run, as used by
// the slideshow-list scan (E9), where the run is not NUL-terminated.
// Identical ordering to _tcsicmp (first differing character, else the
// shorter string is smaller), so binary search over the sorted index
// stays valid.
static int CompareEndingToRun(LPCTSTR pszEnding, LPCTSTR pRun, size_t nRunLen) {
	size_t nEndingLen = _tcslen(pszEnding);
	size_t nCommon = (nEndingLen < nRunLen) ? nEndingLen : nRunLen;
	int nCmp = _tcsnicmp(pszEnding, pRun, nCommon);
	if (nCmp != 0) {
		return nCmp;
	}
	if (nEndingLen < nRunLen) {
		return -1;
	}
	if (nEndingLen > nRunLen) {
		return 1;
	}
	return 0;
}

// Binary search over the sorted index for an extension run (E9) or a
// NUL-terminated extension (E4). Returns the entry, or NULL.
static const SFileEndingEntry* FindSupportedEndingRun(LPCTSTR pRun, size_t nRunLen) {
	if (!EnsureSortedFileEndings()) {
		return NULL; // ST-10: no index (OOM) -> no match, fail closed
	}
	int nLow = 0;
	int nHigh = s_nSortedFileEndings - 1;
	while (nLow <= nHigh) {
		int nMid = (nLow + nHigh) / 2;
		int nCmp = CompareEndingToRun(sSortedFileEndings[nMid].pszEnding, pRun, nRunLen);
		if (nCmp == 0) {
			return &sSortedFileEndings[nMid];
		} else if (nCmp < 0) {
			nLow = nMid + 1;
		} else {
			nHigh = nMid - 1;
		}
	}
	return NULL;
}

// E4: case-insensitive exact match of an extension (without dot) against
// the supported endings. Replaces the linear _tcsicmp scan in FindFiles
// and the MakeLower copy in IsImageFile; unlike the old IsImageFile it
// also matches when the ini lists an ending in upper case, which
// FindFiles already listed.
static bool IsSupportedFileEnding(LPCTSTR sEnding) {
	if (sEnding == NULL || *sEnding == 0) {
		return false;
	}
	return FindSupportedEndingRun(sEnding, _tcslen(sEnding)) != NULL;
}

// E9: scans one slideshow-list line for a supported extension, in place.
// At each '.', the following run of extension characters (letters/digits)
// is looked up in the shared sorted suffix set (E4) instead of running
// stristr() once per suffix, which copied the whole line on every call.
// Returns a pointer to the '.' of the winning match, or NULL. Among
// several matches the ending earliest in the supported-endings list wins,
// as the old per-suffix loop did (first suffix with any occurrence, and
// its first occurrence in the line). One intentional difference from the
// old stristr loop, narrower: a ".jpgx" run no longer matches ".jpg"
// (the old code then extracted the whole "photo.jpgx" token and added
// the file if it existed on disk, even though its extension is not
// supported at all).
static TCHAR* FindSlideShowEndingDot(TCHAR* pLine) {
	const SFileEndingEntry* pBest = NULL;
	TCHAR* pBestDot = NULL;
	for (TCHAR* pDot = pLine; *pDot != 0; pDot++) {
		if (*pDot != _T('.')) {
			continue;
		}
		LPCTSTR pRun = pDot + 1;
		size_t nRunLen = 0;
		while (pRun[nRunLen] != 0) {
			TCHAR c = pRun[nRunLen];
			if ((c >= _T('A') && c <= _T('Z')) || (c >= _T('a') && c <= _T('z')) || (c >= _T('0') && c <= _T('9'))) {
				nRunLen++;
			} else {
				break;
			}
		}
		if (nRunLen == 0) {
			continue;
		}
		const SFileEndingEntry* pEntry = FindSupportedEndingRun(pRun, nRunLen);
		if (pEntry != NULL && (pBest == NULL || pEntry->nOriginalIndex < pBest->nOriginalIndex)) {
			pBest = pEntry;
			pBestDot = pDot;
		}
	}
	return pBestDot;
}

CFileList::CFileList(const CString & sInitialFile, CDirectoryWatcher & directoryWatcher, 
	Helpers::ESorting eInitialSorting, bool isSortedAscending, bool bWrapAroundFolder, int nLevel, bool forceSorting)
	: m_directoryWatcher(directoryWatcher), m_nCurrentIndex(-1), m_bSlideShowListTruncated(false) {

	CFileDesc::SetSorting(eInitialSorting, isSortedAscending);
	m_bDeleteHistory = true;
	m_bWrapAroundFolder = bWrapAroundFolder;
	m_sInitialFile = sInitialFile;
	m_nLevel = nLevel;
	m_next = m_prev = NULL;
	int nPos = sInitialFile.ReverseFind(_T('\\'));
	m_sDirectory = (nPos > 0) ? sInitialFile.Left(nPos) : _T(""); // the backslash is stripped away!
	// F-L10: look for the dot only in the file name, not the whole path:
	// a dotted directory (C:\my.dir\photo) used to yield the bogus
	// extension "dir\photo". Like Helpers::GetImageFormat, the last
	// separator may be '\' or '/'. A dot at the start of the basename
	// (a leading-dot file such as ".jpg") still counts as an extension,
	// again like Helpers::GetImageFormat.
	int nSlash = max(sInitialFile.ReverseFind(_T('\\')), sInitialFile.ReverseFind(_T('/')));
	nPos = sInitialFile.ReverseFind(_T('.'));
	if (nPos <= nSlash) {
		nPos = -1;
	}
	DWORD dwInitialFileAttributes = ::GetFileAttributes(sInitialFile);
	// Check for INVALID_FILE_ATTRIBUTES first: its 0xFFFFFFFF value has every
	// attribute bit set, so a path that does not exist used to be taken for a
	// directory and the caller ended up listing the parent folder.
	bool bIsDirectory = dwInitialFileAttributes != INVALID_FILE_ATTRIBUTES && (dwInitialFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	CString sExtensionInitialFile = (nPos >= 0) ? sInitialFile.Right(sInitialFile.GetLength()-nPos-1) : _T("");
	sExtensionInitialFile.MakeLower();
	bool bImageFile = !bIsDirectory && IsImageFile(sExtensionInitialFile);
	// O-05: match whole ';'-separated segments, not a prefix substring:
	// _tcsstr("*.sr2;...", "*.sr") matched, so a "*.sr" file was wrongly
	// treated as a supported RAW file. IsInFileEndingList (Helpers.cpp,
	// F-12) compares the ".ext" form against each "*.ext" token.
	CString sDottedInitialExtension = _T(".") + sExtensionInitialFile;
	if (!bIsDirectory && !bImageFile && !sExtensionInitialFile.IsEmpty() && Helpers::IsInFileEndingList(csFileEndingsRAW, (LPCTSTR)sDottedInitialExtension + 1)) {
		// initial file is a supported camera raw file but was excluded in INI file - add temporarily to file ending list
		// F-H03: only claim the file is an image file when the extension
		// was actually added (a duplicate adds nothing). Otherwise the
		// file must fall through to the single-file branch instead of
		// FindFiles plus the first-image fallback.
		if (ParseAndAddFileEndings(_T("*.") + sExtensionInitialFile)) {
			CSettingsProvider::This().AddTemporaryRAWFileEnding(sExtensionInitialFile);
			bImageFile = true;
		}
	}
	m_bIsSlideShowList = !bIsDirectory && !bImageFile && TryReadingSlideShowList(sInitialFile);
	m_nMarkedIndexShow = -1;

	m_directoryWatcher.SetCurrentDirectory(m_sDirectory);

	if (!m_bIsSlideShowList) {
		if (bImageFile || bIsDirectory) {
			FindFiles();
			std::list<CFileDesc>::iterator iterInitial = FindFile(sInitialFile);
			// F-H02: a directory path is never an entry of its own listing,
			// so opening a folder falls back to the first image (also in
			// wrap mode, where TryCreateFileList opens the next folder this
			// way). An image file that is not in the list stays at end()
			// and shows the empty state instead of silently jumping to
			// the first image.
			if (iterInitial == m_fileList.end() && bIsDirectory) {
				iterInitial = m_fileList.begin();
			}
			SetCurrentIter(iterInitial);
			if (iterInitial == m_fileList.end() && !bIsDirectory && !m_fileList.empty()) {
				// The opened image file is not in its folder's list: remember
				// it, so the empty state can name it and Next/Prev can
				// navigate on from its insertion point (same missing-file
				// state as in SetSorting/Reload).
				CFindFile fileFind;
				if (fileFind.FindFile(sInitialFile)) {
					FILETIME lastWriteTime, creationTime;
					fileFind.GetLastWriteTime(&lastWriteTime);
					fileFind.GetCreationTime(&creationTime);
					NoteMissingFile(CFileDesc(fileFind.GetFilePath(), &lastWriteTime, &creationTime, fileFind.GetFileSize()));
				} else {
					FILETIME ftZero = { 0, 0 };
					NoteMissingFile(CFileDesc(sInitialFile, &ftZero, &ftZero, 0));
				}
			}
			m_iterStart = bWrapAroundFolder ? m_iter : m_fileList.begin();
			// F-H02: an end() anchor would make Next()'s folder-finished check
			// unreachable (iterTemp wraps to begin() before the comparison),
			// so Next() would cycle inside the folder forever instead of
			// advancing to the next folder. Anchor a missing file at begin();
			// the displayed image is m_iter (still end(), empty state) -- only
			// the navigation anchor moves.
			if (bWrapAroundFolder && m_iterStart == m_fileList.end()) {
				m_iterStart = m_fileList.begin();
			}
		} else {
			// neither image file nor directory nor list of file names - try to read anyway but normally will fail
			CFindFile fileFind;
			if (fileFind.FindFile(sInitialFile)) {
				AddToFileList(m_fileList, fileFind, NULL);
			}
			m_iter = m_iterStart = m_fileList.begin();
			m_nCurrentIndex = m_fileList.empty() ? -1 : 0;
		}
	} else {
		sm_eMode = Helpers::NM_LoopDirectory;
		if (forceSorting) m_fileList.sort();
		m_iter = m_iterStart = m_fileList.begin();
		m_nCurrentIndex = m_fileList.empty() ? -1 : 0;
	}
}

CFileList::~CFileList() {
	if (m_bDeleteHistory) {
		DeleteHistory();
	}
	m_fileList.clear();
}

CString CFileList::GetSupportedFileEndings() {
	LPCTSTR* allFileEndings = GetSupportedFileEndingList();
	CString sList;
	for (int i = 0; i < (int)sFileEndings.size(); i++) {
		sList += _T("*.");
		sList += allFileEndings[i];
		if (i+1 < (int)sFileEndings.size()) sList += _T(";");
	}
	return sList;
}

void CFileList::Reload(LPCTSTR sFileName, bool clearForwardHistory) {
	LPCTSTR sCurrent = sFileName;
	if (sCurrent == NULL) {
		sCurrent = Current();
		if (sCurrent == NULL) {
			if (HasMissingFile()) {
				// Already in the missing-file state: re-enumerate
				// around the recorded file instead of wiping the list,
				// so it can be found again if it came back (and the
				// missing state otherwise survives the reload).
				sCurrent = MissingFileName();
			} else {
				m_fileList.clear();
				return;
			}
		}
	}

	CString sCurrentFile = sCurrent;
	// Capture the anchor file's descriptor before the list is rebuilt
	// (same anchor as in SetSorting): if it left the folder, its sort
	// keys are needed for the missing-file insertion point.
	CFileDesc anchorDesc;
	bool bHaveAnchorDesc = false;
	{
		std::list<CFileDesc>::iterator itAnchor = FindFile(sCurrentFile);
		if (itAnchor != m_fileList.end()) {
			anchorDesc = *itAnchor;
			bHaveAnchorDesc = true;
		}
	}

	if (clearForwardHistory) {
		// delete the chain of CFileLists forward
		CFileList* pFileList = this->m_next;
		while (pFileList != NULL && pFileList->m_prev != NULL) {
			CFileList* thisList = pFileList;
			pFileList = pFileList->m_next;
			thisList->m_bDeleteHistory = false;
			delete thisList;
		}
		m_next = NULL;
	}

	if (!m_bIsSlideShowList) {
		FindFiles();
		// F-H02: FindFile returns end() when the anchor file is gone; the
		// current file keeps the not-found value (empty state) while
		// m_iterStart is re-anchored at begin() below, so Next() can still
		// detect a completed loop and advance to the next folder.
		// F-M08: the anchor is the file being reloaded to (sCurrentFile),
		// not the file the list was opened with (m_sInitialFile).
		m_iterStart = m_bWrapAroundFolder ? FindFile(sCurrentFile) : m_fileList.begin();
		// An end() anchor would make Next()'s folder-finished check
		// unreachable (iterTemp wraps to begin() first); see the same
		// guard in the constructor.
		if (m_bWrapAroundFolder && m_iterStart == m_fileList.end()) {
			m_iterStart = m_fileList.begin();
		}
	} else {
		VerifyFiles(); // maybe some of the files got deleted or moved
		m_iterStart = m_fileList.begin();
	}
	std::list<CFileDesc>::iterator itFound = FindFile(sCurrentFile);
	SetCurrentIter(itFound); // go again to current file; end() if it left the list (missing-file state, F-H02)
	if (itFound == m_fileList.end() && !m_fileList.empty() && bHaveAnchorDesc) {
		// The anchor file left the list while the folder still has
		// images: remember it (see SetSorting). When the anchor was the
		// recorded missing file itself there is no descriptor to capture
		// and the earlier record is kept.
		NoteMissingFile(anchorDesc);
	}
}

bool CFileList::CurrentFileExists() const {
	if (Current() != NULL) {
		return ::GetFileAttributes(Current()) != INVALID_FILE_ATTRIBUTES;
	}
	return false;
}

bool CFileList::DriveHasRecycleBin(LPCTSTR filePath) {
	TCHAR driveLetter[3];
	if (_tcslen(filePath) < 3) return false;
	driveLetter[0] = filePath[0];
	driveLetter[1] = filePath[1];
	driveLetter[2] = 0;

	if (driveLetter[0] == _T('\\') && driveLetter[1] == _T('\\')) return false; // remote drive, no recycle bin

	CString recycleBin = CString((LPCTSTR(driveLetter))) + _T("\\$Recycle.Bin\\");

	DWORD attributes = ::GetFileAttributes(recycleBin);
	if (attributes == INVALID_FILE_ATTRIBUTES) return false;
	if (attributes & FILE_ATTRIBUTE_DIRECTORY) return true; // this is a directory!

	return false; // this is not a directory!
}

bool CFileList::DeleteFile(LPCTSTR fileNameWithPath) const {
	if (fileNameWithPath != NULL) {
		// F-L16: a read-only file must not be silently moved to the Recycle
		// Bin: SHFileOperation below never checks the attribute and shows no
		// read-only prompt (device-verified). Same pattern as the rename
		// pre-check in CImageProcPanelCtl::RenameCurrentFile (O-06):
		// INVALID_FILE_ATTRIBUTES (0xFFFFFFFF) has every bit set, so check it
		// first; a missing file falls through to SHFileOperation, which fails
		// with a real error.
		DWORD nAttributes = ::GetFileAttributes(fileNameWithPath);
		if (nAttributes != INVALID_FILE_ATTRIBUTES && (nAttributes & FILE_ATTRIBUTE_READONLY)) {
			::MessageBox(NULL, CNLS::GetString(_T("The file is read-only!")), CNLS::GetString(_T("Can't delete file")), MB_OK | MB_ICONSTOP);
			return false;
		}
		// append a double null character (SHFileOperation wants a double-null-terminated
		// list). Use a dynamically sized buffer instead of a fixed MAX_PATH stack array so a
		// path longer than MAX_PATH cannot overflow the stack.
		size_t nLen = _tcslen(fileNameWithPath);
		TCHAR* fileName = (TCHAR*) malloc((nLen + 2) * sizeof(TCHAR));
		if (fileName == NULL) {
			return false;
		}
		memcpy(fileName, fileNameWithPath, (nLen + 1) * sizeof(TCHAR));
		fileName[nLen + 1] = 0;

		SHFILEOPSTRUCT fileOp{ 0 };
		fileOp.hwnd = NULL;
		fileOp.wFunc = FO_DELETE;
		fileOp.pFrom = fileName;
		fileOp.pTo = NULL;
		fileOp.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION;
		fileOp.hNameMappings = NULL;
		bool bSuccess = (::SHFileOperation(&fileOp) == 0 && !fileOp.fAnyOperationsAborted);
		free(fileName);
		if (bSuccess) {
			return true;
		}
	}
	return false;
}

void CFileList::FileHasRenamed(LPCTSTR sOldFileName, LPCTSTR sNewFileName) {
	if (_tcsicmp(sOldFileName, m_sInitialFile) == 0) {
		m_sInitialFile = sNewFileName;
	}
	std::list<CFileDesc>::iterator iter;
	for (iter = m_fileList.begin( ); iter != m_fileList.end( ); iter++ ) {
		if (_tcsicmp(sOldFileName, iter->GetName()) == 0) {
			iter->SetName(sNewFileName);
		}
	}
}

void CFileList::ModificationTimeChanged() {
	if (m_iter != m_fileList.end()) {
		LPCTSTR sName = m_iter->GetName();
		HANDLE hFile = ::CreateFile(sName, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		// P1-6: CreateFile returns INVALID_HANDLE_VALUE (-1), never NULL.
		if (hFile != INVALID_HANDLE_VALUE) {
			FILETIME lastModTime;
			if (::GetFileTime(hFile, NULL, NULL, &lastModTime)) {
				m_iter->SetModificationDate(lastModTime);
			}
			::CloseHandle(hFile);
		}
	}
}

CFileList* CFileList::Next() {
	m_nMarkedIndexShow = -1;
	if (m_iter == m_fileList.end() && m_fileList.size() > 0) {
		// The current file left the list (deleted or moved externally)
		// while the folder still has images: navigate on from its
		// insertion point instead of staying stuck on end(). Next lands
		// on the first file that sorts after the missing one.
		if (HasMissingFile() && CFileDesc::GetSorting() != Helpers::FS_Random) {
			std::list<CFileDesc>::iterator itIns = FindMissingInsertionPoint();
			if (itIns != m_fileList.end()) {
				SetCurrentIter(itIns);
				return this;
			}
			// The missing file sorts after all remaining files: stand on
			// the last file and let the normal advance below decide
			// (wrap to first file / next folder, or stay when wrapping
			// is off in loop-directory mode).
			if (!m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
				return this;
			}
			std::list<CFileDesc>::iterator itLast = m_fileList.end();
			--itLast;
			SetCurrentIter(itLast);
		} else {
			// No missing file recorded (or random order, which has no
			// insertion point): restart at the first file, like
			// NextInFolder() does when stepping from end().
			SetCurrentIter(m_fileList.begin());
			return this;
		}
	}
	if (m_fileList.size() > 0) {
		std::list<CFileDesc>::iterator iterTemp = m_iter;
		if (iterTemp == m_fileList.end())
			return this;
		iterTemp++;
		if (iterTemp == m_fileList.end()) {
			iterTemp = m_fileList.begin();
		}
		if (iterTemp == m_iterStart) {
			// we are finished with this folder
			if (!m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
				return this;
			}
			CFileList* pNextList = WrapToNextImage();
			if (pNextList == NULL) {
				// no next found, go to source of the prev->prev chain
				pNextList = this;
				while (pNextList->m_prev != NULL) pNextList = pNextList->m_prev;
				if (pNextList != this) {
					return m_bWrapAroundFolder ? GotoFirstShown() : this; // stop here, do not wrap around
				}
			}
			if (pNextList != this) {
				// leave current iterator on m_iterStart and return the new list
				return pNextList;
			}
		}
		NextInFolder();
	} else {
		// current filelist is empty, try to go to another folder
		CFileList* pNextList = WrapToNextImage();
		if (pNextList != NULL) {
			return pNextList;
		}
	}
	return this;
}

CFileList* CFileList::Prev() {
	m_nMarkedIndexShow = -1;
	if (m_iter == m_fileList.end() && m_fileList.size() > 0) {
		// Mirror of Next(): navigate on from the missing file's
		// insertion point. Prev lands on the last file that sorts
		// before the missing one.
		if (HasMissingFile() && CFileDesc::GetSorting() != Helpers::FS_Random) {
			std::list<CFileDesc>::iterator itIns = FindMissingInsertionPoint();
			if (itIns != m_fileList.begin()) {
				// The element before the insertion point is the last file
				// sorting before the missing one (or the last file when
				// the missing file sorts after all elements).
				std::list<CFileDesc>::iterator itPrev = itIns;
				--itPrev;
				SetCurrentIter(itPrev);
				return this;
			}
			// The missing file sorts before all remaining files: stand
			// on the first file and let the "at start" handling below
			// decide (wrap to last file / previous folder, or stay when
			// wrapping is off in loop-directory mode).
			if (!m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
				return this;
			}
			SetCurrentIter(m_fileList.begin());
		} else {
			// No missing file recorded (or random order): keep the
			// historical behaviour of stepping to the last file.
			m_iter--;
			m_nCurrentIndex = (int)m_fileList.size() - 1;
			return this;
		}
	}
	if (m_iter == m_iterStart) {
		if (sm_eMode == Helpers::NM_LoopDirectory) {
			if (!m_bWrapAroundFolder) {
				return this;
			}
			if (m_iter == m_fileList.begin()) {
				MoveIterToLast();
			} else {
				m_iter--;
				m_nCurrentIndex--;
			}
			return this;
		} else {
			return WrapToPrevImage();
		}
	}
	if (m_fileList.size() > 0) {
		if (m_iter == m_fileList.begin()) {
			m_iter = m_fileList.end();
			m_iter--;
			m_nCurrentIndex = (int)m_fileList.size() - 1;
		} else if (m_iter == m_fileList.end()) {
			m_iter--;
			m_nCurrentIndex = (int)m_fileList.size() - 1;
		} else {
			m_iter--;
			m_nCurrentIndex--;
		}
	}
	return this;
}

void CFileList::First() {
	m_nMarkedIndexShow = -1;
	m_iter = m_iterStart = m_fileList.begin();
	m_nCurrentIndex = m_fileList.empty() ? -1 : 0;
}

void CFileList::Last() {
	m_nMarkedIndexShow = -1;
	MoveIterToLast();
	m_iterStart = m_fileList.begin();
}

CFileList* CFileList::AwayFromCurrent() {
	LPCTSTR sCurrentFile = Current();
	CString sNextFile = PeekNextPrev(1, true, false);
	if (sCurrentFile == NULL || sNextFile.IsEmpty() || _tcscmp(sCurrentFile, sNextFile) == 0) {
		CFileList* pFileList = Prev();
		if (Current() != NULL && sCurrentFile != NULL && _tcscmp(sCurrentFile, Current()) == 0) {
			// not moved away, only one image
			m_iter = m_fileList.end();
			m_nCurrentIndex = -1;
		}
		return pFileList;
	} else {
		return Next();
	}
}

LPCTSTR CFileList::Current() const {
	if (m_iter != m_fileList.end()) {
		return m_iter->GetName();
	} else {
		return NULL;
	}
}

LPCTSTR CFileList::CurrentFileTitle() const {
	LPCTSTR sCurrent = Current();
	if (sCurrent != NULL) {
		LPCTSTR sTitle = _tcsrchr(sCurrent, _T('\\'));
		if (sTitle == NULL) sTitle = sCurrent; else sTitle++;
		return sTitle;
	} else {
		return NULL;
	}
}

LPCTSTR CFileList::CurrentDirectory() const {
	if (m_sDirectory.GetLength() > 0) {
		return m_sDirectory;
	} else {
		return NULL;
	}
}

// E10: (re)establish m_iter together with its cached index. Used where
// m_iter is (re)assigned from a FindFile() result; the walk is O(n) but
// these sites (construction, Reload, SetSorting) already walk the list,
// so the navigation hot path (Next/Prev/First/Last) stays O(1).
void CFileList::SetCurrentIter(std::list<CFileDesc>::iterator iter) {
	m_iter = iter;
	RecalcCurrentIndex();
}

void CFileList::RecalcCurrentIndex() {
	m_nCurrentIndex = -1;
	int i = 0;
	std::list<CFileDesc>::const_iterator iter;
	for (iter = m_fileList.begin( ); iter != m_fileList.end( ); iter++ ) {
		if (iter == m_iter) {
			m_nCurrentIndex = i;
			return;
		}
		i++;
	}
}

bool CFileList::HasMissingFile() const {
	return m_iter == m_fileList.end() && !m_fileList.empty() && !m_missingFile.GetName().IsEmpty();
}

LPCTSTR CFileList::MissingFileName() const {
	return HasMissingFile() ? (LPCTSTR)m_missingFile.GetName() : NULL;
}

LPCTSTR CFileList::MissingFileTitle() const {
	return HasMissingFile() ? m_missingFile.GetTitle() : NULL;
}

std::list<CFileDesc>::iterator CFileList::FindMissingInsertionPoint() {
	std::list<CFileDesc>::iterator iter;
	for (iter = m_fileList.begin(); iter != m_fileList.end(); ++iter) {
		if (m_missingFile < *iter) {
			return iter;
		}
	}
	return m_fileList.end();
}

int CFileList::CurrentIndex() const {
	// E10: cached index, maintained incrementally wherever m_iter moves
	// (NextInFolder/Prev/First/Last/MoveIterToLast/SetCurrentIter/
	// VerifyFiles). Callers only use this for the "[n/N]" display.
	return m_nCurrentIndex;
}

const FILETIME* CFileList::CurrentModificationTime() const {
	if (m_iter != m_fileList.end()) {
		return &(m_iter->GetLastModTime());
	} else {
		return NULL;
	}
}

CString CFileList::PeekNextPrev(int nIndex, bool bForward, bool bToggle) {
	if (bToggle) {
		return (m_nMarkedIndexShow == 0) ? m_sMarkedFile : m_sMarkedFileCurrent;
	}

	// F-L14: pure peek. The stepping state is a (list pointer, iterator)
	// pair; no member variable is written anywhere below. There is no
	// Next()/Prev(), no WrapToNextImage/WrapToPrevImage, no
	// TryCreateFileList, no SetCurrentIter/MoveIterToLast, no write to
	// m_next/m_prev/m_iter/m_nCurrentIndex/m_nMarkedIndexShow, and the
	// shared watcher is never touched. m_iterStart is a comparison anchor
	// only, never a return value. The old #64 save/restore block is gone:
	// with no Next()/Prev() call there is nothing to restore.
	typedef std::pair<const CFileList*, std::list<CFileDesc>::const_iterator> PeekPos;

	// Peek-local visited set, fresh per call, spelling-normalized keys
	// (NormalizeDirPathForVisited, same as FindFileRecursively). Seeded
	// with the current folder and every directory on the original m_prev
	// chain, so the chain check of TryCreateFileList is covered without
	// walking the chain on every crossing.
	std::set<CString> visitedDirs;
	visitedDirs.insert(NormalizeDirPathForVisited(m_sDirectory));
	for (const CFileList* pChain = m_prev; pChain != NULL; pChain = pChain->m_prev) {
		visitedDirs.insert(NormalizeDirPathForVisited(pChain->m_sDirectory));
	}

	// Temporary (unlinked) folder lists, created only by cross-folder
	// steps. Held in unique_ptrs and released after the result has been
	// copied out; never linked into m_next/m_prev (their m_prev stays
	// NULL, ctor :473).
	std::vector<std::unique_ptr<CFileList> > tempLists;

	// Throwaway watcher (NULL HWND) for the temporary lists, constructed
	// lazily on the first crossing and shared by all steps of this call:
	// at most one per peek call, never the shared m_directoryWatcher,
	// whose SetCurrentDirectory (:514) would switch the watched folder.
	// PostMessage(NULL, ...) from its thread is harmless
	// (DirectoryWatcher.cpp:214, :292). Cost: one thread start/stop per
	// cross-folder peek (ctor starts the thread, Terminate() waits up to
	// 1 s); peeks that stay inside the folder construct none.
	std::unique_ptr<CDirectoryWatcher> pTempWatcher;

	// First element that sorts after the missing file in display order,
	// or end() when the missing file sorts after all elements. Read-only
	// twin of FindMissingInsertionPoint(); only meaningful while the node
	// is in the missing-file state.
	auto findMissingInsertionPoint = [](const CFileList* pList) -> std::list<CFileDesc>::const_iterator {
		std::list<CFileDesc>::const_iterator iter;
		for (iter = pList->m_fileList.begin(); iter != pList->m_fileList.end(); ++iter) {
			if (pList->m_missingFile < *iter) {
				return iter;
			}
		}
		return pList->m_fileList.end();
	};

	// Last element of a non-empty list. Callers guarantee non-empty
	// (decrementing end() of an empty list would be undefined).
	auto lastIter = [](const CFileList* pList) -> std::list<CFileDesc>::const_iterator {
		std::list<CFileDesc>::const_iterator itLast = pList->m_fileList.end();
		--itLast;
		return itLast;
	};

	// One frame of the iterative twin of FindFileRecursively: an explicit
	// frame stack replaces the recursion, so the shared per-call context
	// (visitedDirs, tempLists) stays in the outer PeekNextPrev frame.
	struct PeekDfsFrame {
		CString sDir; // no trailing backslash
		CString sFindAfter; // "" = start immediately
		bool bSearchThisFolder;
		int nLevel;
		int nRecursion;
		bool bEntered;
		bool bStart;
		std::list<CString> children;
		std::list<CString>::iterator itChild;
	};

	// Build a temporary (unlinked) list for a folder, or NULL when the
	// folder is already visited, is on the crossing-from node's m_prev
	// chain (TryCreateFileList's chain check), or holds no images
	// (TryCreateFileList returns NULL for an empty folder). The candidate
	// is inserted into the visited set before construction. Same
	// construction arguments as TryCreateFileList except for the
	// throwaway watcher.
	auto createTempList = [&](const CString& sDirectory, int nLevel, const CFileList* pCrossingFrom) -> CFileList* {
		CString sNormDir = NormalizeDirPathForVisited(sDirectory);
		if (visitedDirs.find(sNormDir) != visitedDirs.end()) {
			return NULL;
		}
		for (const CFileList* pList = pCrossingFrom; pList != NULL; pList = pList->m_prev) {
			if (pList->m_sDirectory.CompareNoCase(sDirectory.Left(sDirectory.GetLength() - 1)) == 0) {
				return NULL;
			}
		}
		if (pTempWatcher.get() == NULL) {
			pTempWatcher.reset(new CDirectoryWatcher(NULL));
		}
		visitedDirs.insert(sNormDir);
		std::unique_ptr<CFileList> pTemp(new CFileList(sDirectory, *pTempWatcher,
			CFileDesc::GetSorting(), CFileDesc::IsSortedAscending(), pCrossingFrom->m_bWrapAroundFolder, nLevel));
		if (pTemp->m_fileList.empty()) {
			return NULL;
		}
		CFileList* pRaw = pTemp.get();
		tempLists.push_back(std::move(pTemp));
		return pRaw;
	};

	// Read-only twin of WrapToNextImage(): the linked m_next wins;
	// otherwise the mode decides. Returns NULL when there is no next
	// folder. Temporary lists are created through createTempList and are
	// never linked.
	auto crossToNextFolder = [&](const CFileList* pFrom) -> const CFileList* {
		if (pFrom->m_next != NULL) {
			return pFrom->m_next;
		}
		if (sm_eMode == Helpers::NM_LoopDirectory) {
			return NULL;
		} else if (sm_eMode == Helpers::NM_LoopSameDirectoryLevel) {
			int nPos = pFrom->m_sDirectory.ReverseFind(_T('\\'));
			if (nPos <= 0) {
				return NULL; // root dir - no siblings
			}
			CString sNextDirRoot = pFrom->m_sDirectory.Left(nPos);
			CString sThisDirTitle = pFrom->m_sDirectory.Right(pFrom->m_sDirectory.GetLength() - nPos - 1);
			// collect all sibling folders
			CFindFile fileFind;
			std::list<CString> dirList;
			if (fileFind.FindFile(sNextDirRoot + _T("\\*"))) {
				if (IsTraversableDirectory(fileFind)) {
					dirList.push_back(fileFind.GetFileName());
				}
				while (fileFind.FindNextFile()) {
					if (IsTraversableDirectory(fileFind)) {
						dirList.push_back(fileFind.GetFileName());
					}
				}
			}
			if (dirList.size() == 0) {
				return NULL; // no sibling folders
			}
			dirList.sort(CompareDirNames); // F-L07: same rules as file sort

			// now find the current folder and take the next in list
			// to handle the wrap around, two iterations are needed (in case the current folder is the last in the list)
			std::list<CString>::iterator iter;
			bool bFound = false;
			for (int nStep = 0; nStep < 2; nStep++) {
				for (iter = dirList.begin(); iter != dirList.end(); ++iter) {
					if (iter->CompareNoCase(sThisDirTitle) == 0) {
						bFound = true;
					} else if (bFound) {
						CFileList* pNewList = createTempList(sNextDirRoot + _T('\\') + *iter + _T('\\'), 0, pFrom);
						if (pNewList != NULL) {
							return pNewList;
						}
					}
				}
			}
			return NULL;
		} else if (sm_eMode == Helpers::NM_LoopSubDirectories) {
			// Fresh visited set for this traversal, exactly like
			// WrapToNextImage's (FindFileRecursively threads it through
			// the recursion and the backtrack). It must start empty: the
			// per-call set is seeded with the current folder and the
			// m_prev chain, so using it for the frame-entry check would
			// reject the starting folder and every backtracked-to parent
			// (see hidden_files/rw3-truth-table.md, section 10). The
			// chain/cycle protection for materialized candidates lives in
			// createTempList's per-call set check instead.
			std::set<CString> visitedTraversal;
			std::vector<PeekDfsFrame> stack;
			PeekDfsFrame first;
			first.sDir = pFrom->m_sDirectory;
			first.sFindAfter = _T("");
			first.bSearchThisFolder = false;
			first.nLevel = pFrom->m_nLevel;
			first.nRecursion = 0;
			first.bEntered = false;
			first.bStart = false;
			stack.push_back(first);
			while (!stack.empty()) {
				PeekDfsFrame& fr = stack.back();
				if (!fr.bEntered) {
					fr.bEntered = true;
					CString sNormDir = NormalizeDirPathForVisited(fr.sDir);
					if (visitedTraversal.find(sNormDir) != visitedTraversal.end()) {
						stack.pop_back();
						continue;
					}
					visitedTraversal.insert(sNormDir);
					if (fr.bSearchThisFolder) {
						CFileList* pNewList = createTempList(fr.sDir + _T("\\"), fr.nLevel, pFrom);
						if (pNewList != NULL) {
							return pNewList;
						}
					}
					// create a list of all child directories
					CFindFile fileFind;
					if (fileFind.FindFile(fr.sDir + _T("\\*"))) {
						if (IsTraversableDirectory(fileFind)) {
							fr.children.push_back(fileFind.GetFileName());
						}
						while (fileFind.FindNextFile()) {
							if (IsTraversableDirectory(fileFind)) {
								fr.children.push_back(fileFind.GetFileName());
							}
						}
					}
					if (fr.children.size() > 0) {
						fr.children.sort(CompareDirNames); // F-L07: same rules as file sort
					}
					fr.itChild = fr.children.begin();
					fr.bStart = (fr.sFindAfter.GetLength() == 0);
				}
				bool bDescended = false;
				while (fr.itChild != fr.children.end()) {
					CString sChild = *fr.itChild;
					++fr.itChild;
					if (fr.bStart) {
						PeekDfsFrame child;
						child.sDir = fr.sDir + _T("\\") + sChild;
						child.sFindAfter = _T("");
						child.bSearchThisFolder = true;
						child.nLevel = fr.nLevel + 1;
						child.nRecursion = fr.nRecursion + 1;
						child.bEntered = false;
						child.bStart = false;
						stack.push_back(child);
						bDescended = true;
						break;
					}
					if (sChild.CompareNoCase(fr.sFindAfter) == 0) {
						fr.bStart = true;
					}
				}
				if (bDescended) {
					continue;
				}
				// This frame is exhausted: its return value is NULL to
				// its caller, unless it backtracks (nLevel > 0 and
				// nRecursion == 0), in which case the backtrack call's
				// result is the result.
				int nLevel = fr.nLevel;
				int nRecursion = fr.nRecursion;
				CString sDir = fr.sDir;
				stack.pop_back();
				if (nLevel == 0) {
					continue;
				}
				if (nRecursion > 0) {
					continue; // this branch is not containing any images
				}
				// backtrack
				int nPos = sDir.ReverseFind(_T('\\'));
				CString sParentDir = (nPos > 0) ? sDir.Left(nPos) : _T("");
				CString sThisDir = sDir.Right(sDir.GetLength() - nPos - 1);
				PeekDfsFrame backtrack;
				backtrack.sDir = sParentDir;
				backtrack.sFindAfter = sThisDir;
				backtrack.bSearchThisFolder = false;
				backtrack.nLevel = nLevel - 1;
				backtrack.nRecursion = max(0, nRecursion - 1);
				backtrack.bEntered = false;
				backtrack.bStart = false;
				stack.push_back(backtrack);
			}
			return NULL;
		}
		return NULL;
	};

	// One backward step, a read-only twin of Prev().
	auto stepBackward = [&](const CFileList* pList, std::list<CFileDesc>::const_iterator itCurrent) -> PeekPos {
		if (itCurrent == pList->m_fileList.end() && !pList->m_fileList.empty()) {
			// Mirror of Next()'s missing-file handling: navigate on from
			// the missing file's insertion point.
			if (!pList->m_missingFile.GetName().IsEmpty() && CFileDesc::GetSorting() != Helpers::FS_Random) {
				std::list<CFileDesc>::const_iterator itIns = findMissingInsertionPoint(pList);
				if (itIns != pList->m_fileList.begin()) {
					// The element before the insertion point is the last
					// file sorting before the missing one (or the last
					// file when the missing file sorts after all elements).
					std::list<CFileDesc>::const_iterator itPrev = itIns;
					--itPrev;
					return PeekPos(pList, itPrev);
				}
				// The missing file sorts before all remaining files:
				// stand on the first file and let the "at start"
				// handling below decide.
				if (!pList->m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
					return PeekPos(pList, itCurrent);
				}
				itCurrent = pList->m_fileList.begin();
			} else {
				// No missing file recorded (or random order): keep the
				// historical behaviour of stepping to the last file.
				return PeekPos(pList, lastIter(pList));
			}
		}
		if (itCurrent == pList->m_iterStart) {
			if (sm_eMode == Helpers::NM_LoopDirectory) {
				if (!pList->m_bWrapAroundFolder) {
					return PeekPos(pList, itCurrent);
				}
				if (itCurrent == pList->m_fileList.begin()) {
					// MoveIterToLast(): on an empty list the iterator
					// stays at end().
					if (pList->m_fileList.empty()) {
						return PeekPos(pList, itCurrent);
					}
					return PeekPos(pList, lastIter(pList));
				} else {
					std::list<CFileDesc>::const_iterator itPrev = itCurrent;
					--itPrev;
					return PeekPos(pList, itPrev);
				}
			} else {
				// WrapToPrevImage(): only the linked m_prev or this,
				// never a new folder.
				if (pList->m_prev != NULL) {
					return PeekPos(pList->m_prev, pList->m_prev->m_iter);
				}
				return PeekPos(pList, itCurrent);
			}
		}
		if (!pList->m_fileList.empty()) {
			if (itCurrent == pList->m_fileList.begin()) {
				return PeekPos(pList, lastIter(pList));
			} else if (itCurrent == pList->m_fileList.end()) {
				return PeekPos(pList, lastIter(pList));
			} else {
				std::list<CFileDesc>::const_iterator itPrev = itCurrent;
				--itPrev;
				return PeekPos(pList, itPrev);
			}
		}
		return PeekPos(pList, itCurrent);
	};

	// Read-only twin of GotoFirstShown(): from the given position, step
	// backward per Prev() semantics until a step no longer moves or
	// returns to the starting file. The walk ends on the chain head's
	// anchor file (its m_iterStart).
	auto gotoFirstShown = [&](const CFileList* pList, std::list<CFileDesc>::const_iterator itCurrent) -> PeekPos {
		if (sm_eMode == Helpers::NM_LoopDirectory) {
			return PeekPos(pList, itCurrent);
		}
		CString sFirstFile;
		if (itCurrent != pList->m_fileList.end()) {
			sFirstFile = itCurrent->GetName();
		}
		const CFileList* pThis = pList;
		std::list<CFileDesc>::const_iterator itThis = itCurrent;
		for (;;) {
			CString sThisFile;
			if (itThis != pThis->m_fileList.end()) {
				sThisFile = itThis->GetName();
			}
			PeekPos stepped = stepBackward(pThis, itThis);
			pThis = stepped.first;
			itThis = stepped.second;
			CString sPrevFile;
			if (itThis != pThis->m_fileList.end()) {
				sPrevFile = itThis->GetName();
			}
			if (sThisFile.IsEmpty() || sPrevFile.IsEmpty() || sFirstFile.IsEmpty() ||
				sThisFile == sPrevFile || sPrevFile == sFirstFile) {
				break;
			}
		}
		return PeekPos(pThis, itThis);
	};

	// One forward step, a read-only twin of Next().
	auto stepForward = [&](const CFileList* pList, std::list<CFileDesc>::const_iterator itCurrent) -> PeekPos {
		if (itCurrent == pList->m_fileList.end() && !pList->m_fileList.empty()) {
			// The current file left the list (deleted or moved
			// externally): navigate on from its insertion point.
			if (!pList->m_missingFile.GetName().IsEmpty() && CFileDesc::GetSorting() != Helpers::FS_Random) {
				std::list<CFileDesc>::const_iterator itIns = findMissingInsertionPoint(pList);
				if (itIns != pList->m_fileList.end()) {
					return PeekPos(pList, itIns);
				}
				// The missing file sorts after all remaining files:
				// stand on the last file and let the normal advance
				// below decide.
				if (!pList->m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
					return PeekPos(pList, itCurrent);
				}
				itCurrent = lastIter(pList);
			} else {
				// No missing file recorded (or random order): restart at
				// the first file, like NextInFolder() does when stepping
				// from end().
				return PeekPos(pList, pList->m_fileList.begin());
			}
		}
		if (!pList->m_fileList.empty()) {
			std::list<CFileDesc>::const_iterator iterTemp = itCurrent;
			if (iterTemp == pList->m_fileList.end()) {
				return PeekPos(pList, itCurrent);
			}
			++iterTemp;
			if (iterTemp == pList->m_fileList.end()) {
				iterTemp = pList->m_fileList.begin();
			}
			if (iterTemp == pList->m_iterStart) {
				// We are finished with this folder.
				if (!pList->m_bWrapAroundFolder && sm_eMode == Helpers::NM_LoopDirectory) {
					return PeekPos(pList, itCurrent);
				}
				const CFileList* pNextList = crossToNextFolder(pList);
				if (pNextList == NULL) {
					// No next found, go to the head of the m_prev chain.
					const CFileList* pHead = pList;
					while (pHead->m_prev != NULL) {
						pHead = pHead->m_prev;
					}
					if (pHead != pList) {
						if (pList->m_bWrapAroundFolder) {
							return gotoFirstShown(pList, itCurrent);
						}
						return PeekPos(pList, itCurrent); // stop here, do not wrap around
					}
				} else {
					// Leave the current iterator on m_iterStart and
					// return the new list.
					return PeekPos(pNextList, pNextList->m_iter);
				}
			}
			// NextInFolder(): one step forward, wrapping to begin().
			return PeekPos(pList, iterTemp);
		} else {
			// Current file list is empty, try to go to another folder.
			const CFileList* pNextList = crossToNextFolder(pList);
			if (pNextList != NULL) {
				return PeekPos(pNextList, pNextList->m_iter);
			}
		}
		return PeekPos(pList, itCurrent);
	};

	// Step nIndex times from the current (this, m_iter) pair; nIndex == 0
	// returns Current() directly.
	const CFileList* pCurrentList = this;
	std::list<CFileDesc>::const_iterator itCurrent = m_iter;
	for (int i = 0; i < nIndex; i++) {
		PeekPos stepped = bForward ? stepForward(pCurrentList, itCurrent)
			: stepBackward(pCurrentList, itCurrent);
		pCurrentList = stepped.first;
		itCurrent = stepped.second;
	}

	// Copy out first: the name is copied into caller-owned storage while
	// the temporary lists are still alive, then the temporaries (and the
	// throwaway watcher) are released as this frame unwinds (unless
	// Terminate() failed, in which case the watcher is deliberately
	// leaked; see below), and only then is the copy returned by value.
	// Deletion always happens after the copy; no branch deletes before reading.
	CString sResult;
	if (itCurrent != pCurrentList->m_fileList.end()) {
		sResult = itCurrent->GetName();
	}
	// R2-P3-10: if the throwaway watcher's worker is stuck, Terminate() fails;
	// leak the watcher deliberately rather than freeing memory the worker may
	// still touch (same fail-safe as the main watcher in MainDlg.cpp:313-320
	// and the image-load thread's skip-the-release on Terminate() timeout).
	// Terminate() is idempotent: a true result here makes the destructor's
	// second call a no-op (m_hThread is NULL).
	if (pTempWatcher.get() != NULL && !pTempWatcher->Terminate()) {
		pTempWatcher.release(); // deliberate leak: the worker still holds `this`
	}
	return sResult;
}

void CFileList::SetSorting(Helpers::ESorting eSorting, bool sortAscending) {
	// Anchor: the current file, or the recorded missing file when
	// already in the missing-file state (so a file that came back
	// externally is found again instead of staying missing).
	CString sThisFile = (m_iter != m_fileList.end()) ? m_iter->GetName() : (HasMissingFile() ? m_missingFile.GetName() : "");
	// Capture the current file's descriptor before the list is rebuilt:
	// if the file left the folder, its sort keys (name, dates, size)
	// are the anchor for the missing-file insertion point.
	CFileDesc currentDesc;
	bool bHaveCurrentDesc = false;
	if (m_iter != m_fileList.end()) {
		currentDesc = *m_iter;
		bHaveCurrentDesc = true;
	}
	CFileDesc::SetSorting(eSorting, sortAscending);
	// P2: every sort-key press re-enumerates the folder, like Reload():
	// files deleted externally drop out of the list (if it is the
	// current file, FindFile below returns end() and the missing-file
	// state is shown), and files added externally show up. Costs one directory
	// scan per sort-key press, the same as pressing Ctrl+R. Unconditional
	// on purpose: pressing N while the sort is already FileName+ascending
	// must still refresh, or a deleted current file would stay on screen.
	if (!m_bIsSlideShowList) FindFiles(); else VerifyFiles();
	m_fileList.sort();
	// F-H02: FindFile returns end() when the current file left the list,
	// keeping the missing-file state instead of silently jumping to the
	// first image; m_iterStart follows m_iter in wrap mode (re-anchored at
	// begin() below when m_iter is end()).
	std::list<CFileDesc>::iterator itFound = FindFile(sThisFile);
	SetCurrentIter(itFound);
	if (itFound == m_fileList.end() && !m_fileList.empty() && bHaveCurrentDesc) {
		// The current file left the list while the folder still has
		// images: remember it, so the empty state can name it and
		// Next/Prev can navigate on from its insertion point. (When
		// already in the missing-file state the earlier record is kept:
		// the anchor above is the missing file itself.)
		NoteMissingFile(currentDesc);
	}
	m_iterStart = m_bWrapAroundFolder ? m_iter : m_fileList.begin();
	// An end() anchor would make Next()'s folder-finished check
	// unreachable; anchor a missing current file at begin().
	if (m_bWrapAroundFolder && m_iterStart == m_fileList.end()) {
		m_iterStart = m_fileList.begin();
	}
}

Helpers::ESorting CFileList::GetSorting() const {
	return CFileDesc::GetSorting();
}

bool CFileList::IsSortedAscending() const {
	return CFileDesc::IsSortedAscending();
}

void CFileList::SetNavigationMode(Helpers::ENavigationMode eMode) {
	if (m_bIsSlideShowList) {
		return;
	}

	sm_eMode = eMode;
	DeleteHistory();
	m_nLevel = 0;
	m_iterStart = m_bWrapAroundFolder ? m_iter : m_fileList.begin();
	// F-H02: an end() anchor would make Next()'s folder-finished check
	// unreachable; anchor a missing current file at begin().
	if (m_bWrapAroundFolder && m_iterStart == m_fileList.end()) {
		m_iterStart = m_fileList.begin();
	}
}

void CFileList::MarkCurrentFile() {
	LPCTSTR sCurrent = Current();
	if (::GetFileAttributes(sCurrent) != INVALID_FILE_ATTRIBUTES) {
		m_sMarkedFile = CString(sCurrent);
		m_sMarkedFileCurrent = _T("");
		m_nMarkedIndexShow = -1;
	}
}

bool CFileList::FileMarkedForToggle() {
	return !m_sMarkedFile.IsEmpty();
}

void CFileList::ToggleBetweenMarkedAndCurrentFile() {
	if (m_nMarkedIndexShow == -1) {
		m_nMarkedIndexShow = 0;
	}
	LPCTSTR sNewFile = (m_nMarkedIndexShow == 0) ? m_sMarkedFile : m_sMarkedFileCurrent;
	if (sNewFile[0] == 0) {
		return;
	}
	if (m_nMarkedIndexShow == 0) {
		m_sMarkedFileCurrent = Current();
	}

	m_sInitialFile = sNewFile;
	int nPos = m_sInitialFile.ReverseFind(_T('\\'));
	m_sDirectory = (nPos > 0) ? m_sInitialFile.Left(nPos) : _T(""); // the backslash is stripped away!

	DeleteHistory();
	Reload(m_sInitialFile);

	m_nMarkedIndexShow = (m_nMarkedIndexShow + 1) & 1;
}

bool CFileList::CanOpenCurrentFileForReading() const
{
	LPCTSTR sCurrentFile = Current();
	if (sCurrentFile != NULL && sCurrentFile[0] != 0) {
		HANDLE hFile = ::CreateFile(Current(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
		// P1-6: INVALID_HANDLE_VALUE, not NULL (see ModificationTimeChanged).
		if (hFile != INVALID_HANDLE_VALUE) {
			::CloseHandle(hFile);
			return true;
		}
	}
	return false;
}

void CFileList::DeleteHistory(bool onlyForward) {
	// delete the chain of CFileLists forward and backward and only leave the current node alive
	CFileList* pFileList = this->m_next;
	while (pFileList != NULL && pFileList->m_prev != NULL) {
		CFileList* thisList = pFileList;
		pFileList = pFileList->m_next;
		thisList->m_bDeleteHistory = false; // prevent multiple delete
		delete thisList;
	}
	if (!onlyForward) {
		pFileList = this->m_prev;
		while (pFileList != NULL) {
			CFileList* thisList = pFileList;
			pFileList = pFileList->m_prev;
			thisList->m_bDeleteHistory = false;  // prevent multiple delete
			delete thisList;
		}
		m_prev = NULL;
	}
	m_next = NULL;
	
}

///////////////////////////////////////////////////////////////////////////////////
// Private
///////////////////////////////////////////////////////////////////////////////////

void CFileList::MoveIterToLast() {
	// From end() (e.g. Last() in the missing-file state) the loop below
	// would not run and would leave the iterator at end(); restart from
	// the first file instead.
	if (m_iter == m_fileList.end() && !m_fileList.empty()) {
		m_iter = m_fileList.begin();
	}
	std::list<CFileDesc>::iterator lastIter = m_iter;
	while (m_iter != m_fileList.end()) {
		lastIter = m_iter;
		m_iter++;
	}
	m_iter = lastIter;
	m_nCurrentIndex = (m_iter == m_fileList.end()) ? -1 : (int)m_fileList.size() - 1;
}

// L-D04: compare a caller-supplied name with a CFileDesc path.
// CFindFile::GetFilePath() always writes backslashes, while a command line
// or a slide show list may use forward slashes; letter case may differ too.
// The fast path allocates nothing, which matters for large folder lists.
static bool IsSameFilePath(const CString& sName, LPCTSTR sEntry) {
	if (_tcsicmp(sName, sEntry) == 0) {
		return true;
	}
	if (sName.Find(_T('/')) < 0 && _tcschr(sEntry, _T('/')) == NULL) {
		return false;
	}
	CString sA(sName), sB(sEntry);
	sA.Replace(_T('/'), _T('\\'));
	sB.Replace(_T('/'), _T('\\'));
	return _tcsicmp(sA, sB) == 0;
}

std::list<CFileDesc>::iterator CFileList::FindFile(const CString& sName) {
	int nStart = max(sName.ReverseFind(_T('\\')), sName.ReverseFind(_T('/'))) + 1;
	if (nStart == sName.GetLength()) {
		return m_fileList.end(); // a directory path (trailing separator) is never an entry
	}
	// L-D04: a slide show list may hold two files with the same title in
	// different folders (C:\A\p.jpg and C:\B\p.jpg). Matching only the
	// title anchored Reload()/SetSorting() on the first match, so the viewer
	// silently jumped to the wrong image. The full path is unique, and all
	// callers pass the very path CFileDesc stores (GetName()), so the strings
	// are spelled the same way (up to case and slash direction).
	std::list<CFileDesc>::iterator iter;
	for (iter = m_fileList.begin(); iter != m_fileList.end(); ++iter) {
		if (IsSameFilePath(sName, iter->GetName())) {
			return iter;
		}
	}
	// A bare file name has no directory to disambiguate with: keep the old
	// title-only lookup. A path-qualified name that matched nothing is
	// genuinely absent; guessing by title here would re-introduce L-D04 and
	// would hide the F-H02 empty state when the current file was deleted
	// while a same-named file remains in another folder.
	if (nStart == 0) {
		for (iter = m_fileList.begin(); iter != m_fileList.end(); ++iter) {
			if (_tcsicmp(sName, iter->GetTitle()) == 0) {
				return iter;
			}
		}
	}
	return m_fileList.end(); // F-H02: each caller handles not-found explicitly
}

CFileList* CFileList::WrapToNextImage() {
	if (m_next != NULL) {
		assert(sm_eMode != Helpers::NM_LoopDirectory);
		return m_next;
	}

	if (sm_eMode == Helpers::NM_LoopDirectory) {
		return NULL;
	} else if (sm_eMode == Helpers::NM_LoopSameDirectoryLevel) {
		int nPos = m_sDirectory.ReverseFind(_T('\\'));
		if (nPos <= 0) {
			return NULL; // root dir - no siblings
		}
		CString sNextDirRoot = m_sDirectory.Left(nPos);
		CString sThisDirTitle = m_sDirectory.Right(m_sDirectory.GetLength() - nPos - 1);
		// collect all sibling folders
		CFindFile fileFind;
		std::list<CString> dirList;
		if (fileFind.FindFile(sNextDirRoot + "\\*")) {
			if (IsTraversableDirectory(fileFind)) {
				dirList.push_back(fileFind.GetFileName());
			}
			while (fileFind.FindNextFile()) {
				if (IsTraversableDirectory(fileFind)) {
					dirList.push_back(fileFind.GetFileName());
				}
			}
		}
		if (dirList.size() == 0) {
			return NULL; // no sibling folders
		}
		dirList.sort(CompareDirNames); // F-L07: same rules as file sort

		// now find the current folder and take the next in list
		// to handle the wrap around, two iterations are needed (in case the current folder is the last in the list)
		std::list<CString>::iterator iter;
		bool bFound = false;
		for (int nStep = 0; nStep < 2; nStep++) {
			for (iter = dirList.begin( ); iter != dirList.end( ); iter++ ) {
				if (iter->CompareNoCase(sThisDirTitle) == 0) {
					bFound = true;
				} else if (bFound) {
					CFileList* pNewList = TryCreateFileList(sNextDirRoot + '\\' + *iter + '\\', 0);
					if (pNewList != NULL) {
						return pNewList;
					}
				}
			}
		}
	} else if (sm_eMode == Helpers::NM_LoopSubDirectories) {
		// F-M10: fresh visited set for this traversal; FindFileRecursively
		// threads it through the recursion and the backtrack.
		std::set<CString> visitedDirs;
		CFileList* pFileList = FindFileRecursively(m_sDirectory, _T(""), false, m_nLevel, 0, visitedDirs);
		return pFileList;
	}
	return NULL;
}

CFileList* CFileList::FindFileRecursively (const CString& sDirectory, const CString& sFindAfter,
										   bool bSearchThisFolder, int nLevel, int nRecursion, std::set<CString>& visitedDirs) {
	// F-M10: traversal-lifetime visited set (spelling-normalized keys).
	// A directory already searched in this traversal is skipped, so each
	// directory's child list runs at most once and the walk cannot revisit
	// a directory reached twice under different spellings. Each directory
	// is inserted on entry, including the backtracked-to parent, which is
	// only ever entered once per traversal (the backtrack strictly ascends).
	// Residual: this spelling-only key does NOT by itself stop a junction
	// pointing back at an ancestor -- each level down through the junction
	// adds the junction name, so the path spells differently at every level
	// and never repeats. Junction cycles are currently prevented one level
	// up instead: IsTraversableDirectory excludes reparse points other than genuine volume mount points
	// at both enumeration points, so a junction is never entered as a traversal
	// step. Only a final-path key would stop such a cycle if a junction were
	// ever entered (fail-open attribute read, or a future enumeration path
	// without the reparse filter); GetFinalPathNameByHandle was evaluated
	// and not used for that key: the project targets XP (WINVER / _WIN32_WINNT
	// 0x0501, stdafx.h), where the API is not declared, and resolving every
	// visited directory would cost a handle open per directory with failure
	// modes on network drives and permission-denied directories. See also the
	// known-issues file. The m_prev chain check in TryCreateFileList is kept
	// untouched as the last defence against the m_next list forming a cycle.
	CString sNormDir = NormalizeDirPathForVisited(sDirectory);
	if (visitedDirs.find(sNormDir) != visitedDirs.end()) {
		return NULL;
	}
	visitedDirs.insert(sNormDir);
	if (bSearchThisFolder) {
		CFileList* pFileList = TryCreateFileList(sDirectory + "\\", nLevel);
		if (pFileList != NULL) {
			return pFileList;
		}
	}
	// create a list of all child directories
	CFindFile fileFind;
	std::list<CString> dirList;
	if (fileFind.FindFile(sDirectory + "\\*")) {
		if (IsTraversableDirectory(fileFind)) {
			dirList.push_back(fileFind.GetFileName());
		}
		while (fileFind.FindNextFile()) {
			if (IsTraversableDirectory(fileFind)) {
				dirList.push_back(fileFind.GetFileName());
			}
		}
	}

	if (dirList.size() > 0) {
		dirList.sort(CompareDirNames); // F-L07: same rules as file sort

		bool bStart = sFindAfter.GetLength() == 0;
		std::list<CString>::iterator iter;
		for (iter = dirList.begin( ); iter != dirList.end( ); iter++ ) {
			if (bStart) {
				CFileList* pFileList = FindFileRecursively(sDirectory + "\\" + *iter, _T(""), true, nLevel+1, nRecursion+1, visitedDirs);
				if (pFileList != NULL) {
					return pFileList;
				}
			}
			if (iter->CompareNoCase(sFindAfter) == 0) {
				bStart = true;
			}
		}
	}

	// terminate recursion if on start level
	if (nLevel == 0) {
		return NULL;
	}

	if (nRecursion > 0) {
		return NULL; // this branch is not containing any images
	} else {
		// backtrack
		int nPos = sDirectory.ReverseFind(_T('\\'));
		CString sParentDir = (nPos > 0) ? sDirectory.Left(nPos) : _T("");
		CString sThisDir = sDirectory.Right(sDirectory.GetLength() - nPos - 1);
		return FindFileRecursively(sParentDir, sThisDir, false, nLevel - 1, max(0, nRecursion - 1), visitedDirs);
	}
}

CFileList* CFileList::WrapToPrevImage() {
	// This is much easier than going to next image as we never go back to new unknown folders
	if (m_prev != NULL) {
		return m_prev;
	}
	return this;
}

void CFileList::NextInFolder() {
	if (m_fileList.size() > 0) {
		if (m_iter == m_fileList.end()) {
			// Not reachable via Next(), which returns early on end(),
			// but stepping from end() would be undefined; restart at
			// the first file instead.
			m_iter = m_fileList.begin();
			m_nCurrentIndex = 0;
		} else {
			m_iter++;
			if (m_iter == m_fileList.end()) {
				m_iter = m_fileList.begin();
				m_nCurrentIndex = 0;
			} else {
				m_nCurrentIndex++;
			}
		}
	}
}

CFileList* CFileList::GotoFirstShown() {
	if (sm_eMode == Helpers::NM_LoopDirectory)
		return this;

	LPCTSTR thisFile, prevFile;
	LPCTSTR firstFile = Current();
	CFileList* pThis = this;
	do {
		thisFile = pThis->Current();
		CFileList* pPrev = pThis->Prev();
		pThis = pPrev;
		prevFile = pThis->Current();
	} while (thisFile != NULL && prevFile != NULL && firstFile != NULL && _tcscmp(thisFile, prevFile) != 0 && _tcscmp(prevFile, firstFile) != 0);

	return pThis;
}

CFileList* CFileList::TryCreateFileList(const CString& directory, int nNewLevel) {
	// Check if we already had this directory in the loop, do not create a new loop
	CFileList* pList = this;
	while (pList != NULL) {
		if (pList->m_sDirectory.CompareNoCase(directory.Left(directory.GetLength() - 1)) == 0) {
			return NULL;
		}
		pList = pList->m_prev;
	}

	CFileList* pNewList = new CFileList(directory, m_directoryWatcher, CFileDesc::GetSorting(), CFileDesc::IsSortedAscending(), m_bWrapAroundFolder, nNewLevel);
	if (pNewList->m_fileList.size() > 0) {
		pNewList->m_prev = this;
		m_next = pNewList;
		return pNewList;
	} else {
		delete pNewList;
		return NULL;
	}
}

// F-L09: minimal inline content sniff for files without an extension
// (or with a trailing dot). Reads the first 48 bytes and compares them
// against the same magics as the static GetImageFormat sniffer in
// ImageLoadThread.cpp (BMP, JPEG, PNG, GIF, WebP, JXL, ftyp, QOI, PSD,
// WMF, JP2, EXR, PPM/PBM/PAM, DDS, TIFF, ICO/CUR, EMF), with one
// deliberate difference: the ftyp branch only accepts image brands
// (avi/hei/hev/crx). The reference sniffer's first ftyp branch does the
// same brand check, but its post-extension fallback also accepts any
// other ftyp brand as AVIF; there is no extension to fall back on here,
// so an unspecified brand (e.g. isom MP4) stays unlisted. The
// TIFF/ICO/CUR/EMF magics are checked directly here, while the reference
// sniffer checks them only after the extension fallback - same outcome
// for an extensionless file.
// The sniffer is deliberately NOT shared: F-L30 fixes call sites only
// (plan section 5, Q8), so the two magic tables must be kept in sync
// by hand. Formats with no magic (TGA, SVG, HDR) are not recognised
// here, same as in the sniffer. Only files with no usable extension
// reach this; a sniff miss still skips the file, so .gitignore and
// extensionless text files stay unlisted.
static bool SniffImageFileWithoutExtension(LPCTSTR sFilePath) {
	FILE* fptr;
	if ((fptr = _tfopen(sFilePath, _T("rb"))) == NULL) {
		return false;
	}
	unsigned char header[48] = { 0 };
	int nSize = (int)fread(header, 1, 48, fptr);
	fclose(fptr);
	if (nSize < 2) {
		return false;
	}
	if (header[0] == 0x42 && header[1] == 0x4d) {
		return true; // BMP
	} else if (header[0] == 0xff && header[1] == 0xd8) {
		return true; // JPEG
	} else if (nSize >= 8 && header[0] == 0x89 && header[1] == 'P' && header[2] == 'N' && header[3] == 'G' &&
		header[4] == 0x0d && header[5] == 0x0a && header[6] == 0x1a && header[7] == 0x0a) {
		return true; // PNG
	} else if (nSize >= 6 && header[0] == 'G' && header[1] == 'I' && header[2] == 'F' && header[3] == '8' &&
		(header[4] == '7' || header[4] == '9') && header[5] == 'a') {
		return true; // GIF
	} else if (nSize >= 12 && header[0] == 'R' && header[1] == 'I' && header[2] == 'F' && header[3] == 'F' &&
		header[8] == 'W' && header[9] == 'E' && header[10] == 'B' && header[11] == 'P') {
		return true; // WebP
	} else if ((header[0] == 0xff && header[1] == 0x0a) ||
		(nSize >= 12 && memcmp(header, "\x00\x00\x00\x0cJXL\x20\x0d\x0a\x87\x0a", 12) == 0)) {
		return true; // JXL
	} else if (nSize >= 12 && !memcmp(header + 4, "ftyp", 4) &&
		(!memcmp(header + 8, "avi", 3) || !memcmp(header + 8, "hei", 3) ||
		!memcmp(header + 8, "hev", 3) || !memcmp(header + 8, "crx ", 4))) {
		return true; // AVIF / HEIF / CR3 (image brands only: avi, hei, hev, crx)
	} else if (nSize >= 4 && !memcmp(header, "qoif", 4)) {
		return true; // QOI
	} else if (nSize >= 4 && !memcmp(header, "8BPS", 4)) {
		return true; // PSD
	} else if (nSize >= 4 && header[0] == 0xd7 && header[1] == 0xcd && header[2] == 0xc6 && header[3] == 0x9a) {
		return true; // WMF
	} else if ((nSize >= 12 && header[0] == 0x00 && header[1] == 0x00 && header[2] == 0x00 && header[3] == 0x0c &&
		header[4] == 0x6a && header[5] == 0x50 && header[6] == 0x20 && header[7] == 0x20) ||
		(nSize >= 4 && header[0] == 0xff && header[1] == 0x4f && header[2] == 0xff && header[3] == 0x51)) {
		return true; // JP2
	} else if (nSize >= 4 && header[0] == 0x76 && header[1] == 0x2f && header[2] == 0x31 && header[3] == 0x01) {
		return true; // EXR
	} else if (nSize >= 2 && header[0] == 'P' && (header[1] == '5' || header[1] == '6')) {
		return true; // PPM
	} else if (nSize >= 2 && header[0] == 'P' && header[1] == '4') {
		return true; // PBM
	} else if (nSize >= 2 && header[0] == 'P' && header[1] == '7') {
		return true; // PAM
	} else if (nSize >= 4 && !memcmp(header, "DDS ", 4)) {
		return true; // DDS
	} else if (nSize >= 4 && (!memcmp(header, "II*\0", 4) || !memcmp(header, "MM\0*", 4))) {
		return true; // TIFF (the extension is missing here, so there is
		// no extension to prefer over the TIFF magic as the sniffer does)
	} else if (nSize >= 4 && header[0] == 0x00 && header[1] == 0x00 &&
		((header[2] == 0x01 && header[3] == 0x00) || (header[2] == 0x02 && header[3] == 0x00))) {
		return true; // ICO / CUR
	} else if (nSize >= 44 && header[0] == 0x01 && header[1] == 0x00 && header[2] == 0x00 && header[3] == 0x00 &&
		header[40] == 0x20 && header[41] == 'E' && header[42] == 'M' && header[43] == 'F') {
		return true; // EMF (needs the dSignature at offset 40)
	}
	return false;
}

void CFileList::FindFiles() {
	m_fileList.clear();
	if (!m_sDirectory.IsEmpty()) {
		// One pass over the directory, matching the ending in memory. The old loop
		// asked the file system once per ending, once the RAW and
		// WIC lists from the ini are added - and a suffix wildcard like "*.jpg"
		// cannot use the directory index, so each of those calls re-scanned the
		// whole directory. Asking for "*" once turns that into a single scan.
		//
		// The "has an ending" test deliberately mirrors the old comparison instead
		// of following the usual "a leading dot is not an extension" rule: the old
		// code took everything after the last dot and compared it, so a file named
		// ".jpg" was listed, and rejecting leading dots here would silently drop
		// it. ".gitignore" still falls out on its own because "gitignore" is not a
		// supported ending. Only a name without a dot, or one ending in a dot, is
		// rejected up front. The ending itself is compared exactly, which also
		// covers the reason the old code needed expectedExtension: FindFirstFile
		// ("*.tif") also returns ".tiff" files through their 8.3 short name.
		CFindFile fileFind;
		if (fileFind.FindFile(m_sDirectory + _T("\\*"))) {
			do {
				if (fileFind.IsDirectory()) {
					continue;
				}
				const CString& sFileName = fileFind.GetFileName();
				int nLastDot = sFileName.ReverseFind(_T('.'));
				if (nLastDot < 0 || nLastDot == sFileName.GetLength() - 1) {
					// F-L09: a file with no dot, or a trailing dot, cannot
					// match any ending; sniff its contents instead of
					// rejecting it outright. A sniff miss still skips the
					// file, so .gitignore and extensionless text files
					// stay unlisted. Extensionless files are a minority
					// in normal directories, so the extra open per such
					// file does not affect the single-scan design.
					if (SniffImageFileWithoutExtension(fileFind.GetFilePath())) {
						AddToFileList(m_fileList, fileFind, NULL);
					}
					continue;
				}
				LPCTSTR sEnding = ((LPCTSTR) sFileName) + nLastDot + 1;
				// E4: O(log n) lookup in the sorted suffix set instead of a
				// linear _tcsicmp scan over all endings for every file.
				if (IsSupportedFileEnding(sEnding)) {
					AddToFileList(m_fileList, fileFind, NULL);
				}
			} while (fileFind.FindNextFile());
		}
	}

	m_fileList.sort();
	// E10: the list was rebuilt; the current position is re-established
	// by the caller (FindFile + SetCurrentIter in the constructor/Reload/SetSorting).
	m_nCurrentIndex = -1;
}

void CFileList::VerifyFiles() {
	// The old for-loop did "iter = erase(iter)" and then the loop's own iter++,
	// which skipped the element after each deleted one, leaving dead entries
	// behind when several consecutive files were gone. Iterative erase-returning-
	// next visits every element exactly once.
	// E10: the cached index is adjusted as elements vanish: an erasure
	// before the current file shifts it down by one, erasing the current
	// file moves m_iter to the next file (same index) or to end() (-1).
	// nPos is the position of iter in the list as it stands now, so it
	// stays comparable with the adjusted index; it is not advanced past
	// an erasure because the next element slides into its place.
	std::list<CFileDesc>::iterator iter = m_fileList.begin();
	int nPos = 0;
	while (iter != m_fileList.end()) {
		if (::GetFileAttributes(iter->GetName()) == INVALID_FILE_ATTRIBUTES) {
			bool bErasingCurrent = (iter == m_iter);
			iter = m_fileList.erase(iter);
			if (m_nCurrentIndex >= 0) {
				if (bErasingCurrent) {
					m_iter = iter;
					m_nCurrentIndex = (iter == m_fileList.end()) ? -1 : nPos;
				} else if (nPos < m_nCurrentIndex) {
					m_nCurrentIndex--;
				}
			}
		} else {
			++iter;
			++nPos;
		}
	}
}

bool CFileList::IsImageFile(const CString & sEnding) {
	// E4: same O(log n) lookup as FindFiles; no MakeLower copy, and
	// case-insensitive, so an upper-case ini ending is recognised here
	// exactly as it already was by FindFiles.
	return IsSupportedFileEnding(sEnding);
}

bool CFileList::TryReadingSlideShowList(const CString & sSlideShowFile) {
	FILE *fptr;
	if ((fptr = _tfopen(sSlideShowFile,_T("rb"))) == NULL) {
		return false;
	}
	// Try to detect if this is a UTF16 Unicode text file or a ANSI or UTF-8 coded file
	const int NUMPROBE = 64;
	// P1-7: one extra byte and a forced terminator. A 64-byte read left the
	// buffer without a NUL, and both strstr() below could read past it.
	uint8 buff[NUMPROBE + 1] = { 0 };
	bool bUnicode;
	bool bUTF8Marker = false;
	int nSeekPos = 0;
	int nRealProbe = (int)fread(buff, 1, NUMPROBE, fptr);
	buff[(nRealProbe > 0) ? nRealProbe : 0] = 0; // P1-7: strstr/strchr below need a terminator
	if (nRealProbe < 16) {
		// file is too short for a good guess
		bUnicode = false;
	} else {
		if (buff[0] == 0xFF && buff[1] == 0xFE) {
			// Unicode byte order marker, only supporting little endian unicode files
			bUnicode = true;
			nSeekPos = 2;
		} else if (buff[0] == 0xEF && buff[1] == 0xBB && buff[2] == 0xBF) {
			// UTF-8 encoded text file
			bUTF8Marker = true;
		} else {
			// Use a heuristic in case the BOM is missing
			int nGood = 0;
			for (int i = 0; i < nRealProbe; i++) {
				if (i & 1) {
					if (buff[i] == 0) nGood++;
				} else {
					if (buff[i] != 0) nGood++;
				}
			}
			bUnicode = nGood > nRealProbe*2/3;
		}
	}

	bool bIsUTF8EncodedXML = strstr((char*)buff, "encoding=\"utf-8\"") != NULL;
	if (bUTF8Marker || bIsUTF8EncodedXML) {
		// UTF-8 encoded text file, open the file in UTF-8 mode, it will be read as Unicode
		fclose(fptr);
		if ((fptr = _tfopen(sSlideShowFile,_T("r, ccs=UTF-8"))) == NULL) {
			return false;
		}
		// P1-7: strchr may return NULL; the pointer subtraction was UB then.
		const char* pXMLStart = strchr((char*)buff, '<');
		nSeekPos = (bIsUTF8EncodedXML && pXMLStart != NULL) ? max(0, (int)(pXMLStart - (char*)buff)) : 3;
		bUnicode = true;
	}

	int FILE_BUFFER_SIZE = CSettingsProvider::This().MaxSlideShowFileListSize() * 1024;
	char* fileBuff = new char[FILE_BUFFER_SIZE];
	char* fileBuffOrig = fileBuff;
	wchar_t* wideFileBuff = (wchar_t*)fileBuff; // same buffer interpreted as Unicode
	fseek(fptr, nSeekPos, SEEK_SET);
	int nRealFileSizeBytes = (int)fread(fileBuff, 1, FILE_BUFFER_SIZE, fptr);
	// F-L17: fread exactly filling the buffer leaves feof() false at
	// exactly the limit too, so "buffer full && !feof" cannot tell an
	// exactly-at-limit list from an over-limit one (an exactly-200KB
	// list would false-positive every time). Probe-read one more unit
	// (ANSI 1 byte, Unicode 2 bytes) instead: only a successful probe
	// proves there is more content. A Unicode file with a single
	// dangling byte past the limit holds less than one character, so a
	// failed 2-byte probe correctly reports nothing lost.
	if (nRealFileSizeBytes == FILE_BUFFER_SIZE) {
		if (bUnicode) {
			wchar_t wProbe = 0;
			m_bSlideShowListTruncated = fread(&wProbe, sizeof(wchar_t), 1, fptr) == 1;
		} else {
			char cProbe = 0;
			m_bSlideShowListTruncated = fread(&cProbe, 1, 1, fptr) == 1;
		}
	} else {
		m_bSlideShowListTruncated = false;
	}
	int nRealFileSizeChars = bUnicode ? nRealFileSizeBytes / 2 : nRealFileSizeBytes;

	const int LINE_BUFF_SIZE = 512;
	TCHAR lineBuff[LINE_BUFF_SIZE + 1];
	bool bValid = true;
	bool bAnyValidLine = false;
	int nTotalChars = 0;

	do {
		int nNumChars = 0;
		if (bUnicode) {
			wchar_t* pRunning = wideFileBuff;
			bool bIsNull = false;
			while (*pRunning != L'\n' && nNumChars < LINE_BUFF_SIZE && nTotalChars < nRealFileSizeChars) {
				if (*pRunning == 0) {
					bIsNull = true;
				}
				pRunning++; nNumChars++; nTotalChars++;
			}
			bValid = nNumChars < LINE_BUFF_SIZE && !bIsNull;
			if (bValid) {
				memcpy(lineBuff, wideFileBuff, (pRunning - wideFileBuff)*sizeof(TCHAR));
			} else if (nTotalChars < nRealFileSizeChars && *pRunning != L'\n') {
				// #68: overlong line - skip the rest of it up to the next
				// newline instead of rejecting the whole list. (A short
				// NUL line already stopped at its newline, so there is
				// nothing to skip for it.)
				while (nTotalChars < nRealFileSizeChars && *pRunning != L'\n') {
					pRunning++; nTotalChars++;
				}
			}
			wideFileBuff = pRunning+1;
			nTotalChars++;
		} else {
			char* pRunning = fileBuff;
			bool bIsNull = false;
			while (*pRunning != '\n' && nNumChars < LINE_BUFF_SIZE && nTotalChars < nRealFileSizeChars) {
				if (*pRunning == 0) {
					bIsNull = true;
				}
				pRunning++; nNumChars++; nTotalChars++;
			}
			bValid = nNumChars < LINE_BUFF_SIZE && !bIsNull;
			if (bValid) {
				// P1-8: mbstowcs_s counts wide characters, but the byte length
				// was passed as both the limit and (implicitly) the produced
				// length. For multi-byte ANSI text the tail of lineBuff stayed
				// uninitialised and pEnd below scanned that garbage up to the
				// forced newline. Use the converted length.
				size_t nConverted = 0;
				mbstowcs_s(&nConverted, lineBuff, LINE_BUFF_SIZE, fileBuff, (size_t)(pRunning - fileBuff));
				nNumChars = (nConverted < (size_t)LINE_BUFF_SIZE) ? (int)nConverted : LINE_BUFF_SIZE - 1;
			} else if (nTotalChars < nRealFileSizeChars && *pRunning != '\n') {
				// #68: overlong line - skip the rest of it up to the next
				// newline instead of rejecting the whole list. (A short
				// NUL line already stopped at its newline, so there is
				// nothing to skip for it.)
				while (nTotalChars < nRealFileSizeChars && *pRunning != '\n') {
					pRunning++; nTotalChars++;
				}
			}
			fileBuff = pRunning+1;
			nTotalChars++;
		}
		if (!bValid) {
			// #68: reject only this line (overlong or NUL-containing) and
			// keep scanning the list; the rest of an overlong line was
			// already skipped above.
			continue;
		}
		bAnyValidLine = true;
		// one line in lineBuff, check if there is a valid file name
		bool bRelativePath = false;
		lineBuff[nNumChars] = _T('\n'); // force end
		lineBuff[nNumChars + 1] = 0; // terminate line string
		TCHAR* pStart = _tcsstr(lineBuff, _T("\\\\"));
		if (pStart == NULL) {
			pStart = _tcsstr(lineBuff+1, _T(":\\"));
			if (pStart != NULL) {
				pStart--;
			} else {
				// try to find file name with relative path
				// E9: one in-place scan of the line (FindSlideShowEndingDot)
				// instead of one stristr() per suffix, which copied the whole
				// line and built a temporary CString on every call.
				pStart = FindSlideShowEndingDot(lineBuff);
				if (pStart != NULL) {
					while (pStart >= lineBuff && *pStart != _T('"') && *pStart != _T('>')) pStart--;
					pStart++;
					bRelativePath = true;
				}
			}
			
		}
		if (pStart != NULL) {
			// extract file name and add to list of files to show
			TCHAR* pEnd = pStart;
			while (*pEnd != _T('\r') && *pEnd != _T('\n') && *pEnd != _T('"') && *pEnd != _T('<')) {
				pEnd++;
			}
			*pEnd = 0;
			CFindFile fileFind;
			CString sPath = bRelativePath ? (m_sDirectory + _T('\\') + pStart) : pStart;
			if (fileFind.FindFile(sPath)) {
				// F-L17: absolute-path lines used to skip the extension
				// check that relative paths get via
				// FindSlideShowEndingDot, so an unsupported file (e.g.
				// a .txt) was listed. Check the basename extension
				// here; IsSupportedFileEnding takes only an extension
				// string, never the whole path. The UNC/drive pStart
				// extraction above is untouched.
				if (!bRelativePath) {
					int nSlash = max(sPath.ReverseFind(_T('\\')), sPath.ReverseFind(_T('/')));
					int nDot = sPath.ReverseFind(_T('.'));
					if (nDot <= nSlash || !IsSupportedFileEnding(((LPCTSTR)sPath) + nDot + 1)) {
						continue;
					}
				}
				AddToFileList(m_fileList, fileFind, NULL);
			}
		}
	} while (nTotalChars < nRealFileSizeChars);

	// #68: if no line at all was usable, keep the old fallback behavior
	// (the caller treats the file as not a list).
	if (!bAnyValidLine) {
		fclose(fptr);
		delete[] fileBuffOrig;
		return false;
	}

	fclose(fptr);
	delete[] fileBuffOrig;
	return true;
}
