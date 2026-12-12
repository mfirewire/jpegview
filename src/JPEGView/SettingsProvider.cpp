#include "StdAfx.h"
#include "SettingsProvider.h"
#include "NLS.h"
#include <float.h>
#include <limits.h>
#include <shlobj.h>
#include <algorithm>
#include <mutex>

static const TCHAR* DEFAULT_INI_FILE_NAME = _T("JPEGView.ini");
static const TCHAR* SECTION_NAME = _T("JPEGView");

static float COLOR_CORR_DEFAULT_FACTORS[6] = {0.2f, 0.1f, 0.35f, 0.1f, 0.3f, 0.15f}; // F-M34: aligned to the shipped ini files (R: 0.2 G: 0.1 B: 0.35 C: 0.1 M: 0.3 Y: 0.15); the old fallback was the outlier

CSettingsProvider* CSettingsProvider::sm_instance;

static CString ParseCommandLineForIniName(LPCTSTR sCommandLine) {
	if (sCommandLine == NULL) {
		return CString();
	}
	// F-L66: match "/ini" as a token, not a substring: an image path
	// such as D:/initial/photo.jpg contains "/ini" but is not the
	// switch. A hit only counts when the char before it is a space
	// or a tab (or the start of the string) and the char after it is '=',
	// a space or a tab, or the end of the string; otherwise keep searching.
	LPCTSTR iniFile = NULL;
	LPCTSTR pSearch = sCommandLine;
	while (true) {
		LPCTSTR pHit = Helpers::stristr(pSearch, _T("/ini"));
		if (pHit == NULL) {
			return CString();
		}
		bool bBeforeOk = (pHit == sCommandLine) || (pHit[-1] == _T(' ')) || (pHit[-1] == _T('\t'));
		TCHAR cAfter = pHit[_tcslen(_T("/ini"))];
		bool bAfterOk = (cAfter == 0) || (cAfter == _T('=')) || (cAfter == _T(' ')) || (cAfter == _T('\t'));
		if (bBeforeOk && bAfterOk) {
			iniFile = pHit;
			break;
		}
		pSearch = pHit + 1;
	}
	iniFile = iniFile + _tcslen(_T("/ini"));
	// F-L66: skip all separators ('=', spaces and tabs) instead of a fixed
	// +1: "/ini= custom.ini" does not yield an empty name. A leading quote
	// is skipped and the name ends at the next space or tab, the end of the
	// string, or a closing quote. ("/iniMy.ini" never reaches this loop:
	// the token guard above rejects it, so it yields an empty name and
	// the default INI is used; unquoted as a first argument it is
	// ignored as a parameter (JPEGView.cpp
	// ParseCommandLineForStartupFile), while a quoted "/iniMy.ini" as a
	// first argument is taken as the startup file path.)
	while (*iniFile == _T('=') || *iniFile == _T(' ') || *iniFile == _T('\t')) {
		iniFile++;
	}
	if (*iniFile == _T('"')) {
		iniFile++;
	}
	LPCTSTR posEnd = iniFile;
	while (*posEnd != 0 && *posEnd != _T(' ') && *posEnd != _T('\t') && *posEnd != _T('"')) {
		posEnd++;
	}
	return CString(iniFile, (int)(posEnd - iniFile));
}

CSettingsProvider& CSettingsProvider::This() {
	// P3 defense-in-depth (audit Bug D): the lazy init was
	// unchecked, so two threads racing the first call could
	// construct two instances (one leaks). std::call_once
	// makes the init thread-safe; the instance is still
	// intentionally leaked (no reset hook exists).
	static std::once_flag flag;
	std::call_once(flag, []() { sm_instance = new CSettingsProvider(); });
	return *sm_instance;
}

float* CSettingsProvider::ColorCorrectionAmounts() { 
	return (m_fColorCorrections[0] < 0) ? COLOR_CORR_DEFAULT_FACTORS : m_fColorCorrections;
}

CSettingsProvider::CSettingsProvider(void) {
	// parse command line to find the process startup path
	LPTSTR pCmdLine = ::GetCommandLine();
	LPTSTR pStart = pCmdLine;
	bool bQuot = false;
	if (pCmdLine[0] == _T('"')) {
		pStart++;
		bQuot = true;
	}
	LPTSTR pEnd = pStart;
	int nLastIdx = -1;
	int nIdx = 0;
	while (((bQuot && *pEnd != _T('"')) || (!bQuot && *pEnd != _T(' '))) && *pEnd != 0) {
		if (*pEnd == _T('\\')) {
			nLastIdx = nIdx;
		}
		pEnd++;
		nIdx++;
	}

	if (nIdx > 0 && nLastIdx > 0) {
		m_sEXEPath = CString(pStart, nLastIdx+1);
	} else {
		m_sEXEPath = _T(".\\");
	}

	// Check if a custom INI file name is specified on the command line
	m_sIniFileTitle = DEFAULT_INI_FILE_NAME;
	CString customIniFileName = ParseCommandLineForIniName(pEnd);
	if (!customIniFileName.IsEmpty() && customIniFileName.FindOneOf(_T("/\\")) == -1)
	{
		if (customIniFileName.GetLength() < 4 || customIniFileName.Right(4) != _T(".ini"))
			customIniFileName = customIniFileName + _T(".ini");
		m_sIniFileTitle = customIniFileName;
	}
	else if (!customIniFileName.IsEmpty())
	{
		// F-L66: a custom INI name containing '/' or '\' is still
		// rejected (path-traversal defence) and falls back to the
		// default INI, but the rejection is now logged instead of
		// silent (log-only, per the Q14 decision).
		CString sLog;
		sLog.Format(_T("JPEGView: ignoring custom INI file name \"%s\" from the command line because it contains a path separator; using the default INI file\n"), (LPCTSTR)customIniFileName);
		::OutputDebugString(sLog);
	}

	// Global INI file (at EXE location)
	m_sIniNameGlobal = m_sEXEPath + m_sIniFileTitle; // use current dir as startup path
	if (!customIniFileName.IsEmpty() && ::GetFileAttributes(m_sIniNameGlobal) == INVALID_FILE_ATTRIBUTES)
		m_sIniNameGlobal = m_sEXEPath + DEFAULT_INI_FILE_NAME;

	// Read if the user INI file shall be used
	m_bUserINIExists = false;
	m_bUserINITemplateFailed = false;
	m_pIniGlobalSectionBuffer = NULL;
	m_pIniUserSectionBuffer = NULL;
	m_pGlobalKeys = NULL;
	m_pUserKeys = NULL;
	m_sIniNameUser = m_sIniNameGlobal;
	m_bStoreToEXEPath = GetBool(_T("StoreToEXEPath"), true);

	if (!m_bStoreToEXEPath) {
		// User INI file
		m_sIniNameUser = CString(Helpers::JPEGViewAppDataPath()) + m_sIniFileTitle;
		m_bUserINIExists = (::GetFileAttributes(m_sIniNameUser) != INVALID_FILE_ATTRIBUTES);
	} else {
		// R-13: the shipped default flipped from false to true, so an
		// upgrader who used to keep settings in AppData would silently
		// start from defaults. On the first run under the new default
		// (no EXE-dir INI exists, so the true above came from the
		// default, not from a file) with an AppData INI present, copy
		// it to the EXE dir and log the source. The destination check
		// also protects an existing EXE-dir INI from being overwritten:
		// that file may hold settings of its own, and merging two INIs
		// is out of scope here. The lookup maps are reset after the
		// copy so this run already reads the migrated file instead of
		// the empty map loaded from the missing EXE-dir INI above.
		// NOTE: the AppData path must be captured before the redirect
		// below, because SetJPEGViewAppDataPath overwrites the static
		// buffer JPEGViewAppDataPath returns.
		CString sAppDataIni = CString(Helpers::JPEGViewAppDataPath()) + m_sIniFileTitle;
		// F-H08: capture the AppData KeyMap path here too, for the same
		// reason (see the NOTE above): after the redirect below,
		// JPEGViewAppDataPath() returns the EXE dir.
		CString sAppDataKeyMap = CString(Helpers::JPEGViewAppDataPath()) + _T("KeyMap.txt");
		Helpers::SetJPEGViewAppDataPath(m_sEXEPath);
		if (::GetFileAttributes(m_sIniNameUser) == INVALID_FILE_ATTRIBUTES &&
			::GetFileAttributes(sAppDataIni) != INVALID_FILE_ATTRIBUTES &&
			::CopyFile(sAppDataIni, m_sIniNameUser, TRUE)) {
			OutputDebugString(CString(_T("JPEGView: migrated user INI from AppData: ")) + sAppDataIni + _T("\n"));
			delete m_pGlobalKeys;
			delete m_pUserKeys;
			delete[] m_pIniGlobalSectionBuffer;
			delete[] m_pIniUserSectionBuffer;
			m_pGlobalKeys = NULL;
			m_pUserKeys = NULL;
			m_pIniGlobalSectionBuffer = NULL;
			m_pIniUserSectionBuffer = NULL;
			m_bUserINIExists = true;
			// F-M31(a): stamp StoreToEXEPath=true on the migrated copy.
			// The migration is a verbatim CopyFile, so an AppData INI
			// that explicitly wrote false would otherwise make the next
			// start fall back to AppData mode. WriteBool writes to
			// m_sIniNameUser, which is the EXE-dir path here, and the
			// lookup maps were just reset, so later reads see the
			// stamped value. A failed stamp only degrades the next
			// start's (a) behaviour, so it is only logged.
			if (!WriteBool(_T("StoreToEXEPath"), true)) {
				OutputDebugString(CString(_T("JPEGView: failed to stamp StoreToEXEPath=true on migrated INI: ")) + m_sIniNameUser + _T("\n"));
			}
			// F-M31(b): rename the AppData original so it can no longer
			// resurrect stale settings if the EXE INI is flipped back to
			// false. Rename, not delete: the file stays findable by the
			// user, and the provider only recognises JPEGView.ini.
			if (!::MoveFileEx(sAppDataIni, sAppDataIni + _T(".migrated"), MOVEFILE_REPLACE_EXISTING)) {
				OutputDebugString(CString(_T("JPEGView: failed to rename migrated AppData INI to .migrated: ")) + sAppDataIni + _T("\n"));
			}
		}
		// F-H08: migrate a custom KeyMap.txt from AppData on the same
		// terms as the INI above (only when no EXE-dir KeyMap.txt exists
		// yet, so an existing one is never overwritten). Without this,
		// the redirect made CKeyMap look in the EXE dir first and the
		// AppData KeyMap was silently discarded. Independent of the INI
		// migration above: an upgrader may already have an EXE-dir INI
		// and still own an AppData-only KeyMap.
		if (::GetFileAttributes(m_sEXEPath + _T("KeyMap.txt")) == INVALID_FILE_ATTRIBUTES &&
			::GetFileAttributes(sAppDataKeyMap) != INVALID_FILE_ATTRIBUTES &&
			::CopyFile(sAppDataKeyMap, m_sEXEPath + _T("KeyMap.txt"), TRUE)) {
			OutputDebugString(CString(_T("JPEGView: migrated user KeyMap from AppData: ")) + sAppDataKeyMap + _T("\n"));
			// F-M31(b): same orphan handling as the INI above (Q11):
			// rename the AppData original so it cannot resurrect.
			if (!::MoveFileEx(sAppDataKeyMap, sAppDataKeyMap + _T(".migrated"), MOVEFILE_REPLACE_EXISTING)) {
				OutputDebugString(CString(_T("JPEGView: failed to rename migrated AppData KeyMap to .migrated: ")) + sAppDataKeyMap + _T("\n"));
			}
		}
	}

	// OCR 快捷键：默认 Ctrl+Q。KeyMap 会用它替换 KeyMap.txt 中对 IDM_OCR 的映射，
	// 因此用户改快捷键只需改 INI，不必去找 KeyMap.txt。
	// 必须放在 m_bUserINIExists 赋值之后，否则 GetString 永远查不到用户 INI。
	m_sOcrShortcut = GetString(_T("OcrShortcut"), _T("Ctrl+Q"));

	// OCR 语言优先级：默认中文在前，因为 Windows 的中文引擎本身能读英文和数字，
	// 反过来英文引擎完全读不出汉字。系统装了别的 OCR 语言包会自动追加在后面，
	// 所以这里只是排序，不是白名单。
	m_sOcrLanguages = GetString(_T("OcrLanguages"), _T("zh-CN,zh-TW,en-US"));

	// Get "My documents" path
	CString sMyDocumentsFolder;
	LPTSTR lpFolderBuffer = sMyDocumentsFolder.GetBuffer(MAX_PATH);
	::SHGetFolderPath(NULL, CSIDL_PERSONAL, NULL, SHGFP_TYPE_CURRENT, lpFolderBuffer);
	sMyDocumentsFolder.ReleaseBuffer();

	// Get "My pictures" path
	CString sMyPicturesFolder;
	LPTSTR lpPicturesBuffer = sMyPicturesFolder.GetBuffer(MAX_PATH);
	::SHGetFolderPath(NULL, CSIDL_MYPICTURES, NULL, SHGFP_TYPE_CURRENT, lpPicturesBuffer);
	sMyPicturesFolder.ReleaseBuffer();

	// Read settings that can be written with SaveSettings()
	ReadWriteableINISettings();

	m_bAutoFullScreen = GetString(_T("ShowFullScreen"), _T("")).CompareNoCase(_T("auto")) == 0;
	m_bShowFullScreen = m_bAutoFullScreen ? true : GetBool(_T("ShowFullScreen"), false);
	m_bShowEXIFDateInTitle = GetBool(_T("ShowEXIFDateInTitle"), true);
	m_bShowFullPathInTitle = GetBool(_T("ShowFilePathInTitle"), false);
	m_bShowHistogram = GetBool(_T("ShowHistogram"), false);
	m_bShowJPEGComments = GetBool(_T("ShowJPEGComments"), true);
	m_bShowBottomPanel = GetBool(_T("ShowBottomPanel"), true);
	m_bShowZoomNavigator = GetBool(_T("ShowZoomNavigator"), true);
	m_fBlendFactorNavPanel = (float)GetDouble(_T("BlendFactorNavPanel"), 0.5, 0.0, 1.0);
	m_fScaleFactorNavPanel = (float)GetDouble(_T("ScaleFactorNavPanel"), 1.0, 0.8, 2.5);

	CString sCPU = GetString(_T("CPUType"), _T("AutoDetect"));
	if (sCPU.CompareNoCase(_T("Generic")) == 0) {
		m_eCPUAlgorithm = Helpers::CPU_Generic;
	}
	else if (sCPU.CompareNoCase(_T("MMX")) == 0) {
		m_eCPUAlgorithm = Helpers::CPU_MMX;
	}
	else if (sCPU.CompareNoCase(_T("SSE")) == 0) {
		m_eCPUAlgorithm = Helpers::CPU_SSE;
	}
	else if (sCPU.CompareNoCase(_T("AVX2")) == 0) {
		m_eCPUAlgorithm = Helpers::CPU_AVX2;
	}
	else {
		m_eCPUAlgorithm = Helpers::ProbeCPU();
	}
	// E15: the resample pool used to top out at 4 cores, so 8/16-core machines
	// only ever used 4. The cap is now 16 (explicit setting or auto-detect).
	m_nNumCores = GetInt(_T("CPUCoresUsed"), 0, 0, 16);
	if (m_nNumCores == 0) {
		m_nNumCores = Helpers::NumCoresPerPhysicalProc();
		if (m_nNumCores > 16) m_nNumCores = 16;
	}

	// B2 (decision 2026-11-08): the pixel cap is OFF by default. The shipped
	// ini no longer sets MaxImagePixelsMP, and an absent key (0) means "no
	// pixel cap"; the hard byte cap MAX_IMAGE_BYTES is still enforced by
	// every decoder, so the allocation stays bounded. A value of 1..4096 MP
	// restores an explicit cap.
	// A1-5: compute in 64-bit, then clamp to SIZE_MAX. On Win32 size_t is
	// 32-bit, so 4096*1024*1024 (= 2^32) used to wrap to 0 and every image
	// was wrongly rejected as over the size limit.
	int nMaxImagePixelsMP = GetInt(_T("MaxImagePixelsMP"), 0, 0, 4096);
	if (nMaxImagePixelsMP <= 0) {
		m_nMaxImagePixels = (size_t)-1;
	} else {
		unsigned __int64 v = (unsigned __int64)nMaxImagePixelsMP * 1024 * 1024;
		m_nMaxImagePixels = (v > (size_t)-1) ? (size_t)-1 : (size_t)v;
	}

	CString sDownSampling = GetString(_T("DownSamplingFilter"), _T("BestQuality"));
	if (sDownSampling.CompareNoCase(_T("NoAliasing")) == 0) {
		m_eDownsamplingFilter = Filter_Downsampling_No_Aliasing;
	}
	else if (sDownSampling.CompareNoCase(_T("Narrow")) == 0) {
		m_eDownsamplingFilter = Filter_Downsampling_Narrow;
	}
	else {
		m_eDownsamplingFilter = Filter_Downsampling_Best_Quality;
	}

	m_bNavigateMouseWheel = GetBool(_T("NavigateWithMouseWheel"), true);
	m_dMouseWheelZoomSpeed = GetDouble(_T("MouseWheelZoomSpeed"), 1.0, 0.1, 10);

	CString sDeleteConfirmation = GetString(_T("DeleteConfirmation"), _T("OnlyWhenNoRecycleBin"));
	if (sDeleteConfirmation.CompareNoCase(_T("OnlyWhenNoRecycleBin")) == 0) {
		m_eDeleteConfirmation = Helpers::DC_OnlyWhenNoRecycleBin;
	}
	else if (sDeleteConfirmation.CompareNoCase(_T("Never")) == 0) {
		m_eDeleteConfirmation = Helpers::DC_Never;
	}
	else if (sDeleteConfirmation.CompareNoCase(_T("Always")) == 0) {
		m_eDeleteConfirmation = Helpers::DC_Always;
	}
	else {
		// F-L51: an unrecognised value falls back to the documented
		// default (confirm only when there is no Recycle Bin)
		// instead of silently confirming every delete; the illegal
		// value is logged.
		CString sLog;
		sLog.Format(_T("JPEGView: ignoring illegal DeleteConfirmation value \"%s\"; using \"OnlyWhenNoRecycleBin\"\n"), (LPCTSTR)sDeleteConfirmation);
		::OutputDebugString(sLog);
		m_eDeleteConfirmation = Helpers::DC_OnlyWhenNoRecycleBin;
	}

	m_nMaxSlideShowFileListSize = GetInt(_T("MaxSlideShowFileListSizeKB"), 200, 100, 10000);
	m_nSlideShowEffectTimeMs = GetInt(_T("SlideShowEffectTime"), 250, 100, 5000); // F1: 250, the shipped ini value
	m_bForceGDIPlus = GetBool(_T("ForceGDIPlus"), false);
	m_bSingleInstance = GetBool(_T("SingleInstance"), false);
	m_bSingleFullScreenInstance = GetBool(_T("SingleFullScreenInstance"), true);
	m_nJPEGSaveQuality = GetInt(_T("JPEGSaveQuality"), 85, 0, 100);
	// F-H09: chroma subsampling for JPEG saves. The value is validated at
	// the use site (SaveImage.cpp): 444 and 422 are honoured, anything
	// else falls back to 420, the historical behaviour.
	m_nJPEGSaveSubsampling = GetInt(_T("JPEGSaveSubsampling"), 420, 400, 444);
	m_nWEBPSaveQuality = GetInt(_T("WEBPSaveQuality"), 85, 0, 100);
	m_nJXLSaveQuality = GetInt(_T("JXLSaveQuality"), 85, 0, 100);
	// A1: lossy JP2 used a fixed 10:1 rate; expose it like the other save
	// qualities. 1 = best quality, 100 = smallest file. Lossless JP2 ignores it.
	m_nJP2LossyRate = GetInt(_T("JP2LossyRate"), 10, 1, 100);
	m_sDefaultSaveFormat = GetString(_T("DefaultSaveFormat"), _T("jpg"));
	m_sFilesProcessedByWIC = GetString(_T("FilesProcessedByWIC"), _T("*.wdp;*.mdp;*.hdp;*.jxr;*.dds"));
	m_sFileEndingsRAW = GetString(_T("FileEndingsRAW"), _T("*.pef;*.dng;*.crw;*.nef;*.cr2;*.mrw;*.rw2;*.orf;*.x3f;*.arw;*.kdc;*.nrw;*.dcr;*.sr2;*.srf;*.raf;*.kc2;*.erf;*.3fr;*.raw;*.mef;*.mos;*.mdc;*.cr3;*.srw"));
	m_sFileEndingsExtra = GetString(_T("FileEndingsExtra"), _T(""));
	m_nDisplayFullSizeRAW = GetInt(_T("DisplayFullSizeRAW"), 2, 0, 3);
	// GainMapDefault: 0 = open gain-map images in SDR, 1 = open in HDR (default).
	m_nGainMapDefault = GetInt(_T("GainMapDefault"), 1, 0, 1);
	m_bCreateParamDBEntryOnSave = GetBool(_T("CreateParamDBEntryOnSave"), true);
	m_bWrapAroundFolder = GetBool(_T("WrapAroundFolder"), true);
	m_bFlashWindowAlert = GetBool(_T("FlashWindowAlert"), true);
	m_bBeepSoundAlert = GetBool(_T("BeepSoundAlert"), false);  // don't make it default on... too much sound feedback is pretty annoying
	m_bWindowBorderlessOnStartup = GetBool(_T("WindowBorderlessOnStartup"), false);
	m_bWindowAlwaysOnTopOnStartup = GetBool(_T("WindowAlwaysOnTopOnStartup"), false);
	m_zoomPauseFactor = GetInt(_T("ZoomPausePercent"), 100, 0, 6553500) / 100.0;  // can't have a % larger than the MAX_IMAGE_DIMENSION %, and convert to a scale factor (double/double division) only once
	m_bSaveWithoutPrompt = GetBool(_T("OverwriteOriginalFileWithoutSaveDialog"), false);
	m_bCropWithoutPromptLosslessJPEG = GetBool(_T("CropWithoutPromptLosslessJPEG"), false);
	m_bAllowFileDeletion = GetBool(_T("AllowFileDeletion"), true);
	m_bExchangeXButtons = GetBool(_T("ExchangeXButtons"), true);
	m_bAutoRotateEXIF = GetBool(_T("AutoRotateEXIF"), true);
	// Default on: phones and most cameras that do not shoot sRGB write Display P3
	// or Adobe RGB, and without the conversion those pictures display washed out.
	// Files that already carry an sRGB profile are detected and skipped, so the
	// common case costs one profile parse; only wide gamut files pay the
	// full-resolution lcms2 pass.
	m_bUseEmbeddedColorProfiles = GetBool(_T("UseEmbeddedColorProfiles"), true);
	m_nDisplayMonitor = GetInt(_T("DisplayMonitor"), -1, -1, 16);
	m_dAutoContrastAmount = GetDouble(_T("AutoContrastCorrectionAmount"), 0.5, 0.0, 1.0);
	m_dAutoBrightnessAmount = GetDouble(_T("AutoBrightnessCorrectionAmount"), 0.2, 0.0, 1.0);
	m_sLandscapeModeParams = GetString(_T("LandscapeModeParams"), _T("-1 -1 -1 -1 0.5 1.0 0.75 0.4 -1 -1 -1 -1")); // F1: 12th value (saturation) was missing
	m_bLandscapeMode = GetBool(_T("LandscapeMode"), false);
	m_sCopyRenamePattern = GetString(_T("CopyRenamePattern"), _T(""));
	m_defaultWindowRect = GetRect(_T("DefaultWindowRect"), CRect(0, 0, 0, 0));
	m_stickyWindowRect = GetRect(_T("StickyWindowRect"), CRect(0, 0, 0, 0));
	m_bDefaultMaximized = false;
	m_bDefaultWndToImage = false;
	m_bStickyWindowSize = false;
	m_bExplicitWindowRect = false;
	if (m_defaultWindowRect.IsRectEmpty()) {
		CString sAuto = GetString(_T("DefaultWindowRect"), _T("image")); // F1: "image", the shipped ini value (F-L47)
		if (sAuto.CompareNoCase(_T("max")) == 0) {
			m_bDefaultMaximized = true;
		}
		else if (sAuto.CompareNoCase(_T("image")) == 0) {
			m_bDefaultWndToImage = true;
		}
		else if (sAuto.CompareNoCase(_T("sticky")) == 0) {
			m_bStickyWindowSize = true;
			m_bExplicitWindowRect = !m_stickyWindowRect.IsRectEmpty();
		}
	}
	else {
		m_bExplicitWindowRect = true;
	}

	m_colorBackground = GetColor(_T("BackgroundColor"), 0);
	m_colorGUI = GetColor(_T("GUIColor"), RGB(243, 242, 231));
	m_colorHighlight = GetColor(_T("HighlightColor"), RGB(255, 205, 0));
	m_colorSelected = GetColor(_T("SelectionColor"), RGB(255, 205, 0));
	m_colorSlider = GetColor(_T("SliderColor"), RGB(255, 0, 80));
	m_colorFileName = GetColor(_T("FileNameColor"), RGB(255, 255, 255)); // F1: white, the shipped ini value
	m_colorTransparency = GetColor(_T("TransparencyColor"), m_colorBackground);

	m_defaultGUIFont = GetString(_T("DefaultGUIFont"), _T("Default"));
	m_fileNameFont = GetString(_T("FileNameFont"), _T("Default"));

	CString sUnsharpMaskParams = GetString(_T("UnsharpMaskParameters"), _T(""));
	float fRadius, fAmount, fThreshold;
	// P1-32: %f accepts "nan"/"inf", and those values poison the filter.
	if (_stscanf(sUnsharpMaskParams, _T(" %f %f %f "), &fRadius, &fAmount, &fThreshold) == 3
		&& _finite(fRadius) && _finite(fAmount) && _finite(fThreshold)) {
		m_unsharpMaskParms.Radius = fRadius;
		m_unsharpMaskParms.Amount = fAmount;
		m_unsharpMaskParms.Threshold = fThreshold;
	}
	else {
		m_unsharpMaskParms.Radius = 1.0;
		m_unsharpMaskParms.Amount = 1.0;
		m_unsharpMaskParms.Threshold = 4.0;
	}
	m_bRTShowGridLines = GetBool(_T("RTShowGridLines"), true);
	m_bRTAutoCrop = GetBool(_T("RTAutoCrop"), true);
	m_bRTPreserveAspectRatio = GetBool(_T("RTPreserveAspectRatio"), true);
	m_sFileNameFormat = GetString(_T("FileNameFormat"), _T("%index%  %filepath%")); // F1: two spaces, as in the ini
	m_sFileNameFormat = ReplacePlaceholdersFileNameFormat(m_sFileNameFormat);
	m_bReloadWhenDisplayedImageChanged = GetBool(_T("ReloadWhenDisplayedImageChanged"), true);
	m_bAllowEditGlobalSettings = GetBool(_T("AllowEditGlobalSettings"), false);
	m_dPrintMargin = GetDouble(_T("PrintMargin"), 1.0, 0.0, 100.0);
	m_dDefaultPrintWidth = GetDouble(_T("PrintWidth"), -15.0, -1000, 1000);

	m_sIniEditor = GetString(_T("IniEditor"), _T("notepad"));
	if (m_sIniEditor.CompareNoCase(_T("notepad")) == 0) {
		m_eIniEditor = Helpers::INI_Notepad;
	}
	else if (m_sIniEditor.CompareNoCase(_T("system")) == 0) {
		m_eIniEditor = Helpers::INI_System;
	}
	else {
		m_eIniEditor = Helpers::INI_Custom;
	}

	CString sUnit = GetString(_T("Units"), _T("auto"));
	if (sUnit.CompareNoCase(_T("english")) == 0) {
		m_eMeasureUnit = Helpers::MU_English;
	}
	else if (sUnit.CompareNoCase(_T("metric")) == 0) {
		m_eMeasureUnit = Helpers::MU_Metric;
	}
	else {
		// F-L51: "auto" and anything unrecognised both follow the
		// locale; a garbage value no longer silently forces metric.
		// The illegal value is logged.
		if (sUnit.CompareNoCase(_T("auto")) != 0) {
			CString sLog;
			sLog.Format(_T("JPEGView: ignoring illegal Units value \"%s\"; using the locale default\n"), (LPCTSTR)sUnit);
			::OutputDebugString(sLog);
		}
		TCHAR buffer[2];
		::GetLocaleInfo(LOCALE_USER_DEFAULT, LOCALE_IMEASURE, (LPTSTR)&buffer, 2);
		buffer[1] = 0;
		m_eMeasureUnit = (buffer[0] == _T('1')) ? Helpers::MU_English : Helpers::MU_Metric;
	}

	m_minimalWindowSize = GetSize(_T("MinimalWindowSize"), CSize(320, 240));
	m_minimalDisplayTime = GetInt(_T("MinimalDisplayTime"), 0, 0, 1000);
	m_userCropAspectRatio = GetSize(_T("UserCropAspectRatio"), CSize(14, 11)); // F1: 14 11, the shipped ini value
	if (m_userCropAspectRatio.cx <= 0 || m_userCropAspectRatio.cy <= 0) {
		m_userCropAspectRatio = CSize(1, 1);
	}

	m_sWallpaperPath = GetString(_T("WallpaperPath"), _T("%temp%"));
	if (m_sWallpaperPath == _T("%temp%")) {
		TCHAR tempPath[MAX_PATH];
		tempPath[0] = 0;
		::GetTempPath(MAX_PATH, tempPath);
		m_sWallpaperPath = tempPath;
	}
	else {
		TCHAR buffer[MAX_PATH];
		if (::ExpandEnvironmentStrings(m_sWallpaperPath, (LPTSTR)buffer, MAX_PATH)) {
			m_sWallpaperPath = buffer;
		}
	}

	m_bSkipFileOpenDialogOnStartup = GetBool(_T("SkipFileOpenDialogOnStartup"), false);

	m_sLanguage = GetString(_T("Language"), _T("auto"));
	m_sGPSMapProvider = GetString(_T("GPSMapProvider"), _T("https://opentopomap.org/#marker=15/{lat}/{lng}"));

	m_sACCExclude = GetString(_T("ACCExclude"), _T("")); 
	m_sACCExclude.Replace(_T("%mydocuments%"), sMyDocumentsFolder);
	m_sACCExclude.Replace(_T("%mypictures%"), sMyPicturesFolder);
	m_sACCInclude = GetString(_T("ACCInclude"), _T("")); 
	m_sACCInclude.Replace(_T("%mydocuments%"), sMyDocumentsFolder);
	m_sACCInclude.Replace(_T("%mypictures%"), sMyPicturesFolder);
	m_sLDCExclude = GetString(_T("LDCExclude"), _T(""));
	m_sLDCExclude.Replace(_T("%mydocuments%"), sMyDocumentsFolder);
	m_sLDCExclude.Replace(_T("%mypictures%"), sMyPicturesFolder);
	m_sLDCInclude = GetString(_T("LDCInclude"), _T(""));
	m_sLDCInclude.Replace(_T("%mydocuments%"), sMyDocumentsFolder);
	m_sLDCInclude.Replace(_T("%mypictures%"), sMyPicturesFolder);

	CString sColorCorrections = GetString(_T("ColorCorrection"), _T(""));
	bool bValidColorCorrections = false;
	if (sColorCorrections.GetLength() > 0 &&
		_stscanf(sColorCorrections, _T("R: %f G: %f B: %f C: %f M: %f Y: %f"), 
		&m_fColorCorrections[0], &m_fColorCorrections[1], &m_fColorCorrections[2],
		&m_fColorCorrections[3], &m_fColorCorrections[4], &m_fColorCorrections[5]) == 6) {
		// P1-32: %f accepts "nan"/"inf"; the min/max clamp below does not
		// reliably normalise NaN, so require finite values.
		bValidColorCorrections = true;
		for (int i = 0; i < 6; i++) {
			if (!_finite(m_fColorCorrections[i])) bValidColorCorrections = false;
		}
	}
	if (bValidColorCorrections) {
		for (int i = 0; i < 6; i++) {
			m_fColorCorrections[i] = min(1.0f, max(0.0f, m_fColorCorrections[i]));
		}
	} else {
		for (int i = 0; i < 6; i++) {
			m_fColorCorrections[i] = -1;
		}
	}

	m_DefaultFixedCropSize = GetSize(_T("DefaultFixedCropSize"), CSize(320, 200));

	// read all user commands
	// F-L56: tolerate up to 4 consecutive empty keys (a gap no longer
	// truncates the list) and stop at index 64 at the latest.
	CString sCmd;
	int nIndex = 0;
	int nGapIndex = 0;
	do {
		CString sKey;
		sKey.Format(_T("UserCmd%d"), nIndex++);
		sCmd = GetString(sKey, _T(""));
		if (sCmd.GetLength() > 0) {
			CUserCommand* pUserCmd = new CUserCommand(nIndex - 1, sCmd, true);
			if (pUserCmd->IsValid()) {
				m_userCommands.push_back(pUserCmd);
			}
			nGapIndex = 0;
		} else {
			nGapIndex++;
		}
	} while (nGapIndex <= 3 && nIndex < 64);

	// read all open with commands
	// F-L56: same rule as the UserCmd loop above: tolerate up to 4
	// consecutive empty keys, stop at index 64 at the latest.
	// "[deleted]" markers still count as present (nGapIndex = 0).
	nIndex = 0;
	m_nNextOpenWithIndex = 0;
	nGapIndex = 0;
	do {
		CString sKey;
		sKey.Format(_T("OpenWith%d"), nIndex++);
		sCmd = GetString(sKey, _T(""));
		if (!sCmd.IsEmpty()) {
			if (sCmd != _T("[deleted]")) {
				CUserCommand* pOpenWithCmd = new CUserCommand(nIndex - 1, sCmd, false);
				if (pOpenWithCmd->IsValid()) {
					m_openWithCommands.push_back(pOpenWithCmd);
				}
			}
			m_nNextOpenWithIndex = nIndex;
			nGapIndex = 0;
		} else {
			nGapIndex++;
		}
	} while (nGapIndex <= 3 && nIndex < 64);
	
}

CImageProcessingParams CSettingsProvider::LandscapeModeParams(const CImageProcessingParams& templParams) {
	const float cfUndefined = -1;
	const int cnParams = 12;
	float fParams[cnParams];
	for (int i = 0; i < cnParams; i++) fParams[i] = cfUndefined;
	_stscanf(m_sLandscapeModeParams, _T("%f %f %f %f %f %f %f %f %f %f %f %f"), &fParams[0], &fParams[1], &fParams[2], 
		&fParams[3], &fParams[4], &fParams[5], &fParams[6], &fParams[7], &fParams[8], &fParams[9], &fParams[10], &fParams[11]);
	// P1-32: "nan"/"inf" are parsed by %f and would otherwise replace the
	// template value; treat them like an omitted parameter.
	for (int i = 0; i < cnParams; i++) {
		if (!_finite(fParams[i])) fParams[i] = cfUndefined;
	}
	return CImageProcessingParams(
		(fParams[0] == cfUndefined) ? templParams.Contrast : fParams[0],
		(fParams[1] == cfUndefined) ? templParams.Gamma : fParams[1],
		(fParams[11] == cfUndefined) ? templParams.Saturation : fParams[11],
		(fParams[2] == cfUndefined) ? templParams.Sharpen : fParams[2],
		(fParams[3] == cfUndefined) ? templParams.ColorCorrectionFactor : fParams[3],
		(fParams[4] == cfUndefined) ? templParams.ContrastCorrectionFactor : fParams[4],
		(fParams[5] == cfUndefined) ? templParams.LightenShadows : fParams[5],
		(fParams[6] == cfUndefined) ? templParams.DarkenHighlights : fParams[6],
		(fParams[7] == cfUndefined) ? templParams.LightenShadowSteepness : fParams[7],
		(fParams[8] == cfUndefined) ? templParams.CyanRed : fParams[8],
		(fParams[9] == cfUndefined) ? templParams.MagentaGreen : fParams[9],
		(fParams[10] == cfUndefined) ? templParams.YellowBlue : fParams[10]);
}

void CSettingsProvider::ReadWriteableINISettings() {
	m_dContrast = GetDouble(_T("Contrast"), 0.0, -0.5, 0.5);
	m_dGamma = GetDouble(_T("Gamma"), 1.0, 0.1, 10.0);
	m_dSaturation = GetDouble(_T("Saturation"), 1.0, 0.0, 2.0);
	m_dSharpen = GetDouble(_T("Sharpen"), 0.3, 0.0, 0.5);
	m_dCyanRed = GetDouble(_T("CyanRed"), 0.0, -1.0, 1.0);
	m_dMagentaGreen = GetDouble(_T("MagentaGreen"), 0.0, -1.0, 1.0);
	m_dYellowBlue = GetDouble(_T("YellowBlue"), 0.0, -1.0, 1.0);
	m_bAutoContrastCorrection = GetBool(_T("AutoContrastCorrection"), false);
	m_bLocalDensityCorrection = GetBool(_T("LocalDensityCorrection"), false);
	m_dBrightenShadows = GetDouble(_T("LDCBrightenShadows"), 0.5, 0.0, 1.0);
	m_dDarkenHighlights = GetDouble(_T("LDCDarkenHighlights"), 0.25, 0.0, 1.0);
	m_dBrightenShadowsSteepness = GetDouble(_T("LDCBrightenShadowsSteepness"), 0.5, 0.0, 1.0);
	CString sNavigation = GetString(_T("FolderNavigation"), _T("LoopFolder"));
	if (sNavigation.CompareNoCase(_T("LoopSameFolderLevel")) == 0) {
		m_eNavigation = Helpers::NM_LoopSameDirectoryLevel;
	}
	else if (sNavigation.CompareNoCase(_T("LoopSubFolders")) == 0) {
		m_eNavigation = Helpers::NM_LoopSubDirectories;
	}
	else {
		m_eNavigation = Helpers::NM_LoopDirectory;
	}
	CString sSorting = GetString(_T("FileDisplayOrder"), _T("FileName"));
	if (sSorting.CompareNoCase(_T("CreationDate")) == 0) {
		m_eSorting = Helpers::FS_CreationTime;
	}
	else if (sSorting.CompareNoCase(_T("FileName")) == 0) {
		m_eSorting = Helpers::FS_FileName;
	}
	else if (sSorting.CompareNoCase(_T("Random")) == 0) {
		m_eSorting = Helpers::FS_Random;
	}
	else if (sSorting.CompareNoCase(_T("FileSize")) == 0) {
		m_eSorting = Helpers::FS_FileSize;
	}
	else if (sSorting.CompareNoCase(_T("LastModTime")) == 0 || sSorting.CompareNoCase(_T("LastModDate")) == 0) {
		// F-L51: accept both spellings of the modification-time sort.
		// SaveSettings writes "LastModDate", so old INI files contain
		// that spelling; "LastModTime" is the matching alternative.
		m_eSorting = Helpers::FS_LastModTime;
	}
	else {
		// F-L51: an unrecognised value falls back to the documented
		// default ("FileName") instead of silently sorting by
		// modification time; the illegal value is logged.
		CString sLog;
		sLog.Format(_T("JPEGView: ignoring illegal FileDisplayOrder value \"%s\"; using \"FileName\"\n"), (LPCTSTR)sSorting);
		::OutputDebugString(sLog);
		m_eSorting = Helpers::FS_FileName;
	}
	m_bIsSortedAscending = GetBool(_T("FileSortAscending"), true);
	m_eAutoZoomMode = GetAutoZoomMode(_T("AutoZoomMode"), Helpers::ZM_FitToScreenNoZoom);
	m_eAutoZoomModeFullscreen = GetAutoZoomMode(_T("AutoZoomModeFullscreen"), m_eAutoZoomMode);
	m_bShowNavPanel = GetBool(_T("ShowNavPanel"), true);

	m_bHQRS = GetBool(_T("HighQualityResampling"), true);
	m_bDefaultSelectionMode = GetBool(_T("DefaultSelectionMode"), true);
	m_bShowFileName = GetBool(_T("ShowFileName"), false);
	m_bShowFileInfo = GetBool(_T("ShowFileInfo"), false);
	m_bKeepParams = GetBool(_T("KeepParameters"), false);
	m_eSlideShowTransitionEffect = Helpers::ConvertTransitionEffectFromString(GetString(_T("SlideShowTransitionEffect"), _T("")));
}

bool CSettingsProvider::SaveSettings(const CImageProcessingParams& procParams, 
									 EProcessingFlags eProcFlags,
									 Helpers::ENavigationMode eNavigationMode, Helpers::ESorting eFileSorting, bool isSortedAscending,
									 Helpers::EAutoZoomMode eAutoZoomMode, Helpers::EAutoZoomMode eAutoZoomModeFullScreen,
									 bool bShowNavPanel, bool bShowFileName, bool bShowFileInfo,
									 Helpers::ETransitionEffect eSlideShowTransitionEffect) {
	MakeSureUserINIExists();

	// F-H07: WritePrivateProfileString can fail (e.g. the EXE-dir INI is
	// not writable in an installed copy); collect the failures and
	// report them at the end instead of silently losing the settings.
	bool bWriteFailed = false;

	bWriteFailed = !WriteDouble(_T("Contrast"), procParams.Contrast) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("Gamma"), procParams.Gamma) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("Saturation"), procParams.Saturation) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("Sharpen"), procParams.Sharpen) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("CyanRed"), procParams.CyanRed) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("MagentaGreen"), procParams.MagentaGreen) || bWriteFailed;
	bWriteFailed = !WriteDouble(_T("YellowBlue"), procParams.YellowBlue) || bWriteFailed;
	bWriteFailed = !WriteBool(_T("AutoContrastCorrection"), GetProcessingFlag(eProcFlags, PFLAG_AutoContrast)) || bWriteFailed;
	bWriteFailed = !WriteBool(_T("LocalDensityCorrection"), GetProcessingFlag(eProcFlags, PFLAG_LDC)) || bWriteFailed;
	if (GetProcessingFlag(eProcFlags, PFLAG_LDC)) {
		bWriteFailed = !WriteDouble(_T("LDCBrightenShadows"), procParams.LightenShadows) || bWriteFailed;
		bWriteFailed = !WriteDouble(_T("LDCDarkenHighlights"), procParams.DarkenHighlights) || bWriteFailed;
		bWriteFailed = !WriteDouble(_T("LDCBrightenShadowsSteepness"), procParams.LightenShadowSteepness) || bWriteFailed;
	}

	LPCTSTR sNavigation = _T("LoopFolder");
	if (eNavigationMode == Helpers::NM_LoopSameDirectoryLevel) {
		sNavigation = _T("LoopSameFolderLevel");
	}
	else if (eNavigationMode == Helpers::NM_LoopSubDirectories) {
		sNavigation = _T("LoopSubFolders");
	}
	bWriteFailed = !WriteString(_T("FolderNavigation"), sNavigation) || bWriteFailed;

	LPCTSTR sSorting = _T("FileName");
	if (eFileSorting == Helpers::FS_CreationTime) {
		sSorting = _T("CreationDate");
	} else if (eFileSorting == Helpers::FS_LastModTime) {
		sSorting = _T("LastModDate");
	} else if (eFileSorting == Helpers::FS_Random) {
		sSorting = _T("Random");
	} else if (eFileSorting == Helpers::FS_FileSize) {
		sSorting = _T("FileSize");
	}
	bWriteFailed = !WriteString(_T("FileDisplayOrder"), sSorting) || bWriteFailed;

	bWriteFailed = !WriteBool(_T("FileSortAscending"), isSortedAscending) || bWriteFailed;

	bWriteFailed = !WriteString(_T("AutoZoomMode"), GetAutoZoomModeString(eAutoZoomMode)) || bWriteFailed;
	bWriteFailed = !WriteString(_T("AutoZoomModeFullscreen"), GetAutoZoomModeString(eAutoZoomModeFullScreen)) || bWriteFailed;

	bWriteFailed = !WriteBool(_T("ShowNavPanel"), bShowNavPanel) || bWriteFailed;

	bWriteFailed = !WriteBool(_T("HighQualityResampling"), GetProcessingFlag(eProcFlags, PFLAG_HighQualityResampling)) || bWriteFailed;
	bWriteFailed = !WriteBool(_T("KeepParameters"), GetProcessingFlag(eProcFlags, PFLAG_KeepParams)) || bWriteFailed;
	bWriteFailed = !WriteBool(_T("ShowFileName"), bShowFileName) || bWriteFailed;
	bWriteFailed = !WriteBool(_T("ShowFileInfo"), bShowFileInfo) || bWriteFailed;

	bWriteFailed = !WriteString(_T("SlideShowTransitionEffect"), Helpers::ConvertTransitionEffectToString(eSlideShowTransitionEffect)) || bWriteFailed;

	m_bUserINIExists = true;
	ReadWriteableINISettings();
	return !bWriteFailed;
}

bool CSettingsProvider::SaveCopyRenamePattern(const CString& sPattern) {
	MakeSureUserINIExists();

	m_sCopyRenamePattern = sPattern;
	bool bWritten = WriteString(_T("CopyRenamePattern"), sPattern);
	if (bWritten) {
		m_bUserINIExists = true;
	}
	return bWritten;
}

bool CSettingsProvider::SaveStickyWindowRect(CRect rect) {
	// F-H07: no write is attempted when the rect is unchanged or empty,
	// so clear any template failure left over from an earlier call:
	// the caller reads UserINITemplateFailed() after this call and must
	// not see a stale failure.
	m_bUserINITemplateFailed = false;
	if (rect != m_stickyWindowRect && !rect.IsRectEmpty()) {
		const int BUFF_SIZE = 64;
		TCHAR buff[BUFF_SIZE];
		_sntprintf(buff, BUFF_SIZE, _T("%d %d %d %d"), rect.left, rect.top, rect.right, rect.bottom);

		MakeSureUserINIExists();

		if (!WriteString(_T("StickyWindowRect"), buff)) {
			return false;
		}

		m_bUserINIExists = true;
	}
	return true;
}

bool CSettingsProvider::ExistsUserINI() {
	LPCTSTR sINIFileName = GetUserINIFileName();
	return ::GetFileAttributes(sINIFileName) != INVALID_FILE_ATTRIBUTES;
}

bool CSettingsProvider::CopyUserINIFromTemplate() {
	// F-M36: no EXE-mode early return. In EXE mode there is no
	// separate user INI (m_sIniNameUser == m_sIniNameGlobal), so a
	// missing EXE INI is now copied from the template instead of
	// silently doing nothing. The CreateDirectory below targets the
	// EXE dir, which already exists, and is harmless.
	LPCTSTR sINIFileName = GetUserINIFileName();
	::CreateDirectory(Helpers::JPEGViewAppDataPath(), NULL);
	return ::CopyFile(GetINITemplateName(), sINIFileName, TRUE) != FALSE;
}

void CSettingsProvider::UpdateUserSettings() {
	// F-M36: no EXE-mode early return. In EXE mode there is no
	// separate user INI (m_sIniNameUser == m_sIniNameGlobal), so the
	// body below operates on the EXE INI directly. Note: after the
	// new INI is swapped in, the in-memory lookup map still holds the
	// old file's contents, so new keys (added by the template) only
	// take effect at the next start. This is the same pre-existing
	// behaviour as in AppData mode (Q9: do not re-read the map here).
	CString sINIFileName = CString(GetUserINIFileName());
	::DeleteFile(sINIFileName + _T(".old"));
	if (!ExistsUserINI()) {
		// F-M36: consume the bool (F-H07 scenario: no write permission
		// under Program Files). On failure do not proceed to the .new
		// merge; just log it.
		if (!CopyUserINIFromTemplate()) {
			CString sLog;
			sLog.Format(_T("JPEGView: failed to create user INI file \"%s\" from template\n"), (LPCTSTR)sINIFileName);
			::OutputDebugString(sLog);
		}
		return;
	}

	const int BUFFER_LEN = 16000;
	TCHAR* buffer = new TCHAR[BUFFER_LEN];
	if (::GetPrivateProfileString(SECTION_NAME, NULL, _T(""), buffer, BUFFER_LEN, sINIFileName) == BUFFER_LEN - 2) {
		// buffer was too small, maybe INI file corrupt, do not touch
		delete[] buffer;
		return;
	}

	CString newINIFileName = sINIFileName + _T(".new");
	if (!::CopyFile(GetINITemplateName(), newINIFileName, FALSE)){
		delete[] buffer;
		return;
	}

	TCHAR* currentKey = buffer;
	while (*currentKey != 0) {
		CString value = GetString(currentKey, _T(""));
		if (!::WritePrivateProfileString(SECTION_NAME, currentKey, value, newINIFileName)) {
			delete[] buffer;
			return;
		}
		// go to next key
		while (*currentKey != 0) currentKey++;
		currentKey++;
	}

	delete[] buffer;
	// #45 (M-U9): swap the new INI into place with a single ReplaceFile
	// call, which is atomic. The old two-step MoveFile sequence could
	// lose the settings if the second move failed after the original
	// had already been moved away. The preconditions hold here: the
	// target exists (checked above) and the .new file is on the same
	// volume. The replaced file is kept as "<ini>.old", as before.
	if (!::ReplaceFile(sINIFileName, newINIFileName, sINIFileName + _T(".old"), REPLACEFILE_IGNORE_MERGE_ERRORS, NULL, NULL)) {
		CString sLog;
		sLog.Format(_T("JPEGView: failed to replace INI file \"%s\" with \"%s\" (error %u)\n"),
			(LPCTSTR)sINIFileName, (LPCTSTR)newINIFileName, (unsigned int)::GetLastError());
		::OutputDebugString(sLog);
	}
}

int CSettingsProvider::DeleteOpenWithCommand(CUserCommand* pCommand) {
	MakeSureUserINIExists();

	int index = 0;
	std::list<CUserCommand*>::iterator iter;
	for (iter = m_openWithCommands.begin( ); iter != m_openWithCommands.end( ); iter++ ) {
		if (*iter == pCommand)
			break;
		index++;
	}

	if (index < m_openWithCommands.size()) {
		CString sKey;
		sKey.Format(_T("OpenWith%d"), pCommand->GetIndex());

		// F-H07: a failed write must not remove the command from memory:
		// return -1 so the caller reports it and the list still matches
		// the disk.
		if (!WriteString(sKey, _T("[deleted]"))) {
			return -1;
		}

		m_openWithCommands.remove(pCommand);
		delete pCommand;

		m_bUserINIExists = true;
		return index;
	}

	return -1;
}

bool CSettingsProvider::AddOpenWithCommand(const CString& sCommandString) {
	MakeSureUserINIExists();

	CUserCommand* pNewCommand = new CUserCommand(m_nNextOpenWithIndex, sCommandString, false);
	m_openWithCommands.push_back(pNewCommand);

	CString sKey;
	sKey.Format(_T("OpenWith%d"), m_nNextOpenWithIndex);

	if (!WriteString(sKey, sCommandString)) {
		// F-H07: the write failed, roll back the in-memory insert so the
		// list still matches the disk; the index is not consumed.
		m_openWithCommands.remove(pNewCommand);
		delete pNewCommand;
		return false;
	}

	m_bUserINIExists = true;
	m_nNextOpenWithIndex++;
	return true;
}

bool CSettingsProvider::ChangeOpenWithCommand(CUserCommand* pCommand, const CString& sCommandString) {
	// F-L55: make sure the user INI file exists, like Add/Delete do.
	MakeSureUserINIExists();

	CUserCommand* pChangedCommand = new CUserCommand(pCommand->GetIndex(), sCommandString, false);
	m_openWithCommands.insert(std::find(m_openWithCommands.begin(), m_openWithCommands.end(), pCommand), pChangedCommand);
	m_openWithCommands.remove(pCommand);
	// F-H07: pCommand is deleted only after the write succeeds, so a
	// failed write can put it back (see below).

	CString sKey;
	sKey.Format(_T("OpenWith%d"), pChangedCommand->GetIndex());

	if (!WriteString(sKey, sCommandString)) {
		// F-H07: the write failed, roll back the in-memory swap so the
		// list still matches the disk.
		std::list<CUserCommand*>::iterator iterChanged = std::find(m_openWithCommands.begin(), m_openWithCommands.end(), pChangedCommand);
		m_openWithCommands.insert(iterChanged, pCommand);
		m_openWithCommands.remove(pChangedCommand);
		delete pChangedCommand;
		return false;
	}

	delete pCommand;

	// F-L55: the user INI file now exists, like Add/Delete record it.
	m_bUserINIExists = true;
	return true;
}

CString CSettingsProvider::ReplacePlaceholdersFileNameFormat(const CString& sFileNameFormat) {
	// needed because a file name may contains the original placeholders from INI file
	CString sNewString = sFileNameFormat;
	sNewString.Replace(_T("%filename%"), _T("<f>"));
	sNewString.Replace(_T("%filepath%"), _T("<p>"));
	sNewString.Replace(_T("%index%"), _T("<i>"));
	sNewString.Replace(_T("%zoom%"), _T("<z>"));
	sNewString.Replace(_T("%size%"), _T("<s>"));
	sNewString.Replace(_T("%filesize%"), _T("<l>"));
	return sNewString;
}

bool CSettingsProvider::MakeSureUserINIExists() {
	if (m_bStoreToEXEPath) {
		m_bUserINITemplateFailed = false;
		return true; // no user INI file needed
	}

	// Create JPEGView appdata directory and copy INI file if it does not exist.
	// CreateDirectory fails with ERROR_ALREADY_EXISTS when the directory
	// already exists; that is success, not failure.
	if (!::CreateDirectory(Helpers::JPEGViewAppDataPath(), NULL) && ::GetLastError() != ERROR_ALREADY_EXISTS) {
		m_bUserINITemplateFailed = true;
		return false;
	}
	if (::GetFileAttributes(m_sIniNameUser) == INVALID_FILE_ATTRIBUTES) {
		if (!::CopyFile(GetINITemplateName(), m_sIniNameUser, TRUE)) {
			m_bUserINITemplateFailed = true;
			return false;
		}
	}
	m_bUserINITemplateFailed = false;
	return true;
}

CString CSettingsProvider::GetINITemplateName() {
	// Russian ini/tpl files were removed: one ini/tpl for all languages,
	// so the template is always the plain JPEGView.ini.tpl. (The UI
	// strings-table lookup in GetStringTableFileName is untouched.)
	CString defaultGlobalIniName = m_sEXEPath + DEFAULT_INI_FILE_NAME;
	return defaultGlobalIniName + _T(".tpl");
}

LPCTSTR CSettingsProvider::ReadUserIniString(LPCTSTR key) {
	return ReadIniString(key, m_sIniNameUser, m_pUserKeys, m_pIniUserSectionBuffer);
}

LPCTSTR CSettingsProvider::ReadGlobalIniString(LPCTSTR key) {
	return ReadIniString(key, m_sIniNameGlobal, m_pGlobalKeys, m_pIniGlobalSectionBuffer);
}

LPCTSTR CSettingsProvider::ReadIniString(LPCTSTR key, LPCTSTR fileName, IniHashMap*& keyMap, TCHAR*& pBuffer) {
	if (keyMap == NULL) {
		keyMap = new IniHashMap();
		// fileName used to be ignored here in favour of m_sIniNameUser, so every
		// "global" lookup actually read the user INI once StoreToEXEPath redirected
		// m_sIniNameUser to AppData. The current constructor order happens to mask
		// it (the first lookup runs before the redirect), but the parameter is what
		// the two callers already pass and what the two maps are supposed to mean.
		ReadIniFile(fileName, keyMap, pBuffer);
	}
	hash_map<LPCTSTR, LPCTSTR, CHashCompareLPCTSTR>::const_iterator iter;
	iter = keyMap->find(key);
	if (iter == keyMap->end()) {
		return NULL; // not found
	}
	else {
		return iter->second;
	}
}

void CSettingsProvider::ReadIniFile(LPCTSTR fileName, IniHashMap* keyMap, TCHAR*& pBuffer) {
	int bufferSize = 1024 * 2;

	pBuffer = NULL;
	int actualSize;
	do {
		delete[] pBuffer;
		bufferSize = bufferSize * 2;
		pBuffer = new TCHAR[bufferSize];
		actualSize = ::GetPrivateProfileSection(SECTION_NAME, pBuffer, bufferSize, fileName);
	} while (actualSize == bufferSize - 2);

	int index = 0;
	LPTSTR current = pBuffer;
	// TODO not sure why the original author manually parses the file instead of using GetPrivateProfileString/Int APIs
	while (*current != 0) {
		while (*current != 0 && _istspace(*current)) current++;
		LPCTSTR key = current;
		while (*current != 0 && !_istspace(*current) && *current != _T('=')) current++;
		LPCTSTR value = current;
		if (*current != 0) {
			// F-L67: tolerate spaces around '='. The key scan stops
			// at whitespace or '=', so for "Key = value" consuming a
			// single separator used to leave the value as "= value".
			// Skip whitespace first, then a single '=', then
			// whitespace again before taking the value (an empty
			// value is "", which then follows the F-L50 fall-through
			// to the global INI / default).
			*current++ = 0;
			while (*current != 0 && _istspace(*current)) current++;
			if (*current == _T('=')) {
				current++;
				while (*current != 0 && _istspace(*current)) current++;
			}
			value = current;
		}
		if (*key != 0) {
			(*keyMap)[key] = value;
		}
		current += _tcslen(value) + 1;
	}
}

CString CSettingsProvider::GetString(LPCTSTR sKey, LPCTSTR sDefault) {
	// F-L50: a present-but-empty key is treated as missing: it no
	// longer shadows the global value (or the default). This also
	// keeps GetInt/GetDouble/GetBool correct, since they read through
	// GetString. Trade-off (accepted, Q22): an empty key can no longer
	// be used to explicitly clear a non-empty global value.
	if (m_bUserINIExists) {
		// try first user path
		LPCTSTR value = ReadUserIniString(sKey);
		if (value != NULL && *value != 0) {
			return CString(value);
		}
	}
	// finally global path if not found in user path
	LPCTSTR value = ReadGlobalIniString(sKey);
	if (value == NULL || *value == 0) {
		return CString(sDefault);
	}
	return CString(value);
}

int CSettingsProvider::GetInt(LPCTSTR sKey, int nDefault, int nMin, int nMax) {
	CString s = GetString(sKey, _T(""));
	if (s.IsEmpty()) {
		return nDefault;
	}
	// A non-numeric value used to go through _wtof, which yields 0 and then gets
	// clamped — "JPEGSaveQuality=abc" silently became the minimum instead of the
	// default. Reject anything that is not a clean number, like GetBool does.
	LPCTSTR pStart = (LPCTSTR)s;
	TCHAR* pEnd = NULL;
	double dValue = _tcstod(pStart, &pEnd);
	if (pEnd == pStart) {
		return nDefault;
	}
	while (*pEnd != 0 && _istspace(*pEnd)) pEnd++;
	if (*pEnd != 0) {
		return nDefault;
	}
	// "1e999" parses to infinity and casting it to int is undefined; reject any
	// non-finite value instead of clamping it.
	if (!_finite(dValue)) {
		return nDefault;
	}
	// _finite only blocks inf/NaN: a finite 1e20 still casts with undefined
	// behavior and only gets clamped afterwards. Reject out-of-range values
	// before the cast, so they fall back to the default like any bad value.
	if (dValue < INT_MIN || dValue > INT_MAX) {
		return nDefault;
	}
	int nValue = (int)dValue;
	return min(nMax, max(nMin, nValue));
}

double CSettingsProvider::GetDouble(LPCTSTR sKey, double dDefault, double dMin, double dMax) {
	CString s = GetString(sKey, _T(""));
	if (s.IsEmpty()) {
		return dDefault;
	}
	LPCTSTR pStart = (LPCTSTR)s;
	TCHAR* pEnd = NULL;
	double dValue = _tcstod(pStart, &pEnd);
	if (pEnd == pStart) {
		return dDefault;
	}
	while (*pEnd != 0 && _istspace(*pEnd)) pEnd++;
	if (*pEnd != 0) {
		return dDefault;
	}
	// "nan" parses to NaN, which makes the min/max below return the NaN itself
	// (every comparison against NaN is false); fall back to the default instead.
	if (!_finite(dValue)) {
		return dDefault;
	}
	return min(dMax, max(dMin, dValue));
}

bool CSettingsProvider::GetBool(LPCTSTR sKey, bool bDefault) {
	CString s = GetString(sKey, _T(""));
	if (s.IsEmpty()) {
		return bDefault;
	}
	if (s.CompareNoCase(_T("true")) == 0) {
		return true;
	} else if (s.CompareNoCase(_T("false")) == 0) {
		return false;
	} else {
		return bDefault;
	}
}

CRect CSettingsProvider::GetRect(LPCTSTR sKey, const CRect& defaultRect) {
	CString s = GetString(sKey, _T(""));
	if (s.IsEmpty()) {
		return defaultRect;
	}
	// F-L53: strict parse like GetInt/GetDouble: _tcstol with an end
	// pointer, requiring the whole string to be consumed (leading /
	// trailing whitespace allowed, trailing garbage rejected), and
	// every component within [-65535, 65535] (MAX_IMAGE_DIMENSION);
	// anything else falls back to the default.
	LPCTSTR p = (LPCTSTR)s;
	long nValues[4];
	for (int i = 0; i < 4; i++) {
		TCHAR* pEnd = NULL;
		nValues[i] = _tcstol(p, &pEnd, 10);
		if (pEnd == p) {
			return defaultRect;
		}
		p = pEnd;
	}
	while (*p != 0 && _istspace(*p)) p++;
	if (*p != 0) {
		return defaultRect;
	}
	for (int i = 0; i < 4; i++) {
		if (nValues[i] < -65535 || nValues[i] > 65535) {
			return defaultRect;
		}
	}
	CRect newRect = CRect((int)nValues[0], (int)nValues[1], (int)nValues[2], (int)nValues[3]);
	newRect.NormalizeRect();
	return newRect;
}

CSize CSettingsProvider::GetSize(LPCTSTR sKey, const CSize& defaultSize) {
	CString s = GetString(sKey, _T(""));
	if (s.IsEmpty()) {
		return defaultSize;
	}
	// F-L53: strict parse like GetRect above: the whole string must
	// be consumed (trailing garbage is rejected) and every component
	// must be within [1, 100000]. Values below 1 still clamp to 1 as
	// before (the old max(1, n) floor); values above 100000 fall back
	// to the default.
	LPCTSTR p = (LPCTSTR)s;
	long nValues[2];
	for (int i = 0; i < 2; i++) {
		TCHAR* pEnd = NULL;
		nValues[i] = _tcstol(p, &pEnd, 10);
		if (pEnd == p) {
			return defaultSize;
		}
		p = pEnd;
	}
	while (*p != 0 && _istspace(*p)) p++;
	if (*p != 0) {
		return defaultSize;
	}
	if (nValues[0] > 100000 || nValues[1] > 100000) {
		return defaultSize;
	}
	return CSize((int)max(1L, nValues[0]), (int)max(1L, nValues[1]));
}

COLORREF CSettingsProvider::GetColor(LPCTSTR sKey, COLORREF defaultColor) {
	int nRed, nGreen, nBlue;
	CString sColor = GetString(sKey, _T(""));
	if (sColor.IsEmpty()) {
		return defaultColor;
	}
	if (_stscanf(sColor, _T(" %d %d %d"), &nRed, &nGreen, &nBlue) == 3) {
		// F-L52: clamp each channel to [0, 255] (same min/max pattern
		// as the ColorCorrection clamp): without it RGB() truncates
		// through BYTE, so 300 became 44 and -1 became 255.
		nRed = min(255, max(0, nRed));
		nGreen = min(255, max(0, nGreen));
		nBlue = min(255, max(0, nBlue));
		return RGB(nRed, nGreen, nBlue);
	} else {
		return defaultColor;
	}
}

Helpers::EAutoZoomMode CSettingsProvider::GetAutoZoomMode(LPCTSTR sKey, Helpers::EAutoZoomMode defaultZoomMode) {
	CString sAutoZoomMode = GetString(sKey, _T("FitNoZoom"));
	if (sAutoZoomMode.CompareNoCase(_T("Fit")) == 0) {
		return Helpers::ZM_FitToScreen;
	}
	else if (sAutoZoomMode.CompareNoCase(_T("Fill")) == 0) {
		return Helpers::ZM_FillScreen;
	}
	else if (sAutoZoomMode.CompareNoCase(_T("FillNoZoom")) == 0) {
		return Helpers::ZM_FillScreenNoZoom;
	}
	else {
		return defaultZoomMode;
	}
}

LPCTSTR CSettingsProvider::GetAutoZoomModeString(Helpers::EAutoZoomMode autoZoomMode) {
	if (autoZoomMode == Helpers::ZM_FillScreen) {
		return _T("Fill");
	}
	else if (autoZoomMode == Helpers::ZM_FitToScreen) {
		return _T("Fit");
	}
	else if (autoZoomMode == Helpers::ZM_FillScreenNoZoom) {
		return _T("FillNoZoom");
	}
	return _T("FitNoZoom");
}

// F-H07: returns false when the INI write fails (WritePrivateProfileString
// returns 0), so callers that must not lose settings (SaveSettings) can
// report it. Other callers ignore the result, as before.
bool CSettingsProvider::WriteString(LPCTSTR sKey, LPCTSTR sString) {
	return ::WritePrivateProfileString(SECTION_NAME, sKey, sString, m_sIniNameUser) != 0;
}

bool CSettingsProvider::WriteDouble(LPCTSTR sKey, double dValue) {
	TCHAR buff[32];
	_stprintf_s(buff, 32, _T("%.17g"), dValue);
	return WriteString(sKey, buff);
}

bool CSettingsProvider::WriteBool(LPCTSTR sKey, bool bValue) {
	return WriteString(sKey, bValue ? _T("true") : _T("false"));
}

bool CSettingsProvider::WriteInt(LPCTSTR sKey, int nValue) {
	TCHAR buff[32];
	_stprintf_s(buff, 32, _T("%d"), nValue);
	return WriteString(sKey, buff);
}
