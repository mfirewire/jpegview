#include "StdAfx.h"
#include "EXIFHelpers.h"
#include "JPEGImage.h"
#include "EXIFReader.h"
#include <gdiplus.h>
#include <gdiplusimaging.h>
#include <string.h> // memcpy (F-M15)

namespace EXIFHelpers {

static void FindFiles(LPCTSTR sDirectory, LPCTSTR sEnding, std::list<CString> &fileList) {
	CFindFile fileFind;
	CString sPattern = CString(sDirectory) + _T('\\') + sEnding;
	if (fileFind.FindFile(sPattern)) {
		fileList.push_back(fileFind.GetFilePath());
		while (fileFind.FindNextFile()) {
			fileList.push_back(fileFind.GetFilePath());
		}
	}
}

bool SetModificationDate(LPCTSTR sFileName, const SYSTEMTIME& time) {
	HANDLE hFile = ::CreateFile(sFileName, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (hFile == INVALID_HANDLE_VALUE) {
		return false;
	}
	FILETIME ft{};
	if (!::SystemTimeToFileTime(&time, &ft)) {  // converts to file time format; an invalid date (e.g. month 13) fails here
		::CloseHandle(hFile);
		return false;
	}
	BOOL bOk = ::SetFileTime(hFile, NULL, NULL, &ft);
	::CloseHandle(hFile);
	return bOk;
}

bool SetModificationDateToEXIF(LPCTSTR sFileName, CJPEGImage* pImage) {
	if (pImage->GetEXIFReader() == NULL || !pImage->GetEXIFReader()->GetAcquisitionTimePresent()) {
		return false;
	}
	SYSTEMTIME st = pImage->GetEXIFReader()->GetAcquisitionTime();
	// EXIF times are always local times, convert to UTC
	TIME_ZONE_INFORMATION tzi;
	::GetTimeZoneInformation(&tzi);
	::TzSpecificLocalTimeToSystemTime(&tzi, &st, &st);
	return SetModificationDate(sFileName, st);
}

bool SetModificationDateToEXIF(LPCTSTR sFileName) {
	bool bSuccess = false;
	Gdiplus::Bitmap* pBitmap = new Gdiplus::Bitmap(sFileName);
	if (pBitmap->GetLastStatus() == Gdiplus::Ok) {
		int nSize = pBitmap->GetPropertyItemSize(PropertyTagExifDTOrig);
		if (nSize > 0) {
			Gdiplus::PropertyItem* pItem = (Gdiplus::PropertyItem*)malloc(nSize);
			if (pItem == NULL) {
				delete pBitmap; pBitmap = NULL; // else the file is locked
				return false;
			}
			if (pBitmap->GetPropertyItem(PropertyTagExifDTOrig, nSize, pItem) == Gdiplus::Ok) {
				SYSTEMTIME time;
				// F-M15: pItem->value is a void* with no NUL guarantee; only
				// pItem->length bounds it. Copy at most the EXIF date length
				// ("YYYY:MM:DD HH:MM:SS", 19 chars) into a local buffer and
				// NUL-terminate it instead of reading past the value; a NULL
				// value is not read at all. CString stops at the first NUL,
				// so embedded NULs truncate the value like a plain C string.
				char szDate[20];
				size_t nCopyLen = 0;
				if (pItem->value != NULL && pItem->length > 0) {
					nCopyLen = (pItem->length < sizeof(szDate) - 1) ? pItem->length : sizeof(szDate) - 1;
					memcpy(szDate, pItem->value, nCopyLen);
				}
				szDate[nCopyLen] = '\0';
				if (nCopyLen > 0 && CEXIFReader::ParseDateString(time, CString(szDate))) {
					delete pBitmap; pBitmap = NULL; // else the file is locked
					TIME_ZONE_INFORMATION tzi;
					::GetTimeZoneInformation(&tzi);
					::TzSpecificLocalTimeToSystemTime(&tzi, &time, &time);
					bSuccess = SetModificationDate(sFileName, time);
				}
			}
			free(pItem);
		}
	}
	delete pBitmap;
	return bSuccess;
}

EXIFResult SetModificationDateToEXIFAllFiles(LPCTSTR sDirectory) {
	std::list<CString> listFileNames;
	FindFiles(sDirectory, _T("*.jpg"), listFileNames);
	FindFiles(sDirectory, _T("*.jpeg"), listFileNames);

	int nNumFailed = 0;
	std::list<CString>::iterator iter;
	for (iter = listFileNames.begin( ); iter != listFileNames.end( ); iter++ ) {
		if (!SetModificationDateToEXIF(*iter)) {
			nNumFailed++;
		}
	}

	EXIFResult result;
	result.NumberOfSucceededFiles = (int)listFileNames.size() - nNumFailed;
	result.NumberOfFailedFiles = nNumFailed;
	return result;
}

}