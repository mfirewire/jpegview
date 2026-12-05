#include "StdAfx.h"
#include "BatchCopyDlg.h"
#include "FileList.h"
#include "SettingsProvider.h"
#include "NLS.h"
#include "HelpersGUI.h"
#include "Helpers.h" // B4/D2: IsValidFileNameComponent
#include "BatchCopyPath.h" // B9 (F-M05/F-M09): IsSameDirectory, DirectoryOf, TopmostMissingAncestor
#include <vector>     // B4: the plan for the pre-check and the rollback

///////////////////////////////////////////////////////////////////////////////////
// Helpers
///////////////////////////////////////////////////////////////////////////////////

// Finds a format string with format %Nx where N is a number from 2 to 9
static int FindNumberFormat(LPCTSTR strText) {
	LPCTSTR s = strText;
	while (*s != 0 && s[1] != 0 && s[2] != 0) {
		if (*s == _T('%') && s[1] >= _T('2') && s[1] <= _T('9')) {
			return (int)(s - strText);
		}
		s++;
	}
	return -1;
}

// Converts a file time to local system time, outputs value in systemtime
static void FileTimeToLocalSystemTime(const FILETIME & fileTime, SYSTEMTIME & systemTime) {
	memset(&systemTime, 0, sizeof(SYSTEMTIME));
	::FileTimeToSystemTime(&fileTime, &systemTime);
	::SystemTimeToTzSpecificLocalTime(NULL, &systemTime, &systemTime);
}

// GetFileAttributes as an "exists" predicate for the BatchCopyPath helpers.
static bool PathExists(LPCTSTR sPath) { return ::GetFileAttributes(sPath) != INVALID_FILE_ATTRIBUTES; }

// Creates an absolute path from a relative path, relative to given directory
static CString MakeAbsolutePath(LPCTSTR strFileName, LPCTSTR strDirectory) {
	// P1-12: '/' is a valid Windows separator, but the checks below only
	// look for '\', so "D:/Photos/x.jpg" was treated as a relative name.
	CString sNormalized(strFileName);
	sNormalized.Replace(_T('/'), _T('\\'));
	strFileName = sNormalized;
	// Check if path already absolute
	if (_tcsstr(strFileName, _T(":\\")) != NULL || _tcsstr(strFileName, _T("\\\\")) == strFileName) {
		return CString(strFileName);
	}
	CString strFullName = CString(strDirectory) + _T('\\') + strFileName;
	int nIndexFileTitle = strFullName.ReverseFind(_T('\\'));
	CString strRelDirectory(strFullName, nIndexFileTitle);
	LPTSTR notUsed;
	TCHAR buffFullPathName[MAX_PATH];
	// B9 (F-L11): a failed or truncated GetFullPathName used to be used
	// unchecked, so an over-long target silently became a truncated path
	// and the pre-check below saw the truncated name. Hand back the joined
	// path as-is instead: the pre-check reports it as "target path too long".
	DWORD nFullLen = ::GetFullPathName(strRelDirectory, MAX_PATH, buffFullPathName, &notUsed);
	if (nFullLen == 0 || nFullLen >= MAX_PATH) {
		return strFullName;
	}
	return CString(buffFullPathName) + _T('\\') + ((LPCTSTR)strFullName + nIndexFileTitle + 1);
}

// Finds the first number string in the given string, including leading zeros
static CString FindNumber(LPCTSTR strFileName) {
	int nStartIdx = -1;
	int nLen = (int)_tcslen(strFileName);
	for (int i = 0; i < nLen; i++) {
		if (strFileName[i] >= _T('0') && strFileName[i] <= _T('9')) {
			if (nStartIdx < 0) nStartIdx = i;
		} else {
			if (nStartIdx >= 0) return CString(&(strFileName[nStartIdx]), i - nStartIdx);
		}
	}
	return CString("");
}

///////////////////////////////////////////////////////////////////////////////////
// Class implementation
///////////////////////////////////////////////////////////////////////////////////

CBatchCopyDlg::CBatchCopyDlg(CFileList& fileList) : m_fileList(fileList) {
	m_nNumFiles = 0;
	m_bInOnListViewItemChanged = false;

	TCHAR buff[MAX_PATH];
	::SHGetFolderPath(NULL, CSIDL_MYPICTURES, NULL, SHGFP_TYPE_CURRENT, buff);
	m_strMyPictures = buff;
}

CBatchCopyDlg::~CBatchCopyDlg() {
}

LRESULT CBatchCopyDlg::OnInitDialog(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	m_lblFiles.Attach(GetDlgItem(IDC_FILES_IN_FOLDER));
	m_lblTitlePlaceHolders.Attach(GetDlgItem(IDC_LBL_PLACEHOLDERS));
	m_lblPlaceHolders1.Attach(GetDlgItem(IDC_PLACEHOLDERS1));
	m_lblPlaceHolders2.Attach(GetDlgItem(IDC_PLACEHOLDERS2));
	m_lblRemark.Attach(GetDlgItem(IDC_REMARK));
	m_lblCopy.Attach(GetDlgItem(IDC_LBL_COPY));
	m_lblResult.Attach(GetDlgItem(IDC_RESULT));
	m_btnRename.Attach(GetDlgItem(IDC_RENAME));
	m_btnPreview.Attach(GetDlgItem(IDC_PREVIEW));
	m_btnSelectAll.Attach(GetDlgItem(IDC_SELECTALL));
	m_btnSelectNone.Attach(GetDlgItem(IDC_SELECTNONE));
	m_btnSavePattern.Attach(GetDlgItem(IDC_SAVE_PATTERN));
	m_btnCancel.Attach(GetDlgItem(IDC_CANCEL));
	m_edtPattern.Attach(GetDlgItem(IDC_PATTERN));
	m_lvFiles.Attach(GetDlgItem(IDC_LIST_FILES));

	CenterWindow(GetParent());

	HICON hIconSmall = (HICON)::LoadImage(_Module.GetResourceInstance(), MAKEINTRESOURCE(IDR_MAINFRAME), 
		IMAGE_ICON, ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED);
	SetIcon(hIconSmall, FALSE);

	this->SetWindowText(CNLS::GetString(_T("Batch rename/copy of files")));

	CString s;
	s.Format(_T("%s '%s'"), CNLS::GetString(_T("Image files in folder")), m_fileList.CurrentDirectory());
	m_lblFiles.SetWindowText(s);
	m_lblTitlePlaceHolders.SetWindowText(CNLS::GetString(_T("Placeholders:")));
	m_lblPlaceHolders1.SetWindowText(CString(_T("%x : ")) + CNLS::GetString(_T("Number (consecutively numbered)")) + _T("\n") +
		CString(_T("%Nx : ")) + CNLS::GetString(_T("Number with N digits")) + _T("\n") +
		CString(_T("%n : ")) + CNLS::GetString(_T("Extracted number from original file name")) + _T("\n") +
		CString(_T("%f : ")) + CNLS::GetString(_T("Original file name (with extension)")) + _T("\n") +
		CString(_T("%F : ")) + CNLS::GetString(_T("Original file name (without extension)")) + _T("\n") +
		CString(_T("%e : ")) + CNLS::GetString(_T("Original file extension")) + _T("\n") +
		CString(_T("%pictures% : ")) + CNLS::GetString(_T("'My Pictures' folder")));
		
	m_lblPlaceHolders2.SetWindowText(CString(_T("%d %m %y : ")) + CNLS::GetString(_T("Day / Month / Year (as numbers)")) + _T("\n") +
		CString(_T("%h %min : ")) + CNLS::GetString(_T("Hour / Minute (as numbers)")) + _T("\n") +
		CString(_T("%2y : ")) + CNLS::GetString(_T("Year short form (2 digits)")) + _T("\n") +
		CString(_T("%M %3M : ")) + CNLS::GetString(_T("Month / Short form (text)")) );
	m_lblRemark.SetWindowText(CString(CNLS::GetString(_T("Target folders that do not yet exist are created as needed."))) + _T("\n") +
		CNLS::GetString(_T("Date placeholders use the modification date of the image.")));
	m_lblCopy.SetWindowText(CNLS::GetString(_T("Rename/copy images to:")));

	m_btnSelectAll.SetWindowText(CNLS::GetString(_T("Select all")));
	m_btnSelectNone.SetWindowText(CNLS::GetString(_T("Select none")));
	m_btnRename.SetWindowText(CNLS::GetString(_T("Rename")));
	m_btnPreview.SetWindowText(CNLS::GetString(_T("Preview")));
	m_btnSavePattern.SetWindowText(CNLS::GetString(_T("Save as template")));
	m_btnCancel.SetWindowText(CNLS::GetString(_T("Close")));

	m_edtPattern.LimitText(MAX_PATH);
	m_edtPattern.SetWindowText(CSettingsProvider::This().CopyRenamePattern());
	DWORD nNewStyle = LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_CHECKBOXES;
	m_lvFiles.SetExtendedListViewStyle(nNewStyle, nNewStyle);
	m_lvFiles.InsertColumn(0, CNLS::GetString(_T("Old name")), LVCFMT_LEFT, HelpersGUI::ScaleToScreen(160));
	m_lvFiles.InsertColumn(1, CNLS::GetString(_T("Date")), LVCFMT_LEFT, HelpersGUI::ScaleToScreen(130));
	m_lvFiles.InsertColumn(2, CNLS::GetString(_T("New name (>> : file gets copied)")), LVCFMT_LEFT, HelpersGUI::ScaleToScreen(600));

	m_nNumFiles = CreateItemList();

	return TRUE;
}

LRESULT CBatchCopyDlg::OnCancelDialog(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	EndDialog(IDCANCEL);
	return 0;
}

LRESULT CBatchCopyDlg::OnSelectAll(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	for (int i = 0; i < m_nNumFiles; i++) {
		m_lvFiles.SetCheckState(i, TRUE);
	}
	return 0;
}

LRESULT CBatchCopyDlg::OnSelectNone(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	for (int i = 0; i < m_nNumFiles; i++) {
		m_lvFiles.SetCheckState(i, FALSE);
	}
	return 0;
}

LRESULT CBatchCopyDlg::OnSavePattern(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	CString strPattern = GetPatternText();
	if (strPattern.IsEmpty()) return 0;
	// F-H07: report a failed pattern save (and a failed template copy)
	// instead of silently losing it; the pattern stays in memory either way.
	bool bSaved = CSettingsProvider::This().SaveCopyRenamePattern(strPattern);
	bool bTemplateFailed = CSettingsProvider::This().UserINITemplateFailed();
	if (!bSaved || bTemplateFailed) {
		CString sMessage;
		if (!bSaved) {
			sMessage += CNLS::GetString(_T("Failed to save settings to the INI file."));
		}
		if (bTemplateFailed) {
			if (!sMessage.IsEmpty()) {
				sMessage += _T("\n");
			}
			sMessage += CNLS::GetString(_T("Could not create the user INI file from the template. Default settings may be missing."));
		}
		sMessage += _T("\n");
		sMessage += CSettingsProvider::This().GetUserINIFileName();
		::MessageBox(m_hWnd, sMessage, CNLS::GetString(_T("Error")), MB_OK | MB_ICONERROR);
	}
	return 0;
}

LRESULT CBatchCopyDlg::OnPreview(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	CString strPattern = GetPatternText();
	if (strPattern.IsEmpty()) return 0;

	std::list<CFileDesc>::const_iterator iter;
	const std::list<CFileDesc> & fileList = m_fileList.GetFileList();
	int nIndex = 0, nSelectedIndex = 0;
	for (iter = fileList.begin( ); iter != fileList.end( ); iter++ ) {
		if (m_lvFiles.GetCheckState(nIndex) && iter->GetTitle() != NULL) {
			CString strNewName = ReplacePlaceholders(strPattern, nSelectedIndex, *iter, false);
			bool bCopyNeeded = IsCopyNeeded(strNewName, m_fileList.CurrentDirectory());
			m_lvFiles.SetItemText(nIndex, 2, bCopyNeeded ? _T(">> ") + strNewName : strNewName);
			nSelectedIndex++;
		} else {
			m_lvFiles.SetItemText(nIndex, 2, _T(""));
		}
		nIndex++;
	}
	return 0;
}

namespace {
// B4 (F-M09): one planned operation, kept for the pre-check and the rollback.
struct CBatchOp {
	CString sFrom;
	CString sTo;
	CString sCreatedDir;
	CString sTitle;
	CString sComponent;
	bool bCopy;
};
}

LRESULT CBatchCopyDlg::OnRename(WORD /*wNotifyCode*/, WORD wID, HWND /*hWndCtl*/, BOOL& /*bHandled*/) {
	m_lblResult.SetWindowText(_T(""));
	CString strPattern = GetPatternText();
	if (strPattern.IsEmpty()) return 0;

	// B4: phase 1, build the plan and pre-check it. Nothing on disk is touched
	// here, so a conflict can no longer leave the batch half-applied.
	std::vector<CBatchOp> ops;
	std::list<CFileDesc> & fileList = m_fileList.GetFileList();
	LPCTSTR sDirectory = m_fileList.CurrentDirectory();
	int nIndex = 0, nSelectedIndex = 0;
	for (std::list<CFileDesc>::iterator iter = fileList.begin( ); iter != fileList.end( ); iter++ ) {
		if (m_lvFiles.GetCheckState(nIndex) && iter->GetTitle() != NULL) {
			CString strNewName = ReplacePlaceholders(strPattern, nSelectedIndex++, *iter, true);
			CBatchOp op;
			op.bCopy = IsCopyNeeded(strNewName, sDirectory);
			op.sFrom = iter->GetName();
			op.sTo = MakeAbsolutePath(strNewName, sDirectory);
			op.sTitle = iter->GetTitle();
			LPCTSTR sSlash = _tcsrchr(op.sTo, _T('\\'));
			op.sComponent = (sSlash == NULL) ? op.sTo : CString(sSlash + 1);
			ops.push_back(op);
		}
		nIndex++;
	}
	if (ops.empty()) return 0;

	CString sConflicts;
	int nConflicts = 0;
	for (size_t i = 0; i < ops.size(); i++) {
		LPCTSTR sReason = NULL;
		// B9 (F-L11): MakeAbsolutePath hands back the un-canonicalised joined
		// path when GetFullPathName fails, so an over-long target reaches the
		// pre-check instead of being silently truncated first.
		if (ops[i].sTo.GetLength() >= MAX_PATH) {
			sReason = _T("target path too long");
		}
		if (sReason == NULL && !Helpers::IsValidFileNameComponent(ops[i].sComponent)) {
			sReason = _T("invalid file name");
		}
		for (size_t j = 0; j < i && sReason == NULL; j++) {
			if (ops[j].sTo.CompareNoCase(ops[i].sTo) == 0) {
				sReason = _T("the same target name is used more than once");
			}
		}
		if (sReason == NULL) {
			// A pure case change renames the same file onto itself, which the
			// existence check below must not report as a conflict.
			bool bCaseOnlyRename = !ops[i].bCopy && ops[i].sFrom.CompareNoCase(ops[i].sTo) == 0;
			if (!bCaseOnlyRename && ::GetFileAttributes(ops[i].sTo) != INVALID_FILE_ATTRIBUTES) {
				sReason = _T("target file already exists");
			}
		}
		if (sReason != NULL) {
			nConflicts++;
			if (nConflicts <= 10) {
				sConflicts += _T("  ") + ops[i].sTitle + _T(" -> ") + ops[i].sComponent +
					_T(": ") + CNLS::GetString(sReason) + _T("\n");
			}
		}
	}
	if (nConflicts > 0) {
		CString sMessage(CNLS::GetString(_T("Some files cannot be renamed or copied. Nothing has been changed:")));
		sMessage += _T("\n\n");
		sMessage += sConflicts;
		if (nConflicts > 10) {
			CString sMore;
			sMore.Format(_T("... (%d)"), (nConflicts - 10));
			sMessage += sMore;
		}
		::MessageBox(m_hWnd, sMessage, CNLS::GetString(_T("Error during rename/copy")), MB_OK | MB_ICONSTOP);
		return 0;
	}

	// B9 (F-M09): confirm the whole batch before touching the disk. The
	// counts are computed live from ops (never hard-coded text): renames,
	// copies, the folder chains phase 2 will create (same helper phase 2
	// uses, so the number cannot drift from what is actually created),
	// and the first 3 examples in the conflict list's format. No (IDNO)
	// leaves the disk and the result label untouched, like the pre-check
	// conflict's return 0; Yes enters phase 2 exactly as before.
	int nFilesToRename = 0;
	int nFilesToCopy = 0;
	CString sConfirmExamples;
	std::vector<std::basic_string<TCHAR>> targetDirs;
	for (size_t i = 0; i < ops.size(); i++) {
		if (ops[i].bCopy) {
			nFilesToCopy++;
			targetDirs.push_back(Helpers::DirectoryOf((LPCTSTR)ops[i].sTo));
		} else {
			nFilesToRename++;
		}
		if (i < 3) {
			sConfirmExamples += _T("  ") + ops[i].sTitle + _T(" -> ") + ops[i].sComponent + _T("\n");
		}
	}
	int nDirsToCreate = (int)Helpers::CountMissingTopmostDirs(targetDirs, PathExists);
	CString sConfirm;
	sConfirm.Format(CNLS::GetString(_T("%d file(s) will be renamed, %d file(s) will be copied, %d folder(s) will be created.")),
		nFilesToRename, nFilesToCopy, nDirsToCreate);
	sConfirm += _T("\n\n");
	sConfirm += sConfirmExamples;
	if (ops.size() > 3) {
		CString sMore;
		sMore.Format(_T("... (%d)"), (int)(ops.size() - 3));
		sConfirm += sMore;
		sConfirm += _T("\n");
	}
	sConfirm += _T("\n");
	sConfirm += CNLS::GetString(_T("If an operation fails, you will be asked whether to continue. Choosing No stops the batch and undoes the operations already completed in this run as far as possible (copied files are deleted, renames are moved back, and folders created by this run are removed when they are empty); undo can fail, for example if a file is locked, and a folder created for the operation that just failed is not removed. Choosing Yes continues with the remaining operations, but a later failure can still undo the earlier ones."));
	if (IDNO == ::MessageBox(m_hWnd, sConfirm, CNLS::GetString(_T("Confirm rename/copy")), MB_YESNO | MB_ICONQUESTION)) {
		return 0;
	}

	// B4: phase 2, execute. Everything applied is remembered so an abort can
	// undo it, instead of leaving the first half of the batch renamed.
	HCURSOR hOldCursor = ::SetCursor(::LoadCursor(NULL, IDC_WAIT));
	std::vector<CBatchOp> done;
	int nFilesCopied = 0;
	int nFilesRenamed = 0;
	int nDirsCreated = 0;
	bool bAborted = false;
	// B9 (F-M05): set when any op targets a directory other than the current
	// one; the list is reloaded below so no stale out-of-directory entry stays.
	bool bAnyTargetOutsideCurrentDir = false;
	size_t nOpIndex = 0;
	nIndex = 0;
	for (std::list<CFileDesc>::iterator iter = fileList.begin( ); iter != fileList.end( ); iter++ ) {
		if (m_lvFiles.GetCheckState(nIndex) && iter->GetTitle() != NULL) {
			CBatchOp op = ops[nOpIndex++];
			std::basic_string<TCHAR> strTargetDir = Helpers::DirectoryOf((LPCTSTR)op.sTo);
			if (!Helpers::IsSameDirectory(strTargetDir.c_str(), sDirectory)) {
				bAnyTargetOutsideCurrentDir = true;
			}
			m_lblResult.SetWindowText(iter->GetTitle());
			m_lblResult.UpdateWindow();

			bool bSuccess = true;
			DWORD lastError = 0;
			if (op.bCopy) {
				LPCTSTR sSlash = _tcsrchr(op.sTo, _T('\\'));
				if (sSlash != NULL) {
					CString strNewPath(op.sTo, (int)(sSlash - (LPCTSTR)op.sTo));
					if (::GetFileAttributes(strNewPath) == INVALID_FILE_ATTRIBUTES) {
						// P1-13: remember the outermost missing ancestor, not only the
						// immediate parent. SHCreateDirectoryEx creates the whole chain,
						// and the rollback has to remove all of it. The walk lives in
						// BatchCopyPath.h and is shared with the F-M09 dialog's folder
						// count, so the two can never drift apart.
						CString strTopmost(Helpers::TopmostMissingAncestor((LPCTSTR)strNewPath, PathExists).c_str());
						int nErrorCode = ::SHCreateDirectoryEx(NULL, strNewPath, NULL);
						bSuccess = (nErrorCode == ERROR_SUCCESS);
						if (bSuccess) {
							nDirsCreated++;
							op.sCreatedDir = strTopmost;
						} else {
							lastError = nErrorCode;
						}
					}
				}
				if (bSuccess) {
					bSuccess = ::CopyFile(op.sFrom, op.sTo, TRUE) != 0;
					if (bSuccess) nFilesCopied++;
				}
			} else {
				bSuccess = ::MoveFileEx(op.sFrom, op.sTo, 0) != 0;
				if (bSuccess) {
					nFilesRenamed++;
					iter->SetName(op.sTo);
				}
			}
			if (bSuccess) {
				done.push_back(op);
			} else {
				if (lastError == 0) lastError = ::GetLastError();
				CString strError;
				strError.Format(
					op.bCopy ? CNLS::GetString(_T("The file '%s' could not be copied!")) : CNLS::GetString(_T("The file '%s' could not be renamed!")),
					iter->GetTitle());
				strError += _T("\n");
				strError += CNLS::GetString(_T("Reason:")); strError += _T(" ");
				LPTSTR lpMsgBuf = NULL;
				::FormatMessage(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM, NULL, lastError,
					MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPTSTR) &lpMsgBuf, 0, NULL);
				if (lpMsgBuf != NULL) strError += lpMsgBuf;
				LocalFree(lpMsgBuf);
				strError += _T("\n");
				strError += CNLS::GetString(_T("Continue rename/copy?"));
				if (IDNO == ::MessageBox(NULL, strError, CNLS::GetString(_T("Error during rename/copy")), MB_YESNO | MB_ICONSTOP)) {
					bAborted = true;
					break;
				}
			}
		}
		nIndex++;
	}

	// R-A10: undo failures are counted so the result line can report
	// them; the undo calls below are checked like RemoveDirectory
	// (P1-13) instead of silently reporting a full rollback.
	int nRollbackFailed = 0;
	if (bAborted && !done.empty()) {
		// Undo in reverse order: delete what was copied, move renames back and
		// remove directories this run created (only if they are empty now).
		for (size_t i = done.size(); i-- > 0; ) {
			if (done[i].bCopy) {
				if (!::DeleteFile(done[i].sTo)) {
					CString sLog;
					sLog.Format(_T("JPEGView: batch rollback: could not delete \"%s\" (error %u)\n"),
						(LPCTSTR)done[i].sTo, (unsigned int)::GetLastError());
					::OutputDebugString(sLog);
					nRollbackFailed++;
				}
			} else {
				if (!::MoveFileEx(done[i].sTo, done[i].sFrom, 0)) {
					CString sLog;
					sLog.Format(_T("JPEGView: batch rollback: could not move \"%s\" back to \"%s\" (error %u)\n"),
						(LPCTSTR)done[i].sTo, (LPCTSTR)done[i].sFrom, (unsigned int)::GetLastError());
					::OutputDebugString(sLog);
					nRollbackFailed++;
				}
			}
			if (!done[i].sCreatedDir.IsEmpty()) {
				// P1-13: remove the chain this run created, deepest first, and
				// stop at the outermost directory. Failures (a directory that is
				// not empty again) are logged instead of being ignored silently.
				int nSlash = done[i].sTo.ReverseFind(_T('\\'));
				CString strDir = (nSlash > 0) ? done[i].sTo.Left(nSlash) : CString();
				while (!strDir.IsEmpty()) {
					// Never walk above the chain recorded at creation time.
					if (strDir.GetLength() < done[i].sCreatedDir.GetLength()) break;
					if (!::RemoveDirectory(strDir)) {
						CString sLog;
						sLog.Format(_T("JPEGView: batch rollback: could not remove \"%s\" (error %u)\n"),
							(LPCTSTR)strDir, (unsigned int)::GetLastError());
						::OutputDebugString(sLog);
						nRollbackFailed++;
					}
					if (strDir.CompareNoCase(done[i].sCreatedDir) == 0) break;
					nSlash = strDir.ReverseFind(_T('\\'));
					if (nSlash <= 0) break;
					strDir = strDir.Left(nSlash);
				}
			}
		}
		m_fileList.Reload();
	}

	::SetCursor(hOldCursor);

	CString strResult;
	if (bAborted) {
		if (nRollbackFailed > 0) {
			strResult.Format(CNLS::GetString(_T("%d file operation(s) rolled back, %d failed.")), (int)done.size(), nRollbackFailed);
		} else {
			strResult.Format(CNLS::GetString(_T("%d file operation(s) rolled back.")), (int)done.size());
		}
	} else {
		strResult.Format(CNLS::GetString(_T("%d file(s) renamed, %d file(s) copied, %d folder(s) created")),
			nFilesRenamed, nFilesCopied, nDirsCreated);
	}
	m_lblResult.SetWindowText(strResult);

	// if files were copied, maybe more files are now in the folders, reload file list
	if (nFilesCopied > 0) {
		m_fileList.Reload();
	}
	// B9 (F-M05): defence against a target outside the current directory
	// (e.g. MakeAbsolutePath or the classification drifting again): a rename
	// that moved a file out would leave a stale out-of-directory entry in
	// the list, so reload it. A moved-away current file goes through the
	// F-H02 missing state, as Reload() already does for a missing file.
	if (bAnyTargetOutsideCurrentDir) {
		m_fileList.Reload();
	}
	m_lvFiles.DeleteAllItems();
	m_nNumFiles = CreateItemList();

	return 0;
}

LRESULT CBatchCopyDlg::OnClose(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/) {
	EndDialog(IDCANCEL);
	return 0;
}

LRESULT CBatchCopyDlg::OnListViewItemChanged(WPARAM /*wParam*/, LPNMHDR lpnmhdr, BOOL& bHandled) {
	if (m_bInOnListViewItemChanged) {
		return 0;
	}

	m_bInOnListViewItemChanged = true;
	LPNMLISTVIEW lpnmListView = (LPNMLISTVIEW) lpnmhdr;
	UINT nOldState = lpnmListView->uOldState & LVIS_STATEIMAGEMASK;
	UINT nNewState = lpnmListView->uNewState & LVIS_STATEIMAGEMASK;
	if (nOldState != 0 && nOldState != nNewState) {
		BOOL bNewState = (nNewState >> 12) - 1;
		for (int i = 0; i < m_nNumFiles; i++) {
			if (m_lvFiles.GetItemState(i, LVIS_SELECTED)) {
				m_lvFiles.SetCheckState(i, bNewState);
			}
		}
	}
	m_bInOnListViewItemChanged = false;
	return 0;
}

LRESULT CBatchCopyDlg::OnListViewKeyDown(WPARAM /*wParam*/, LPNMHDR lpnmhdr, BOOL& bHandled) {
	// Select all items if CTRL-A is pressed
	LPNMLVKEYDOWN lpKeyDown = (LPNMLVKEYDOWN) lpnmhdr;
	if (lpKeyDown->wVKey == _T('A')) {
		if (::GetKeyState(VK_CONTROL) & 0xF000) {
			for (int i = 0; i < m_nNumFiles; i++) {
				m_lvFiles.SetCheckState(i, TRUE);
			}
		}
	}
	return 0;
}

int CBatchCopyDlg::CreateItemList() {
	std::list<CFileDesc>::const_iterator iter;
	const std::list<CFileDesc> & fileList = m_fileList.GetFileList();
	int nIndex = 0;
	for (iter = fileList.begin( ); iter != fileList.end( ); iter++ ) {
		m_lvFiles.InsertItem(nIndex, iter->GetTitle());
		SYSTEMTIME systemTime{ 0 };
		FileTimeToLocalSystemTime(iter->GetLastModTime(), systemTime);
		TCHAR dateBuff[64];
		::GetDateFormat(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &systemTime, NULL, dateBuff, 64);
		TCHAR timeBuff[64];
		::GetTimeFormat(LOCALE_USER_DEFAULT, 0, &systemTime, NULL, timeBuff, 64);
		m_lvFiles.SetItemText(nIndex, 1, CString(dateBuff) + _T(" ") + timeBuff);

		nIndex++;
	}

	return nIndex;
}

CString CBatchCopyDlg::GetPatternText() {
	// One element larger than the advertised size: GetLine copies up to MAX_PATH
	// characters and then we null-terminate at strPattern[numChars], which with
	// numChars == MAX_PATH wrote one past the array.
	TCHAR strPattern[MAX_PATH + 1];
	((short*)strPattern)[0] = MAX_PATH;
	int numChars = m_edtPattern.GetLine(0, strPattern);
	strPattern[numChars] = 0;
	return CString(strPattern);
}

bool CBatchCopyDlg::IsCopyNeeded(LPCTSTR strName, LPCTSTR strDirectory) {
	CString strNewName(strName);
	// P1-12: normalize before deciding rename vs copy; see MakeAbsolutePath.
	strNewName.Replace(_T('/'), _T('\\'));
	strNewName.Replace(_T("%pictures%"), m_strMyPictures);
	if (_tcschr(strNewName, _T('\\')) == NULL) {
		// no path given, file is in same directory thus rename
		return false;
	}
	LPTSTR notUsed;
	TCHAR buffFullPathName[MAX_PATH];
	// B9 (F-L11): an unobtainable canonical path fails open towards copy,
	// so a cross-directory copy is never misjudged as a same-directory rename.
	DWORD nFullLen = ::GetFullPathName(strDirectory, MAX_PATH, buffFullPathName, &notUsed);
	if (nFullLen == 0 || nFullLen >= MAX_PATH) {
		return true;
	}
	// B9 (F-M05): the old prefix compare judged an ancestor directory as
	// the same directory, because the ancestor path is a prefix of the
	// current directory (C:\A is a prefix of C:\A\B). Compare the whole
	// directory strings instead: equal means rename, anything else is a copy.
	std::basic_string<TCHAR> strTargetDir = Helpers::DirectoryOf((LPCTSTR)strNewName);
	return !Helpers::IsSameDirectory(strTargetDir.c_str(), buffFullPathName);
}

CString CBatchCopyDlg::ReplacePlaceholders(LPCTSTR strPattern, int nIndex, const CFileDesc & fileDesc, bool bReplaceMyPictures) {
	CString strNewName(strPattern);
	if (strNewName.Find(_T("%x")) != -1) {
		CString strNumber;
		strNumber.Format(_T("%d"), nIndex + 1);
		strNewName.Replace(_T("%x"), strNumber);
	}
	if (strNewName.Find(_T("%n")) != -1) {
		strNewName.Replace(_T("%n"), FindNumber(fileDesc.GetTitle()));
	}
	int nIndexPrc = FindNumberFormat(strNewName);
	if (nIndexPrc != -1) {
		TCHAR chNumDigits = strNewName.GetAt(nIndexPrc+1);
		CString strNumber;
		CString sFormat;
		sFormat.Format(_T("%%0%cd"), chNumDigits);
		strNumber.Format(sFormat, nIndex + 1);
		sFormat.Format(_T("%%%cx"), chNumDigits);
		strNewName.Replace(sFormat, strNumber);
	}
	if (strNewName.Find(_T("%f")) != -1) {
		strNewName.Replace(_T("%f"), fileDesc.GetTitle());
	}
	LPCTSTR pStartExt = _tcsrchr(fileDesc.GetTitle(), _T('.'));
	if (strNewName.Find(_T("%F")) != -1) {
		CString sTitle(fileDesc.GetTitle(), (int)((pStartExt == NULL) ? _tcslen(fileDesc.GetTitle()) : pStartExt - fileDesc.GetTitle()));
		strNewName.Replace(_T("%F"), sTitle);
	}
	// B9 (F-L11): %e with no extension substitutes the empty string instead
	// of leaving a literal %e in the new name; a trailing-dot file gets the
	// same empty string, since its extension after the dot is already empty.
	if (strNewName.Find(_T("%e")) != -1) {
		CString sExtension((pStartExt == NULL) ? _T("") : pStartExt + 1);
		strNewName.Replace(_T("%e"), sExtension);
	}
	SYSTEMTIME systemTime{ 0 };
	FileTimeToLocalSystemTime(fileDesc.GetLastModTime(), systemTime);
	if (strNewName.Find(_T("%h")) != -1) {
		CString sHour;
		sHour.Format(_T("%02d"), systemTime.wHour);
		strNewName.Replace(_T("%h"), sHour);
	}
	if (strNewName.Find(_T("%min")) != -1) {
		CString sMinute;
		sMinute.Format(_T("%02d"), systemTime.wMinute);
		strNewName.Replace(_T("%min"), sMinute);
	}
	if (strNewName.Find(_T("%d")) != -1) {
		CString sDay;
		sDay.Format(_T("%02d"), systemTime.wDay);
		strNewName.Replace(_T("%d"), sDay);
	}
	if (strNewName.Find(_T("%m")) != -1) {
		CString sMonth;
		sMonth.Format(_T("%02d"), systemTime.wMonth);
		strNewName.Replace(_T("%m"), sMonth);
	}
	if (strNewName.Find(_T("%y")) != -1) {
		CString sYear;
		sYear.Format(_T("%04d"), systemTime.wYear);
		strNewName.Replace(_T("%y"), sYear);
	}
	if (strNewName.Find(_T("%2y")) != -1) {
		CString sYear;
		sYear.Format(_T("%02d"), systemTime.wYear % 100);
		strNewName.Replace(_T("%2y"), sYear);
	}
	if (strNewName.Find(_T("%M")) != -1) {
		CString sMonth;
		LPTSTR sBuffer = sMonth.GetBuffer(32);
		::GetDateFormat(LOCALE_USER_DEFAULT, 0, &systemTime, _T("MMMM"), sBuffer, 32);
		sMonth.ReleaseBuffer();
		strNewName.Replace(_T("%M"), sMonth);
	}
	if (strNewName.Find(_T("%3M")) != -1) {
		CString sMonth;
		LPTSTR sBuffer = sMonth.GetBuffer(8);
		::GetDateFormat(LOCALE_USER_DEFAULT, 0, &systemTime, _T("MMM"), sBuffer, 8);
		sMonth.ReleaseBuffer();
		strNewName.Replace(_T("%3M"), sMonth);
	}
	if (bReplaceMyPictures) {
		strNewName.Replace(_T("%pictures%"), m_strMyPictures);
	}
	return strNewName;
}
